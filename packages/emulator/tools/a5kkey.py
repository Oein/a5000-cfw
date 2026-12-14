#!/usr/bin/env python3
"""a5kkey.py - drive the a5000 emulator's physical controls over HMP.

Usage:
  a5kkey.py [--mon PORT] key NAME [HOLD_MS]   press and release one control
  a5kkey.py [--mon PORT] seq NAME[:MS] ...      several, one after the other,
                                                 with a settle pause between
  a5kkey.py [--mon PORT] card out|in [IMAGE]    remove / insert the SD card
  a5kkey.py [--mon PORT] hdmi on|off            plug / unplug the HDMI cable
  a5kkey.py [--mon PORT] wake                   power on after an idle off
  a5kkey.py [--mon PORT] status                 VM run state
  a5kkey.py list                                the control map

Controls are hardware inputs of the board model (see packages/emulator/
README.md "Keys" and docs/RE/emulator/RE_EMULATOR_FIDELITY.md section 9):
QEMU key codes reach the ADC ladders, GPIOs, sub-micro frame bits and the
jog counter that the real buttons drive.  av-cam samples buttons about
every 43 ms of guest time and input.ko debounces 4 x 10 ms, so the
default hold is 300 ms of host time; in the deterministic SMP mode guest
time runs at 0.6-1.0 x real time, so keep at least 300 ms there too.

For true independent press / hold / release (e.g. half press, then full
press while still held) start QEMU with -qmp and use QMP input-send-event
with the QEMU key names below ("down": true / false).

Stdlib only.  Default monitor port: $MONP or 55780.
"""
import os
import socket
import sys
import time

CONTROLS = {
    # name: (QEMU sendkey spec, what it is)
    "ok":        ("ret", "control wheel centre (OK)"),
    "up":        ("up", "control wheel up (DISP)"),
    "down":      ("down", "control wheel down"),
    "left":      ("left", "control wheel left"),
    "right":     ("right", "control wheel right"),
    "cw":        ("bracket_right", "control wheel rotate clockwise"),
    "ccw":       ("bracket_left", "control wheel rotate counter-clockwise"),
    "cw4":       ("shift-bracket_right", "wheel rotate clockwise x4"),
    "ccw4":      ("shift-bracket_left", "wheel rotate counter-clockwise x4"),
    "delete":    ("backspace", "DELETE / help button"),
    "menu":      ("m", "MENU"),
    "play":      ("p", "PLAY (playback)"),
    "movie":     ("r", "MOVIE (record start / stop)"),
    "lever":     ("o", "power lever (each press flips OFF / ON)"),
    "flash":     ("f", "flash head (each press flips it up / down)"),
    "half":      ("s", "shutter half press (S1)"),
    "full":      ("shift-s", "shutter full press (S1 + S2)"),
    "tele":      ("t", "zoom lever tele (slow)"),
    "wide":      ("w", "zoom lever wide (slow)"),
    "tele-fast": ("shift-t", "zoom lever tele (fast)"),
    "wide-fast": ("shift-w", "zoom lever wide (fast)"),
}


class Mon:
    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.read(0.3)

    def read(self, t):
        self.s.settimeout(t)
        buf = b""
        try:
            while True:
                d = self.s.recv(65536)
                if not d:
                    break
                buf += d
                if buf.endswith(b"(qemu) "):
                    break
        except socket.timeout:
            pass
        return buf.decode(errors="replace")

    def cmd(self, c, t=5.0):
        self.s.sendall((c + "\n").encode())
        out = self.read(t)
        lines = [l for l in out.replace("\r", "").split("\n")
                 if l and not l.startswith("(qemu)") and "\x1b" not in l
                 and l.strip() != c]
        return "\n".join(lines)


def press(m, name, hold):
    if name not in CONTROLS:
        sys.exit("unknown control %r (a5kkey.py list)" % name)
    m.cmd("sendkey %s %d" % (CONTROLS[name][0], hold))
    time.sleep(hold / 1000.0 + 0.05)


def main(argv):
    port = int(os.environ.get("MONP", "55780"))
    if len(argv) > 2 and argv[1] == "--mon":
        port = int(argv[2])
        argv = argv[:1] + argv[3:]
    if len(argv) < 2 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 0
    op = argv[1]
    if op == "list":
        for k, (q, d) in CONTROLS.items():
            print("%-10s %-22s %s" % (k, q, d))
        return 0
    m = Mon(port)
    if op == "key":
        press(m, argv[2], int(argv[3]) if len(argv) > 3 else 300)
    elif op == "seq":
        settle = float(os.environ.get("A5KKEY_SETTLE", "2.5"))
        for item in argv[2:]:
            name, _, ms = item.partition(":")
            press(m, name, int(ms) if ms else 300)
            time.sleep(settle)
    elif op == "card":
        if argv[2] == "out":
            print(m.cmd("eject -f sd0") or "medium ejected")
            m.cmd("qom-set /machine sd-card off")
        elif argv[2] == "in":
            if len(argv) > 3:
                print(m.cmd("change sd0 %s raw" % argv[3]) or "medium inserted")
            elif "not inserted" in (m.cmd("info block sd0") or ""):
                # "card out" ejected the medium: without it the slot switch
                # closes on an empty socket and every command times out
                sys.exit("card in: sd0 has no medium, give the IMAGE")
            m.cmd("qom-set /machine sd-card on")
        else:
            sys.exit("card out|in [IMAGE]")
    elif op == "hdmi":
        m.cmd("qom-set /machine hdmi %s" % ("on" if argv[2] == "on" else "off"))
    elif op == "wake":
        m.cmd("system_wakeup")
    elif op == "status":
        print(m.cmd("info status"))
    else:
        sys.exit("unknown operation %r" % op)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
