"""Exercise SA0 scene encoding for progressive MP4 and AVCHD pictures.

Usage: python3 -I test_movie_avc_scene.py <qemu-system-arm> <disposable NAND>
"""

import argparse
import os
from pathlib import Path
from struct import pack, unpack_from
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


def setup(qtest):
    qtest.write_words(SA0, [1, 0, 0x80000000])
    qtest.write_words(SA0 + 0x110, [0x90000000])
    qtest.write_words(SA0 + 4, [1])
    qtest.command('clock_step 10000000')
    qtest.write_words(DDR + INPUT + 0x28, [OUTPUT, CAPACITY])
    qtest.write_words(SA0 + 0x110, [1, INPUT, 0, REPORTS])
    qtest.write_words(SA0 + 0x0C, [1])
    qtest.command('clock_step 10000000')


def request(qtest, index, picture_class):
    qtest.write_words(SA0 + 0x118, [index + 1])
    qtest.write_words(SA0 + 0x110, [2])
    report = qtest.read_memory(DDR + REPORTS + (index % 16) * 0x120, 0x120)
    address, size = unpack_from('<II', report)
    kind, = unpack_from('<H', report, 0x100)
    assert kind == picture_class, (index, kind, picture_class)
    assert OUTPUT <= address < OUTPUT + CAPACITY and 0 < size <= CAPACITY
    return qtest.read_memory(DDR + address, size)


def verify_mp4(qtest):
    setup(qtest)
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
        access_unit = request(qtest, index, picture_class)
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


def submit_avchd(qtest, index, source, height, headers, picture_class):
    slot = DDR + INPUT + 0x11C + index * 0x900
    qtest.write_words(slot, [source])
    qtest.write_words(slot + 0x174, [120, (height + 15) // 16, 68])
    qtest.write_words(slot + 0x104, [len(headers)])
    for unit, (kind, value) in enumerate(headers):
        data = bytes.fromhex(value)
        bus = 0x19820000 + unit * 0x40
        qtest.write_memory(DDR + bus, data)
        qtest.write_memory(slot + 0x14 + unit * 12,
                           pack('<III', bus, len(data) * 8, kind))
    return request(qtest, index, picture_class)


def verify_avchd_progressive(qtest):
    setup(qtest)
    width, input_rows, height = 1920, 648, 1080
    # x264 CABAC headers at 24000/1001, with one B picture and POC type 0.
    headers = (((4, '0910'), (0, '674d4028f603c0113f2e022000007d2000177001e30627'),
                (1, '68ee0fc8'), (3, '65888400cf')),
               ((4, '0930'), (3, '419a28215f')),
               ((4, '0950'), (3, '019e4510af')))
    shades = [(54, 170), (72, 180), (63, 175)]
    stream = bytearray()
    for index, (colors, picture_class) in enumerate(zip(shades, (1, 3, 4))):
        source = 0x1D400000 + index * 0x200000
        rows = b''.join((bytes((luma, luma)) + bytes(6)) *
                        (width // 8 * (input_rows // 2)) for luma in colors)
        qtest.write_memory(DDR + source, rows)
        qtest.write_memory(DDR + source + len(rows), b'\xa5' * width)
        stream += submit_avchd(qtest, index, source, height, headers[index],
                               picture_class)

    decoded = subprocess.check_output(
        ['ffmpeg', '-v', 'error', '-xerror', '-err_detect', 'explode', '-f', 'h264',
         '-i', 'pipe:0', '-pix_fmt', 'yuv420p', '-f', 'rawvideo', 'pipe:1'],
        input=stream)
    frame_size = width * height * 3 // 2
    assert len(decoded) == frame_size * 3
    for index, (top, bottom) in enumerate((shades[0], shades[2], shades[1])):
        start = index * frame_size
        assert decoded[start:start + width * 540] == bytes([top]) * (width * 540)
        assert decoded[start + width * 540:start + width * height] == (
            bytes([bottom]) * (width * 540))


def verify_fields(qtest, *, gradient=False):
    setup(qtest)
    width, rows = 1920, 540
    top, bottom = 0x1D400000, 0x1D4FD400

    def sample(parity, x, y):
        if gradient:
            return (110 if parity else 35) + x // 24 + y // 16
        return ((44, 90), (155, 219))[parity][x >= width // 2]

    for parity, address in enumerate((top, bottom)):
        packed = bytearray()
        for y in range(rows):
            for x in range(0, width, 8):
                luma = sample(parity, x, y)
                packed.extend(bytes((luma, luma)) + bytes(6))
        qtest.write_memory(DDR + address, packed)

    # Headers generated by JM with PAFF, CABAC and two references. The
    # submitted addresses deliberately name the other field in the slot.
    headers = (((4, '0910'), (0, '67640028acec0780447dcd9000003e90000ea60840'),
                (1, '68f90838b0'), (3, '658885009f')),
               ((4, '0930'), (3, '419a18ee4f')))
    stream = bytearray()
    for index, (source, picture_class) in enumerate(((bottom, 1), (top, 3))):
        stream += submit_avchd(qtest, index, source, rows, headers[index],
                               picture_class)

    if gradient:
        assert len(stream) < 200_000, len(stream)
    decoded = subprocess.check_output(
        ['ffmpeg', '-v', 'error', '-xerror', '-f', 'h264', '-i', 'pipe:0',
         '-pix_fmt', 'yuv420p', '-f', 'rawvideo', 'pipe:1'], input=stream)
    assert len(decoded) == width * rows * 3
    for y in (80, 81, 960, 961):
        for x in (96, 1536):
            expected = sample(y % 2, x, y // 2)
            actual = decoded[y * width + x]
            assert abs(actual - expected) <= (4 if gradient else 0), (x, y, actual)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', type=Path)
    parser.add_argument('nand', type=Path, help='disposable NAND image')
    parser.add_argument('--port', type=int, default=46093)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--fields', action='store_true', help='exercise AVCHD fields')
    mode.add_argument('--avchd-progressive', action='store_true',
                      help='exercise the AVCHD 24p input surface')
    args = parser.parse_args()
    runner = Path(__file__).resolve().parents[1] / 'run.sh'
    env = dict(os.environ, A5K_NAND=str(args.nand.resolve()),
               A5K_QEMU=str(args.qemu.resolve()))
    cmd = [str(runner), '-display', 'none', '-serial', 'none', '-monitor',
           'none', '-nic', 'none', '-accel', 'qtest', '-qtest',
           f'tcp:127.0.0.1:{args.port},server=on,wait=off']
    profile = ('avc-interlaced-fixture' if args.fields or args.avchd_progressive
               else 'avc-mp4-spans')
    for name in ('avc-boot-version', 'avc-idr-report', profile, 'x-avc-scene'):
        cmd.extend(('-global', f'cxd90014-sa.{name}=on'))
    with subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL) as process:
        try:
            with connect(args.port) as connection, connection.makefile('rw') as stream:
                qtest = Qtest(stream)
                if args.fields:
                    verify_fields(qtest)
                    verify_fields(qtest, gradient=True)
                elif args.avchd_progressive:
                    verify_avchd_progressive(qtest)
                else:
                    verify_mp4(qtest)
        finally:
            process.terminate()
    if args.fields:
        print('PASS SA0 AVCHD field parity and bounded gradient prediction')
    elif args.avchd_progressive:
        print('PASS SA0 AVCHD 24p surface scales to a full progressive picture')
    else:
        print('PASS SA0 changing and repeated scenes preserve predicted pixels')


if __name__ == '__main__':
    main()
