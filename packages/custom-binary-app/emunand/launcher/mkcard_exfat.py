"""Populate the fresh exFAT partition used by the emulator SDXC card builder."""

import errno
import os
from pathlib import Path
import struct
import subprocess


SECTOR = 512
PARTITION_LBA = 32768
CLUSTER_BYTES = 128 * 1024


def rotate_checksum(data, bits):
    result = 0
    mask = (1 << bits) - 1
    for byte in data:
        result = (((result >> 1) | ((result & 1) << (bits - 1))) + byte) & mask
    return result


def format_disk(path, gib):
    # Above 128 GiB the allocation bitmap takes more than one cluster (a5kboot reads it, a5kstore
    # usb-backup does not). The MBR partition entry limits the size.
    if not 1 <= gib <= 1024:
        raise ValueError("exFAT image size must be between 1 and 1024 GiB")
    sectors = gib * (1 << 30) // SECTOR
    partition = Path(path).with_name("partition.img")
    with partition.open("xb") as file:
        file.truncate((sectors - PARTITION_LBA) * SECTOR)
    subprocess.run(
        ["mkfs.exfat", "-q", "-L", "A5KCARD", "-s", str(SECTOR),
         "-c", str(CLUSTER_BYTES), str(partition)],
        check=True,
    )

    mbr = bytearray(SECTOR)
    mbr[450] = 0x07
    struct.pack_into("<II", mbr, 454, PARTITION_LBA, sectors - PARTITION_LBA)
    mbr[510:] = b"\x55\xaa"
    # Copy just the formatter's allocated extents. The emulator accesses a
    # regular sparse image, and the large file reserves stay zero-filled.
    with partition.open("rb", buffering=0) as source, Path(path).open("xb") as target:
        target.truncate(sectors * SECTOR)
        target.write(mbr)
        offset = 0
        limit = partition.stat().st_size
        while offset < limit:
            try:
                offset = os.lseek(source.fileno(), offset, os.SEEK_DATA)
            except OSError as error:
                if error.errno != errno.ENXIO:
                    raise
                break
            end = min(os.lseek(source.fileno(), offset, os.SEEK_HOLE), limit)
            source.seek(offset)
            target.seek(PARTITION_LBA * SECTOR + offset)
            while offset < end:
                block = source.read(min(end - offset, 1 << 20))
                if not block:
                    raise OSError("short read from formatted exFAT partition")
                target.write(block)
                offset += len(block)
    partition.unlink()


class ExFat:
    """Append ASCII entry sets and contiguous allocations to a new volume."""

    def __init__(self, file):
        self.f = file
        self.part = PARTITION_LBA * SECTOR
        boot = self.read(self.part, SECTOR)
        if boot[3:11] != b"EXFAT   " or boot[108:111] != bytes((9, 8, 1)):
            raise ValueError("unexpected exFAT formatter geometry")
        self.cb = CLUSTER_BYTES
        heap, self.clusters, self.root = struct.unpack_from("<III", boot, 88)
        self.heap = self.part + heap * SECTOR
        root = self.read(self.offset(self.root), self.cb)
        entries = range(0, len(root), 32)
        end = next(i for i in entries if root[i] == 0)
        bitmap_entry = next(i for i in range(0, end, 32) if root[i] == 0x81)
        bitmap_cluster, bitmap_size = struct.unpack_from("<IQ", root, bitmap_entry + 20)
        if not (self.clusters + 7) // 8 <= bitmap_size:
            raise ValueError("exFAT allocation bitmap too small")
        # A fresh volume holds only the bitmap, the upcase table and the root, in one run.
        self.bitmap_offset = self.offset(bitmap_cluster)
        self.bitmap = bytearray(self.read(self.bitmap_offset, bitmap_size))
        self.next_cluster = next(
            c for c in range(self.clusters + 1, 1, -1)
            if self.bitmap[(c - 2) // 8] & (1 << ((c - 2) % 8))
        ) + 1
        self.used = sum(self.bitmap[i // 8] >> (i % 8) & 1 for i in range(self.clusters))
        self.ends = {self.root: end}

    def read(self, offset, size):
        self.f.seek(offset)
        return self.f.read(size)

    def wr(self, offset, data):
        self.f.seek(offset)
        self.f.write(data)

    def offset(self, cluster):
        return self.heap + (cluster - 2) * self.cb

    def allocate(self, size):
        count = (size + self.cb - 1) // self.cb
        first = self.next_cluster
        if first + count > self.clusters + 2:
            raise ValueError("exFAT card does not have space for the payload")
        for i in range(first - 2, first + count - 2):
            self.bitmap[i // 8] |= 1 << (i % 8)
        self.next_cluster += count
        self.used += count
        return first

    def add_entry(self, parent, name, cluster, size, attr):
        # Payload names use uppercase ASCII 8.3 forms, so one name entry is
        # enough and the formatter's upcase table maps each name to itself.
        if not name.isascii() or not 1 <= len(name) <= 12 or name != name.upper():
            raise ValueError(f"invalid exFAT payload name: {name}")
        encoded = name.encode("utf-16le")
        entry = bytearray(96)
        entry[0:2] = b"\x85\x02"
        struct.pack_into("<H", entry, 4, attr)
        entry[32:36] = bytes((0xC0, 3 if size else 1, 0, len(name)))
        struct.pack_into("<H", entry, 36, rotate_checksum(encoded, 16))
        struct.pack_into("<Q", entry, 40, size)
        struct.pack_into("<IQ", entry, 52, cluster, size)
        entry[64] = 0xC1
        entry[66:66 + len(encoded)] = encoded
        struct.pack_into("<H", entry, 2, rotate_checksum(entry[:2] + entry[4:], 16))
        end = self.ends[parent]
        if end + len(entry) + 32 > self.cb:
            raise ValueError("exFAT payload directory exceeds one cluster")
        self.wr(self.offset(parent) + end, entry)
        self.ends[parent] += len(entry)

    def mkdir(self, parent, name, nt=0):
        cluster = self.allocate(self.cb)
        self.ends[cluster] = 0
        self.add_entry(parent, name, cluster, self.cb, 0x10)
        return cluster

    def add_file(self, parent, name, size, data, runs=None, nt=0):
        cluster = self.allocate(size) if size else 0
        self.add_entry(parent, name, cluster, size, 0x20)
        if data:
            self.wr(self.offset(cluster), data)
        return (self.offset(cluster) // SECTOR, 1) if size else (0, 0)

    def finish(self):
        self.wr(self.bitmap_offset, self.bitmap)
        for start in (self.part, self.part + 12 * SECTOR):
            region = bytearray(self.read(start, 11 * SECTOR))
            struct.pack_into("<Q", region, 64, PARTITION_LBA)
            region[112] = self.used * 100 // self.clusters
            checksum = rotate_checksum(region[:106] + region[108:112] + region[113:], 32)
            self.wr(start, region)
            self.wr(start + 11 * SECTOR, struct.pack("<I", checksum) * (SECTOR // 4))
        self.f.flush()
        os.fsync(self.f.fileno())
