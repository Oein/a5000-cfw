#!/usr/bin/env python3
"""Stage exact replacement payloads on the bare QEMU guest and optionally start it."""

import argparse
import gzip
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import time

FIRMWARE = Path(__file__).resolve().parents[1]
CONTINUE_LOG = "/tmp/replacement-continue.log"
CONTINUE_STATUS = "/tmp/replacement-continue.status"
sys.path.insert(0, str(FIRMWARE.parent / "emulator" / "tools"))
from a5kshell import Session, ShellError, ShellTimeoutError


def command(guest, text, timeout=20):
    output, status = guest.cmd(text, timeout=timeout)
    if status:
        raise ShellError(f"guest command failed ({status}): {text[:100]}\n{output.decode(errors='replace')}")
    return output


def stage(guest, payload, destination):
    command(guest, "umask 077 && : > /tmp/stage-replacement.gz")
    compressed = gzip.compress(payload)
    for offset in range(0, len(compressed), 180):
        block = compressed[offset:offset + 180]
        chunk = "".join(f"\\x{byte:02x}" for byte in block)
        append = f"echo -ne '{chunk}' >> /tmp/stage-replacement.gz"
        try:
            command(guest, append)
        except ShellTimeoutError:
            # The append may have happened even when its acknowledgment was
            # lost. Only resend if the guest still has the previous length.
            guest.sync(20)
            size = command(guest, 'set -- $(busybox ls -l /tmp/stage-replacement.gz); '
                                  'echo "$5"').strip()
            if size == str(offset).encode():
                command(guest, append)
            elif size != str(offset + len(block)).encode():
                raise ShellError(f"ambiguous UART upload at byte {offset} for {destination}")
            print(f"UART recovered at byte {offset} for {destination}", flush=True)
    digest = hashlib.md5(payload).hexdigest()
    command(guest, f"busybox gzip -dc /tmp/stage-replacement.gz > {destination}.next"
            f" && sum=$(busybox md5sum {destination}.next)"
            f" && test \"${{sum%% *}}\" = '{digest}'"
            f" && busybox chmod 755 {destination}.next"
            f" && busybox mv {destination}.next {destination}")
    print(f"{digest}  {destination}", flush=True)


def require_local_qemu(port):
    listeners = subprocess.check_output(
        ["ss", "-H", "-ltnp", f"sport = :{port}"], text=True
    ).splitlines()
    if len(listeners) != 1 or f" 127.0.0.1:{port} " not in listeners[0]:
        raise ShellError("expected exactly one local QEMU UART listener")
    match = re.search(r"pid=(\d+)", listeners[0])
    if not match:
        raise ShellError("cannot verify the local QEMU process")
    process = Path("/proc") / match[1]
    argv = (process / "cmdline").read_bytes().split(b"\0")
    machine = b"sony-a5000,shell-socket=127.0.0.1:" + str(port).encode()
    usb_prefixes = (b"usb-socket=", b"cxd90014-usbhdc.chardev=", b"usb-host")
    if (not (process / "exe").resolve().name.startswith("qemu-system-arm")
            or not any(arg == machine or arg.startswith(machine + b",") for arg in argv)
            or any(option in arg for arg in argv for option in usb_prefixes)):
        raise ShellError("expected the Sony QEMU UART with USB disconnected")


def wait_for_native_sd(guest, timeout=110):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            output, rc = guest.cmd('test -n "$(pidof engine_host)" && '
                                   'test -z "$(pidof im.elf)" && '
                                   "busybox grep 'native SD ready' /tmp/eh.early.log")
        except ShellTimeoutError:
            continue
        if rc == 0:
            return output.decode(errors="replace")
        time.sleep(2)
    raise ShellError(f"native SD gate did not become ready after {timeout} s; see /tmp/eh.early.log")


def wait_for_continuation(guest, timeout):
    # The guard can spend minutes checking and enrolling the card. Keep the
    # UART available during that work. Only the completed guest exit status
    # establishes whether its full startup contract passed.
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            status, rc = guest.cmd(f"if test -f {CONTINUE_STATUS}; "
                                   f"then busybox cat {CONTINUE_STATUS}; fi")
            if rc:
                raise ShellError("cannot read the replacement continuation receipt")
            result = status.strip()
            if result:
                if not result.isdigit():
                    raise ShellError("invalid replacement continuation receipt")
                output = command(guest, f"busybox cat {CONTINUE_LOG}").decode(errors="replace")
                if result != b"0":
                    raise ShellError(f"guard continuation failed ({result.decode()})\n{output}")
                return output
        except ShellTimeoutError:
            continue
        time.sleep(2)
    raise ShellError(f"guard continuation returned no receipt after {timeout} s; see {CONTINUE_LOG}")


def continue_guard(guest, arguments, timeout):
    try:
        command(guest, f'test ! -e {CONTINUE_STATUS} && test ! -e {CONTINUE_LOG} && {{ '
                f'(sh /tmp/continue-replacement.sh{arguments}; result=$?; '
                f'echo "$result" > {CONTINUE_STATUS}.next && '
                f'busybox mv {CONTINUE_STATUS}.next {CONTINUE_STATUS}) '
                f'</dev/null >{CONTINUE_LOG} 2>&1 & }}')
    except ShellTimeoutError:
        # A lost launch acknowledgment cannot tell us whether the job ran.
        # Await its receipt without launching a second guard process.
        pass
    return wait_for_continuation(guest, timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True, help="localhost QEMU UART2 shell port")
    parser.add_argument("--host-binary", type=Path)
    parser.add_argument("--store", type=Path, required=True, help="guest ARM a5kstore")
    parser.add_argument("--guard", type=Path, required=True, help="unpatched guest SD guard")
    parser.add_argument("--reload", type=Path, required=True, help="guest Backup reload module")
    parser.add_argument("--ui", type=Path, help="optional guest custom UI")
    parser.add_argument("--launch", action="store_true", help="start native preparation and wait for the SD gate")
    parser.add_argument("--continue-guard", action="store_true",
                        help="start UI and watcher on the verified pre-enrolled emulator fixture")
    parser.add_argument("--enroll", action="store_true",
                        help="enroll the verified blank emulator fixture during guarded startup")
    parser.add_argument("--exfat-fixture", action="store_true",
                        help="continue the verified pre-enrolled emulator exFAT fixture")
    parser.add_argument("--wait-seconds", type=int,
                        help="host wait per startup phase for slow QEMU runs")
    args = parser.parse_args()
    if args.wait_seconds is not None and (not args.launch or args.wait_seconds < 1):
        parser.error("--wait-seconds requires --launch and a positive duration")
    if args.enroll and not args.continue_guard:
        parser.error("--enroll requires --continue-guard")
    if args.exfat_fixture and (args.enroll or not args.continue_guard):
        parser.error("--exfat-fixture requires --continue-guard and forbids --enroll")
    if args.host_binary is None:
        target = "engine_host-replacement-enroll" if args.enroll else "engine_host-replacement"
        args.host_binary = FIRMWARE / "build" / target
    if args.continue_guard:
        if not (args.launch and args.ui):
            parser.error("--continue-guard requires --launch and --ui")
        require_local_qemu(args.port)

    payloads = [(args.host_binary, "/tmp/engine_host"),
                (args.store, "/android/a5k/a5kstore"),
                (args.guard, "/android/a5k/emunand.ko"),
                (args.reload, "/android/a5k/bkreload.ko"),
                (FIRMWARE / "scripts/prepare-replacement.sh", "/tmp/prepare-replacement.sh")]
    if args.ui and not args.enroll:
        payloads.append((args.ui, "/android/a5k/ui.so"))
    if args.continue_guard:
        payloads.append((FIRMWARE / "scripts/continue-replacement.sh", "/tmp/continue-replacement.sh"))
    continue_args = f" {hashlib.md5(args.ui.read_bytes()).hexdigest()}" if args.enroll else ""
    if args.exfat_fixture:
        continue_args = " --exfat-fixture"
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
            command(guest, f"{ui}sh /tmp/prepare-replacement.sh",
                    timeout=args.wait_seconds or 45)
            print(wait_for_native_sd(guest, args.wait_seconds or 110), end="", flush=True)
            if args.continue_guard:
                timeout = args.wait_seconds or (210 if args.enroll else 150)
                print(continue_guard(guest, continue_args, timeout),
                      end="", flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ShellError, subprocess.CalledProcessError) as error:
        sys.exit(f"replacement staging: {error}")
