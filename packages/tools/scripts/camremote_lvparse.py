#!/usr/bin/env python3
"""Offline parser for a captured Camera Remote API liveview stream.

Input: a raw HTTP response saved from GET <liveview URL> (headers + body,
chunked or close-delimited). The script removes the HTTP chunking and walks the
frames: an 8-byte common header (0xFF, payload type, u16 BE sequence,
u32 BE timestamp in ms), a 128-byte payload header (start code 24 35 68 79,
u24 BE JPEG size, u8 padding size), then the JPEG and its padding. It prints
one line per frame. With --out DIR it also writes each JPEG (trimmed at the
last EOI marker).

The script works only on files. It opens no network connection.
See docs/RE/connectivity/0008 for the observed layout.
"""
import argparse
import hashlib
import struct
from pathlib import Path


def dechunk(body):
    out, pos = bytearray(), 0
    while True:
        end = body.find(b'\r\n', pos)
        if end < 0:
            break
        size = int(body[pos:end].split(b';')[0], 16)
        out += body[end + 2:end + 2 + size]
        if size == 0 or end + 2 + size > len(body):
            break
        pos = end + 2 + size + 2
    return bytes(out)


def frames(body):
    pos = 0
    while pos + 136 <= len(body):
        if body[pos] != 0xFF:
            raise ValueError(f'lost sync at offset {pos}')
        ptype = body[pos + 1]
        seq, stamp = struct.unpack_from('>HI', body, pos + 2)
        ph = body[pos + 8:pos + 136]
        size = int.from_bytes(ph[4:7], 'big')
        pad = ph[7]
        start = pos + 136
        if start + size + pad > len(body):
            return  # last frame cut off by the capture
        yield dict(seq=seq, ts=stamp, type=ptype, start=ph[:4].hex(), size=size, pad=pad,
                   wh=ph[8:12].hex(), jpeg=body[start:start + size])
        pos = start + size + pad


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('capture')
    ap.add_argument('--out', type=Path)
    args = ap.parse_args()
    data = Path(args.capture).read_bytes()
    split = data.find(b'\r\n\r\n')
    head, body = data[:split].decode('latin1'), data[split + 4:]
    print(head)
    if 'chunked' in head.lower():
        body = dechunk(body)
    last = None
    count = 0
    for frame in frames(body):
        jpeg = frame.pop('jpeg')
        eoi = jpeg.rfind(b'\xff\xd9')
        frame['eoi'] = eoi
        frame['sha256'] = hashlib.sha256(jpeg[:eoi + 2]).hexdigest()[:16]
        frame['dt'] = None if last is None else frame['ts'] - last
        last = frame['ts']
        print(frame)
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            (args.out / f'lv{frame["seq"]:05d}.jpg').write_bytes(jpeg[:eoi + 2])
        count += 1
    print('frames', count)


if __name__ == '__main__':
    main()
