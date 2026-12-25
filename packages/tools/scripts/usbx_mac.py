#!/usr/bin/env python3
"""macOS front-end for a5k_usbx.py.

On macOS the SIP-protected ptpcamerad auto-claims the camera's PTP interface
(interface class 6) the moment it enumerates, and re-claims it within ~100 ms of
being killed; launchctl bootout is refused under SIP. A plain libusb
claim_interface therefore returns EACCES, and killing ptpcamerad between whole
process restarts is too slow to win the race.

This wrapper instead, in ONE process: runs a background thread that keeps
killing ptpcamerad, and retries claim_interface in a tight loop until it lands
in a kill window. Once we hold the interface the claim is exclusive, so the
session is stable even as ptpcamerad keeps respawning (and failing to re-grab).

Usage: same arguments as a5k_usbx.py, e.g.
    python3 usbx_mac.py ping hello
    python3 usbx_mac.py --key usbx.key status
"""
import os, sys, time, threading, subprocess

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import usb.core, usb.util          # noqa: E402
import a5k_usbx                     # noqa: E402

_stop = threading.Event()


def _killer():
    while not _stop.is_set():
        subprocess.call(['killall', 'ptpcamerad'],
                        stderr=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        subprocess.call(['killall', 'PTPCamera'],
                        stderr=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        time.sleep(0.01)


_orig_init = a5k_usbx.PyusbCable.__init__


def _patched_init(self, **kw):
    _orig_init(self, **kw)                       # find device + endpoints (no claim yet)
    deadline = time.time() + 25.0
    tries = 0
    last = None
    while time.time() < deadline:
        try:
            usb.util.claim_interface(self.dev, 0)   # tracked by pyusb; later writes reuse it
            sys.stderr.write('claimed interface 0 after %d tries\n' % tries)
            return
        except usb.core.USBError as e:
            last = e
            tries += 1
            time.sleep(0.004)
    raise SystemExit('could not claim interface after %d tries (ptpcamerad holds it): %s'
                     % (tries, last))


def main():
    a5k_usbx.PyusbCable.__init__ = _patched_init
    threading.Thread(target=_killer, daemon=True).start()
    time.sleep(0.05)                              # let the killer land once first
    try:
        a5k_usbx.main()
    finally:
        _stop.set()


if __name__ == '__main__':
    main()
