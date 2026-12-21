"""Verify photo strip transfers and the alternate framing resize through QEMU MMIO.

Usage: python3 -I test_rc_photo.py <qemu-system-arm> <disposable NAND>
"""
import argparse
import os
from pathlib import Path
import socket
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('qemu', type=Path)
parser.add_argument('nand', type=Path, help='disposable NAND image')
parser.add_argument('--port', type=int, default=46081)
parser.add_argument('--framing-only', action='store_true',
                    help='test the alternate S28 resize unit')
unit = 0xF3880000
channel_base = unit + 0x1200
loader = unit + 0x9000
source = 0x88400000
destination = 0x88800000
pitch = 16
height = 1080
top = bytes((128, 24, 50, 32, 70, 40, 80, 48,
             130, 110, 50, 120, 90, 130, 230, 140))
bottom = bytes(reversed(top))
source_data = top * (height - 1) + bottom


def connect(port):
    for _ in range(50):
        try:
            return socket.create_connection(('127.0.0.1', port), timeout=2)
        except OSError:
            time.sleep(0.1)
    raise RuntimeError('qtest server did not start')


class Qtest:
    def __init__(self, stream):
        self.stream = stream

    def command(self, text):
        self.stream.write(text + '\n')
        self.stream.flush()
        for line in self.stream:
            if line.startswith('OK'):
                return line.split()[1:]
            if line.startswith(('FAIL', 'ERR')):
                raise RuntimeError(f'{text}: {line.strip()}')
        raise RuntimeError(f'qtest disconnected during {text}')

    def write_words(self, base, words):
        for index, value in enumerate(words):
            self.command(f'writel {base + 4 * index:#x} {value:#x}')

    def write_memory(self, base, data):
        for offset in range(0, len(data), 4096):
            chunk = data[offset:offset + 4096]
            self.command(f'write {base + offset:#x} {len(chunk)} 0x{chunk.hex()}')

    def read_memory(self, address, size):
        value, = self.command(f'read {address:#x} {size}')
        return bytes.fromhex(value[2:])


def job(qtest, words, start_word=0):
    input_geometry = (6 << 16) | height
    output_geometry = (8 << 16) | 2 * height
    geometry = [0x800, 0x800, 0, 0, input_geometry, output_geometry]
    first_input = source - 0x80000000
    first_output = destination - 0x80000000
    # The second input strip overlaps the first for the horizontal filter.
    next_strip = [
        1, first_input + 8, 8, 8, height - 1,
        1, first_output + 8, 8, 8, 2 * height - 1,
        0, 0, 0, *geometry[:4], (4 << 16) | height, output_geometry, *([0] * 9),
    ]
    completion_bits = 0x1001  # bit zero in the channel 0 and 3 nibbles
    qtest.write_words(unit + 0x1000, [completion_bits])
    qtest.write_words(unit + 0x2018, geometry)
    qtest.write_words(loader + 4 * start_word,
                      next_strip[start_word:start_word + words])
    qtest.write_words(channel_base + 0x20, [first_input, 12, 4, height - 1])
    qtest.write_words(channel_base + 0x180 + 0x20, [first_output, 8, 8, 2 * height - 1])
    qtest.write_words(channel_base + 0x180, [1])
    qtest.write_words(channel_base, [1])
    qtest.command('clock_step 10000000')
    status, = qtest.command(f'readl {unit + 0x1000:#x}')
    if (int(status, 16) & completion_bits) != completion_bits:
        raise RuntimeError(f'RC channels did not complete: {status}')


def verify_alternate_framing_resize(qtest, crop=False):
    """The firmware can send S28 working-frame strips to F31A."""
    resize_unit = 0xF31A0000
    input_channel = resize_unit + 0x1200
    output_channel = input_channel + 0x80
    # Two rows of eight pixels, split into two four-pixel strips.
    pixels = bytes(value for y in range(2) for x in range(8)
                   for value in (128, 20 * y + x + 1))
    qtest.write_memory(source, pixels)
    if crop:
        input_bytes, output_rows, step = 4, 4, 0x800
        input_offset = 4
        expected = bytes(value for y in range(output_rows) for x in range(8)
                         for value in (128, 20 * (y // 2) + x // 2 + 3))
    else:
        input_bytes, output_rows, step = 8, 2, 0x1000
        input_offset = 0
        expected = pixels
    qtest.write_memory(destination, bytes(len(expected)))
    geometry = [step, step, 0, 0, (input_bytes // 2 << 16) | 2,
                (4 << 16) | output_rows]
    input_bus = source - 0x80000000 + input_offset
    output_bus = destination - 0x80000000
    next_strip = [
        1, input_bus + input_bytes, input_bytes, 16 - input_bytes, 1,
        1, output_bus + 8, 8, 8, output_rows - 1,
        0, 0, 0, *geometry, *([0] * 11),
    ]
    qtest.write_words(resize_unit + 0x1000, [0x11])
    qtest.write_words(resize_unit + 0x2018, geometry)
    qtest.write_words(resize_unit + 0x9000, next_strip)
    qtest.write_words(input_channel + 0x20,
                      [input_bus, input_bytes, 16 - input_bytes, 1])
    qtest.write_words(output_channel + 0x20, [output_bus, 8, 8, output_rows - 1])
    qtest.write_words(output_channel, [0x2001])
    qtest.write_words(input_channel, [1])
    qtest.command('clock_step 10000000')
    status, = qtest.command(f'readl {resize_unit + 0x1000:#x}')
    if int(status, 16) & 0x11 != 0x11:
        raise RuntimeError(f'F31A channels did not complete: {status}')
    if qtest.read_memory(destination, len(expected)) != expected:
        raise RuntimeError('F31A did not copy both strips')
    action = 'scales a crop' if crop else 'copies the full picture'
    print(f'PASS F31A {action} through the first and queued strips')


def main():
    args = parser.parse_args()
    run = Path(__file__).resolve().parents[1] / 'run.sh'
    env = dict(os.environ, A5K_NAND=str(args.nand.resolve()), A5K_QEMU=str(args.qemu.resolve()))
    with subprocess.Popen(
        [str(run), *(('-M', 'ccnr-gray=on') if args.framing_only else ()),
         '-display', 'none', '-serial', 'none',
         '-accel', 'qtest', '-qtest', f'tcp:127.0.0.1:{args.port},server=on,wait=off',
         '-monitor', 'none'],
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    ) as process:
        try:
            with connect(args.port) as connection, connection.makefile('rw') as stream:
                qtest = Qtest(stream)
                if args.framing_only:
                    verify_alternate_framing_resize(qtest)
                    verify_alternate_framing_resize(qtest, crop=True)
                    return
                unseen = bytes(pitch)
                qtest.write_memory(source, source_data)
                job(qtest, 27)
                if qtest.read_memory(destination, pitch) != unseen:
                    raise RuntimeError('partial strip descriptor wrote output')
                print('PASS 27-word transfer leaves the destination empty')
                job(qtest, 1, start_word=27)
                if qtest.read_memory(destination, pitch) != unseen:
                    raise RuntimeError('separate partial jobs combined into one descriptor')
                print('PASS a later partial job cannot reuse the earlier descriptor words')
                job(qtest, 28)
                for row, expected in ((0, top), (2 * height - 1, bottom)):
                    actual = qtest.read_memory(destination + pitch * row, pitch)
                    if actual != expected:
                        raise RuntimeError(f'row {row}: got {actual.hex()}, expected {expected.hex()}')
                print('PASS 28-word transfer copies both strips and scales the final row')
        finally:
            process.terminate()


if __name__ == '__main__':
    main()
