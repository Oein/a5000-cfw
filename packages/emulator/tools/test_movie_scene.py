"""Check the Movie RC, SPICA and APL handoff on a disposable QEMU NAND.

Usage: python3 -I test_movie_scene.py <qemu-system-arm> <disposable NAND>
"""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_rc_photo import Qtest, connect


MDMA = 0xF0103100
SPICA = 0xF3811200
APL = 0xF3850000
RING = 0x88410000
SOURCE = 0x88420000
DESTINATION = 0x9D400000
WIDTH, HEIGHT, PITCH = 1440, 1080, 1472


def submit_rc(qtest, *, gap=False):
    def strip(control, offset, length):
        words = [0] * 28
        words[5:10] = [control, 0x60000000 + offset, length,
                       2 * WIDTH - length, HEIGHT - 1]
        return struct.pack("<28I", *words)

    offset = WIDTH + 4 if gap else WIDTH
    qtest.write_memory(SOURCE, bytes(4))
    qtest.write_memory(SOURCE + 4, strip(0x12803, 0, WIDTH))
    qtest.write_memory(SOURCE + 0x74, strip(0x10803, offset, 2 * WIDTH - offset))
    qtest.write_memory(RING, struct.pack("<8I", SOURCE + 4, 0xF388B000,
                                        RING + 16, 0x1C, SOURCE + 0x74,
                                        0xF388B000, RING, 0x1C))
    qtest.write_words(MDMA, [SOURCE, 0xF3886018, RING, 1, 1])


def arm_apl(qtest, selector=2):
    qtest.write_words(APL + 0x24, [WIDTH, HEIGHT])
    qtest.write_words(APL + 0x400, [0x60000000 | selector << 24])
    qtest.write_words(APL + 0x4A4, [DESTINATION - 0x80000000])
    qtest.write_words(APL + 0x2024, [0, PITCH, HEIGHT])
    qtest.write_words(APL + 0x500, [0])
    qtest.write_words(APL + 0x500, [1])


def arm_spica(qtest):
    size = 2 * WIDTH * HEIGHT
    for offset, control, address, length in (
        (0, 0x10803, 0x60000000, size),
        (0x80, 0x20803, 0x60000000, size),
        (0x100, 3, 0x10A9A980, 0x157C0),
    ):
        qtest.write_words(SPICA + offset + 0x20, [address, length])
        qtest.write_words(SPICA + offset, [control])


def verify(qtest):
    sample = DESTINATION + 80 * PITCH + 96
    empty = bytes(16)
    submit_rc(qtest, gap=True)
    arm_apl(qtest)
    arm_spica(qtest)
    qtest.command("clock_step 10000000")
    assert qtest.read_memory(sample, len(empty)) == empty, "incomplete RC frame"

    submit_rc(qtest)
    arm_apl(qtest, selector=1)
    arm_spica(qtest)
    qtest.command("clock_step 10000000")
    assert qtest.read_memory(sample, len(empty)) == empty, "wrong APL selector"

    submit_rc(qtest)
    arm_apl(qtest)
    arm_spica(qtest)
    assert qtest.read_memory(sample, len(empty)) == empty, "early APL publication"
    qtest.command("clock_step 10000000")
    assert qtest.read_memory(sample, len(empty)) != empty, "missing APL output"
    assert qtest.read_memory(DESTINATION + WIDTH, PITCH - WIDTH) == bytes(PITCH - WIDTH)

    qtest.write_memory(sample, empty)
    arm_apl(qtest)
    arm_spica(qtest)
    qtest.command("clock_step 10000000")
    assert qtest.read_memory(sample, len(empty)) != empty, "completed RC frame reread"

    qtest.write_memory(sample, empty)
    submit_rc(qtest, gap=True)
    arm_apl(qtest)
    arm_spica(qtest)
    qtest.command("clock_step 10000000")
    assert qtest.read_memory(sample, len(empty)) == empty, "incomplete replacement RC frame"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("nand", type=Path, help="disposable NAND image")
    parser.add_argument("--port", type=int, default=46092)
    args = parser.parse_args()
    runner = Path(__file__).resolve().parents[1] / "run.sh"
    env = dict(os.environ, A5K_NAND=str(args.nand.resolve()),
               A5K_QEMU=str(args.qemu.resolve()))
    with tempfile.TemporaryDirectory() as temp:
        scene = Path(temp) / "scene.ppm"
        scene.write_bytes(b"P6\n2 2\n255\n" + bytes((230, 30, 30, 40, 200, 50,
                                                     30, 50, 220, 235, 215, 45)))
        cmd = [str(runner), "-M", "movie-scene=on,yc-codec=on,ccnr-gray=off",
               "-global", f"cxd90014-aif.lv-source=file:{scene}", "-display", "none",
               "-serial", "none", "-accel", "qtest", "-qtest",
               f"tcp:127.0.0.1:{args.port},server=on,wait=off", "-monitor", "none",
               "-nic", "none"]
        with subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL) as process:
            try:
                with connect(args.port) as connection, connection.makefile("rw") as stream:
                    verify(Qtest(stream))
            finally:
                process.terminate()
    print("PASS Movie scene publication and RC/APL rejection controls")


if __name__ == "__main__":
    main()
