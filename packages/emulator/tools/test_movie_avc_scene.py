"""Exercise SA0 MP4 reports with a changing image at every input request.

Usage: python3 -I test_movie_avc_scene.py <qemu-system-arm> <disposable NAND>
"""

import argparse
import os
from pathlib import Path
from struct import unpack_from
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_rc_photo import Qtest, connect


SA0 = 0xF34A0000
DDR = 0x80000000
INPUT = 0x198070A0
REPORTS = INPUT + 0x7120
OUTPUT = 0x1D000000
CAPACITY = 0x200000
WIDTH, HEIGHT, PITCH = 1440, 1080, 1472


def verify(qtest):
    qtest.write_words(SA0, [1, 0, 0x80000000])
    qtest.write_words(SA0 + 0x110, [0x90000000])
    qtest.write_words(SA0 + 4, [1])
    qtest.command('clock_step 10000000')
    qtest.write_words(DDR + INPUT + 0x28, [OUTPUT, CAPACITY])
    qtest.write_words(SA0 + 0x110, [1, INPUT, 0, REPORTS])
    qtest.write_words(SA0 + 0x0C, [1])
    qtest.command('clock_step 10000000')

    stream = bytearray()
    samples = (44, 112, 176, 219, 219, 219, 219)
    picture_classes = (1, 3, 1, 3, 1, 3, 3)
    sources = {}
    for index, (luma, picture_class) in enumerate(zip(samples, picture_classes)):
        if luma not in sources:
            source = 0x1D400000 + 0x200000 * len(sources)
            sources[luma] = source
            # Constant packed luma with neutral chroma and native row padding.
            row = bytes((luma, luma, 0, 0, 0, 0, 0, 0)) * (WIDTH // 8)
            qtest.write_memory(DDR + source, row.ljust(PITCH, b'\0') * HEIGHT)
        slot = DDR + INPUT + 0x11C + (index % 8) * 0x900
        qtest.write_words(slot, [sources[luma]])
        qtest.write_words(slot + 0x174, [WIDTH // 16, (HEIGHT + 15) // 16])
        qtest.write_words(SA0 + 0x118, [index + 1])
        qtest.write_words(SA0 + 0x110, [2])
        report = qtest.read_memory(DDR + REPORTS + index * 0x120, 0x120)
        address, size = unpack_from('<II', report)
        kind, = unpack_from('<H', report, 0x100)
        assert kind == picture_class, (index, kind, picture_class)
        assert OUTPUT <= address < OUTPUT + CAPACITY and 0 < size <= CAPACITY

        access_unit = qtest.read_memory(DDR + address, size)
        offset = 0
        while offset < len(access_unit):
            length, = unpack_from('>I', access_unit, offset)
            offset += 4
            assert 0 < length <= len(access_unit) - offset
            stream += b'\0\0\0\1' + access_unit[offset:offset + length]
            offset += length

    decoded = subprocess.check_output(
        ['ffmpeg', '-v', 'error', '-xerror', '-f', 'h264', '-i', 'pipe:0',
         '-vf', 'scale=16:16:flags=neighbor', '-pix_fmt', 'gray',
         '-f', 'rawvideo', 'pipe:1'], input=stream)
    assert len(decoded) == len(samples) * 256
    for index, expected in enumerate(samples):
        image = decoded[index * 256:(index + 1) * 256]
        assert all(abs(luma - expected) <= 2 for luma in image), (index, expected)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', type=Path)
    parser.add_argument('nand', type=Path, help='disposable NAND image')
    parser.add_argument('--port', type=int, default=46093)
    args = parser.parse_args()
    runner = Path(__file__).resolve().parents[1] / 'run.sh'
    env = dict(os.environ, A5K_NAND=str(args.nand.resolve()),
               A5K_QEMU=str(args.qemu.resolve()))
    cmd = [str(runner), '-display', 'none', '-serial', 'none', '-monitor',
           'none', '-nic', 'none', '-accel', 'qtest', '-qtest',
           f'tcp:127.0.0.1:{args.port},server=on,wait=off']
    for name in ('avc-boot-version', 'avc-idr-report', 'avc-mp4-spans', 'x-avc-scene'):
        cmd.extend(('-global', f'cxd90014-sa.{name}=on'))
    with subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL) as process:
        try:
            with connect(args.port) as connection, connection.makefile('rw') as stream:
                verify(Qtest(stream))
        finally:
            process.terminate()
    print('PASS SA0 changing and repeated scenes preserve predicted pixels')


if __name__ == '__main__':
    main()
