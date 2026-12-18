#!/usr/bin/env python3
"""Compare Backup effects for one paired physical-key menu trial."""

import argparse
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import struct
import sys

PMCA = Path(__file__).resolve().parents[2] / "tools" / "Sony-PMCA-RE"
sys.path.insert(0, str(PMCA))
from pmca.backup import BackupFile, BackupHeader


def read_properties(path, ram_snapshot):
    data = path.read_bytes()
    stream = BytesIO(data)
    if ram_snapshot:
        header = BackupHeader.unpack(stream)
        size = header.dataOffset + header.dataSize
        if len(data) != size:
            raise ValueError(f"RAM image length {len(data)} does not match Backup length {size}")
        checksum = sum(data[:0x20]) + sum(data[0x24:])
        if checksum != header.checksum:
            normalized = bytearray(data)
            struct.pack_into("<I", normalized, 0x20, checksum)
            stream = BytesIO(normalized)
            print(f"RAM checksum normalized in memory: {path}", file=sys.stderr)
        else:
            stream.seek(0)
    return {key: prop.data for key, prop in BackupFile(stream).listProperties()}


def property_id(text):
    try:
        value = int(text, 16)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"invalid Backup ID {text!r}") from exc
    if not 0 <= value <= 0xFFFFFFFF:
        raise argparse.ArgumentTypeError(f"Backup ID is outside the 32-bit range: {text!r}")
    return value


def display(value):
    if value is None:
        return "<missing>"
    if len(value) <= 32:
        return value.hex()
    return f"<{len(value)} bytes, sha256 {sha256(value).hexdigest()}>"


def changed(before, after):
    return {key for key in before.keys() | after.keys() if before.get(key) != after.get(key)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("stock_before", "stock_after", "cfw_before", "cfw_after"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--expect", nargs=2, action="append", default=[],
                        metavar=("BKID", "HEX"), help="value both actions must change to")
    parser.add_argument("--expect-transition", nargs=3, action="append", default=[],
                        metavar=("BKID", "BEFORE", "AFTER"),
                        help="hexadecimal values both actions must change from and to")
    parser.add_argument("--ignore", type=property_id, action="append", default=[],
                        metavar="BKID", help="exclude a documented incidental property")
    parser.add_argument("--group", nargs=2, action="append", default=[],
                        metavar=("STOCK", "CFW"), help="compare paired integer group readbacks")
    parser.add_argument("--ram-snapshots", action="store_true",
                        help="normalize stale checksums in complete live Backup dumps")
    args = parser.parse_args()

    if not args.expect and not args.expect_transition:
        parser.error("at least one --expect or --expect-transition is required")

    expected = {}
    expectations = [(key, None, value) for key, value in args.expect]
    expectations.extend(args.expect_transition)
    try:
        for key_text, initial_text, value_text in expectations:
            key = property_id(key_text)
            if key in expected:
                parser.error(f"duplicate expectation for {key:08X}")
            initial = bytes.fromhex(initial_text) if initial_text is not None else None
            value = bytes.fromhex(value_text)
            if initial == value:
                parser.error(f"expected transition for {key:08X} must change the value")
            expected[key] = (initial, value)
        groups = [(int(stock, 0), int(cfw, 0)) for stock, cfw in args.group]
    except (ValueError, argparse.ArgumentTypeError) as exc:
        parser.error(str(exc))

    ignored = set(args.ignore)
    if expected.keys() & ignored:
        parser.error("required properties cannot be ignored")

    images = []
    for path in (args.stock_before, args.stock_after, args.cfw_before, args.cfw_after):
        try:
            images.append(read_properties(path, args.ram_snapshots))
        except Exception as exc:
            parser.error(f"cannot read {path}: {exc}")
    stock_before, stock_after, cfw_before, cfw_after = images

    effects = changed(stock_before, stock_after) | changed(cfw_before, cfw_after)
    failed = False
    for key in sorted(ignored & effects):
        print(f"IGNORED {key:08X}")
    for key in sorted((effects | expected.keys()) - ignored):
        stock_initial, cfw_initial = stock_before.get(key), cfw_before.get(key)
        stock, cfw = stock_after.get(key), cfw_after.get(key)
        okay = stock_initial == cfw_initial and stock == cfw
        expectation = ""
        if key in expected:
            initial, value = expected[key]
            okay = okay and stock == value and stock_initial != stock
            if initial is not None:
                okay = okay and stock_initial == initial
            if not okay:
                start = display(initial) if initial is not None else "<different value>"
                expectation = f"  expected {start} -> {display(value)}"
        print(f"{'MATCH' if okay else 'DIFFER'} {key:08X} "
              f"stock {display(stock_initial)} -> {display(stock)}  "
              f"CFW {display(cfw_initial)} -> {display(cfw)}{expectation}")
        failed |= not okay

    for stock, cfw in groups:
        print(f"{'MATCH' if stock == cfw else 'DIFFER'} group stock={stock} CFW={cfw}")
        failed |= stock != cfw
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
