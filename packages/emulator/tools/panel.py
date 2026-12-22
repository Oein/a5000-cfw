#!/usr/bin/env python3
"""Send a camera key and return a panel snapshot from the local QEMU monitor."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import time


KEYS = {
    "menu": "m", "up": "up", "down": "down", "left": "left", "right": "right",
    "center": "ret", "back": "m", "play": "p", "half-shutter": "s",
    "shutter": "shift-s",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--monitor", type=int, required=True, help="loopback HMP TCP port")
    parser.add_argument("--key", choices=KEYS, help="camera button to press once before the snapshot")
    parser.add_argument("output", type=Path, help="new local PPM panel image")
    args = parser.parse_args()
    monitor = [sys.executable, "-I", str(Path(__file__).with_name("mon.py")), str(args.monitor)]
    if args.output.exists():
        parser.error(f"output already exists: {args.output}")
    with tempfile.TemporaryDirectory(prefix="a5k-panel-") as work:
        frame = Path(work) / "panel.ppm"
        if args.key:
            hold = 850 if args.key == "shutter" else 350
            subprocess.run([*monitor, f"sendkey {KEYS[args.key]} {hold}"], check=True, timeout=8)
            time.sleep(1.5)
        subprocess.run([*monitor, f"screendump {frame}"], check=True, timeout=8)
        try:
            data = frame.read_bytes()
            if not data.startswith(b"P6\n"):
                raise ValueError("QEMU did not return a PPM panel image")
            with args.output.open("xb") as output:
                output.write(data)
        except (OSError, ValueError) as error:
            parser.exit(1, f"FAIL {error}\n")
    print(args.output)


if __name__ == "__main__":
    main()
