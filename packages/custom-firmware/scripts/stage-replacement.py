#!/usr/bin/env python3
"""Stage exact replacement payloads on the bare QEMU guest and optionally start it."""

import argparse
import gzip
import hashlib
from pathlib import Path
import sys

FIRMWARE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(FIRMWARE.parent / "emulator" / "tools"))
from a5kshell import Session, ShellError


def command(guest, text, timeout=20):
    output, status = guest.cmd(text, timeout=timeout)
    if status:
        raise ShellError(f"guest command failed ({status}): {text[:100]}\n{output.decode(errors='replace')}")
    return output


def stage(guest, payload, destination):
    command(guest, "umask 077 && : > /tmp/stage-replacement.gz")
    compressed = gzip.compress(payload)
    for offset in range(0, len(compressed), 180):
        chunk = "".join(f"\\x{byte:02x}" for byte in compressed[offset:offset + 180])
        command(guest, f"echo -ne '{chunk}' >> /tmp/stage-replacement.gz")
    output = command(guest, f"busybox gzip -dc /tmp/stage-replacement.gz > {destination}.next"
                     f" && busybox md5sum {destination}.next")
    digest = hashlib.md5(payload).hexdigest()
    if output.split()[:1] != [digest.encode()]:
        raise ShellError(f"checksum mismatch for {destination}")
    command(guest, f"busybox chmod 755 {destination}.next && busybox mv {destination}.next {destination}")
    print(f"{digest}  {destination}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True, help="localhost QEMU UART2 shell port")
    parser.add_argument("--host-binary", type=Path, default=FIRMWARE / "build/engine_host-replacement")
    parser.add_argument("--store", type=Path, required=True, help="guest ARM a5kstore")
    parser.add_argument("--guard", type=Path, required=True, help="unpatched guest SD guard")
    parser.add_argument("--reload", type=Path, required=True, help="guest Backup reload module")
    parser.add_argument("--ui", type=Path, help="optional guest custom UI")
    parser.add_argument("--launch", action="store_true", help="start native preparation and wait for the SD gate")
    args = parser.parse_args()

    payloads = [(args.host_binary, "/tmp/engine_host"),
                (args.store, "/android/a5k/a5kstore"),
                (args.guard, "/android/a5k/emunand.ko"),
                (args.reload, "/android/a5k/bkreload.ko"),
                (FIRMWARE / "scripts/prepare-replacement.sh", "/tmp/prepare-replacement.sh")]
    if args.ui:
        payloads.append((args.ui, "/android/a5k/ui.so"))
    staged = [(source.read_bytes(), destination) for source, destination in payloads]
    guest = Session("127.0.0.1", args.port, False)
    try:
        guest.sync(45)
        command(guest, 'test -z "$(pidof im.elf)$(pidof engine_host)" && test ! -e /android/a5k')
        for directory in ("/tmp", "/android"):
            check = (f"busybox grep '^[^ ]* {directory} ' /proc/mounts | busybox tail -1 | "
                     f"busybox grep -q '^tmpfs {directory} tmpfs '")
            empty = 'test -z "$(busybox ls -A /android)" && ' if directory == "/android" else ""
            command(guest, f"({check}) || ({empty}busybox mount -t tmpfs -o size=16m tmpfs {directory})")
            command(guest, check)
        command(guest, "busybox mkdir /android/a5k /android/mnt && busybox mkdir /android/mnt/sdcard")
        for payload, destination in staged:
            stage(guest, payload, destination)
        command(guest, "busybox rm /tmp/stage-replacement.gz")
        if args.launch:
            ui = "A5K_REPLACEMENT_UI=/android/a5k/ui.so " if args.ui else ""
            command(guest, f"{ui}sh /tmp/prepare-replacement.sh", timeout=45)
            output = command(guest, "n=0; while [ \"$n\" -lt 30 ]; do "
                             "busybox grep -q 'native SD ready' /tmp/eh.early.log && break; "
                             "n=$((n+1)); busybox sleep 1; done; "
                             "busybox grep 'native SD ready' /tmp/eh.early.log && "
                             'test -n "$(pidof engine_host)" && test -z "$(pidof im.elf)"', timeout=40)
            print(output.decode(errors="replace"), end="")
    finally:
        guest.close()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ShellError) as error:
        sys.exit(f"replacement staging: {error}")
