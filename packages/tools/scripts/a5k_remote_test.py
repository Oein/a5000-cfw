#!/usr/bin/env python3
"""Check Card CFW through authenticated MTP over a real or virtual cable."""
import argparse
import hashlib
from contextlib import contextmanager
import os
from pathlib import Path
import re
import sys

# This script also runs with python -I.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from a5k_usbx import (
    A5kuCable, OP_STATUS, PTP_RC_OK, PyusbCable, SONY_VID, Ptp,
    a5kx, authenticate, load_key, save_panel,
)


def usb_address(value):
    if not re.fullmatch(r"[0-9]{1,3}:[0-9]{1,3}", value):
        raise argparse.ArgumentTypeError("expected USB bus:address, for example 001:004")
    return tuple(map(int, value.split(":")))


def checked(result, operation):
    code, data = result if isinstance(result, tuple) else (result, b"")
    if code != PTP_RC_OK:
        raise OSError(f"PTP {operation:04x} returned {code:04x}")
    return data


@contextmanager
def camera(args, product):
    cable = A5kuCable(args.socket, attach_wait=30) if args.socket else PyusbCable(
        bus=args.usb[0], address=args.usb[1], product=product,
    )
    try:
        if (cable.vid, cable.pid) != (SONY_VID, product):
            raise ValueError(f"expected Sony USB 054c:{product:04x}, "
                             f"got {cable.vid:04x}:{cable.pid:04x}")
        ptp = Ptp(cable)
        checked(ptp.command(0x1002, (1,)), 0x1002)
        try:
            yield ptp
        finally:
            checked(ptp.command(0x1003), 0x1003)
    finally:
        cable.close()


def check_status(ptp, expect):
    status, data, _ = a5kx(ptp, OP_STATUS)
    report = data.decode(errors="replace")
    if status:
        raise OSError(f"USBX STATUS returned {status}: {report}")
    print(report, end="" if report.endswith("\n") else "\n")
    lines = report.splitlines()
    if expect == "stock":
        healthy = any(line.startswith("guard: not loaded (") for line in lines)
    else:
        healthy = (
            any(line.startswith("guard: loaded (") for line in lines)
            and any(line.startswith("nohot: armed (") for line in lines)
            and "im.elf maps: a5kinproc=1 a5kresync=1 a5kusbx=1" in lines
            and any(line.startswith("markers: bkreload.done=1 resync.done=1 launch.lock=0 stop=0")
                    for line in lines)
            and any(line.startswith("ui: ") and "uicore UI running" in line for line in lines)
            and not any(line.startswith("ui: ") and "loop ended" in line for line in lines)
            and not any(line.startswith("card state (last guard heartbeat): card ")
                        and not line.startswith("card state (last guard heartbeat): card UP ")
                        for line in lines)
        )
    if not healthy:
        raise ValueError(f"STATUS did not meet the {expect} checks")
    print(f"PASS {expect} STATUS")


def wired_walk(ptp, directory):
    actions = ("show", "menu", "down", "center", "down", "center", "back", "back", "menu")
    directory.mkdir()
    frames = []
    for index, action in enumerate(actions):
        frame = directory / f"{index:02d}-{action}.ppm"
        save_panel(ptp, action, frame)
        frames.append(frame)
    digests = [hashlib.sha256(frame.read_bytes()).hexdigest() for frame in frames]
    (directory / "SHA256SUMS").write_text(
        "".join(f"{digest}  {frame.name}\n" for digest, frame in zip(digests, frames)),
        encoding="ascii",
    )
    if len(set(digests[1:6])) != 5 or digests[6] != digests[4]:
        raise ValueError("expected distinct menu steps and a matching Back frame")
    print(f"PASS wired menu navigation ({len(frames)} snapshots)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--usb", type=usb_address, help="USB bus:address on this host")
    target.add_argument("--socket", help="QEMU virtual cable HOST:PORT")
    parser.add_argument("--key", type=Path, default=os.environ.get("A5K_USBX_KEY"))
    parser.add_argument("--expect", choices=("guarded", "stock"), default="guarded")
    parser.add_argument("--walk", type=Path, metavar="DIRECTORY",
                        help="run the guarded menu walkthrough and save frame hashes")
    args = parser.parse_args()
    if not args.key:
        parser.error("provide --key or A5K_USBX_KEY")
    if args.walk and args.expect != "guarded":
        parser.error("--walk requires --expect guarded")
    if args.walk and args.walk.exists():
        parser.error("--walk directory already exists")
    try:
        key = load_key(args.key)
        with camera(args, 0x08d3) as ptp:
            authenticate(ptp, key)
            check_status(ptp, args.expect)
            if args.walk:
                wired_walk(ptp, args.walk)
                check_status(ptp, args.expect)
    except (OSError, ValueError) as error:
        parser.exit(1, f"FAIL {error}\n")


if __name__ == "__main__":
    main()
