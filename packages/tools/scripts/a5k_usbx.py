#!/usr/bin/env python3
"""a5k_usbx.py - host side of the a5kusbx custom USB command channel (protocol 3).

The camera side is packages/custom-binary-app/usb/a5kusbx.so, an ext-cmd plug-in injected into
im.elf that owns ext-cmd number 0xA5. The camera stays in its stock USB mode (MTP/PTP); this
script talks to it with two Sony vendor PTP operations (the same ones Sony-PMCA-RE uses):
  0x9280 SonyDiExtCmd_write [cmd]  + data phase host->camera  (our request)
  0x9281 SonyDiExtCmd_read  [cmd]  + data phase camera->host  (our response)
and retries while the camera answers 0x2019 DeviceBusy (response not posted yet).
Protocol 3 flow control: a request the camera cannot finish within its 2 s budget is answered
-115 (pending); this script then fetches the result with op 9 RESULT. -16 (busy: an earlier
request still runs) is retried. -11 on CHALLENGE / AUTH means "slow down" after a failed AUTH.
Protocol: packages/custom-binary-app/usb/README.md. RE: docs/RE/usb/0001, 0002, 0003.

Authentication: read/exec/status/launch need the shared secret that is in A5K/USBX.KEY on the
card (--key FILE, or env A5K_USBX_KEY=FILE). The script asks for a challenge (16 random bytes)
and answers HMAC-SHA256(key, "a5kusbx-auth-v2" || challenge); the key never crosses the cable.

Transports:
  --socket HOST:PORT   the emulator's virtual cable (A5KU protocol, -M usb-socket=...), no deps
  (default)            a real camera through pyusb/libusb (USB Connection = MTP; on Linux the
                       kernel must not hold the interface - gvfs/gphoto2 must be stopped)

Usage:
  a5k_usbx.py keygen FILE                         (32 random bytes -> FILE; copy it to A5K/USBX.KEY)
  a5k_usbx.py [--socket H:P] ping [text]           (open)
  a5k_usbx.py [--socket H:P] info                  (open)
  a5k_usbx.py [--socket H:P] --key F status
  a5k_usbx.py [--socket H:P] --key F panel ACTION OUT.ppm
  a5k_usbx.py [--socket H:P] --key F panel-walk OUT_DIR ACTION [ACTION ...]
  a5k_usbx.py [--socket H:P] --key F read PATH [--offset N] [--max N] [--out FILE]
                                                   (allow-list: /android/a5k/..., card A5K/*.LOG|*.OLD)
  a5k_usbx.py [--socket H:P] --key F exec 'CMD'    (camera must also have /android/a5k/usbx.exec)
  a5k_usbx.py [--socket H:P] --key F launch [--parts emunand,ui]
                                                   (arms the card launcher; it runs after the cable is
                                                    unplugged, with the camera back on its shooting screen)
  a5k_usbx.py [--socket H:P] probe                 (PTP DeviceInfo, no custom command)
"""
import argparse
import hashlib
import hmac
import os
import socket
import struct
import sys
import threading
import time

EXT_CMD = 0xA5
MAGIC = 0x584B3541          # 'A5KX'
OP_PING, OP_READ, OP_EXEC, OP_INFO, OP_CHALLENGE, OP_AUTH, OP_STATUS, OP_LAUNCH, OP_RESULT = 1, 2, 3, 4, 5, 6, 7, 8, 9
OP_PANEL = 10
PANEL_ACTIONS = ("show", "menu", "up", "down", "left", "right", "center", "back")
PANEL_FRAME = b"/android/a5k/remote-panel.ppm\0"
ST_PENDING, ST_BUSY, ST_SLOWDOWN = -115, -16, -11
AUTH_TAG = b'a5kusbx-auth-v2'
PTP_RC_OK, PTP_RC_BUSY = 0x2001, 0x2019
SONY_VID = 0x054C


# ---------------------------------------------------------------- transports
class A5kuCable:
    """Minimal A5KU client (docs/RE/emulator/RE_USB_HOST_PATH.md section 5)."""
    HDR = struct.Struct('<HBBIII')
    T_HELLO, T_RESET, T_CONTROL, T_OUT, T_IN = 1, 2, 3, 4, 5
    T_EVENT = 0x90

    def __init__(self, addr, attach_wait=240):
        host, _, port = addr.rpartition(':')
        self.addr = (host or '127.0.0.1', int(port))
        end = time.time() + attach_wait
        while True:
            # one TCP connection = one cable plug. A plug that arrives while the camera is still
            # tearing down the previous session can be missed (no gadget / NODEV): re-plug.
            self._plug()
            if self._wait_and_enumerate(min(end, time.time() + 25)):
                return
            self._unplug()
            if time.time() > end:
                raise SystemExit('camera did not bring up its USB gadget')
            time.sleep(2)

    def _plug(self):
        self.s = socket.create_connection(self.addr, timeout=5)
        self.s.settimeout(None)
        self.cv = threading.Condition()
        self.pending, self.next_id, self.attached, self.closed = {}, 1, False, False
        threading.Thread(target=self._reader, daemon=True).start()
        st, d = self._req(self.T_HELLO, 0, struct.pack('<I', 1), 0, 10)
        self.attached = bool(struct.unpack_from('<IIII', d)[1])

    def _unplug(self):
        try:
            self.s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.s.close()

    def close(self):
        self._unplug()

    def _wait_and_enumerate(self, until):
        while time.time() < until:
            with self.cv:
                while not self.attached and time.time() < until:
                    self.cv.wait(1)
            if not self.attached:
                return False
            try:
                self._enumerate()
                return True
            except IOError:
                time.sleep(1)
        return False

    def _recv(self, n):
        b = b''
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise EOFError
            b += c
        return b

    def _reader(self):
        try:
            while True:
                magic, typ, ep, rid, ln, arg = self.HDR.unpack(self._recv(self.HDR.size))
                data = self._recv(ln) if ln else b''
                with self.cv:
                    if typ == self.T_EVENT:
                        self.attached = arg == 1
                    elif rid in self.pending:
                        self.pending[rid] = (arg, data)
                    self.cv.notify_all()
        except (EOFError, OSError):
            with self.cv:
                self.closed = True
                self.cv.notify_all()

    def _req(self, typ, ep, payload=b'', arg=0, timeout=30):
        with self.cv:
            rid = self.next_id
            self.next_id += 1
            self.pending[rid] = None
        self.s.sendall(self.HDR.pack(0x5541, typ, ep, rid, len(payload), arg) + payload)
        end = time.time() + timeout
        with self.cv:
            while self.pending[rid] is None and not self.closed and time.time() < end:
                self.cv.wait(end - time.time())
            r = self.pending.pop(rid)
        if r is None:
            raise IOError('A5KU request timed out / connection closed')
        return r

    def control(self, rt, req, val, idx, data=b'', length=None):
        length = len(data) if length is None else length
        st, d = self._req(self.T_CONTROL, 0, struct.pack('<BBHHH', rt, req, val, idx, length) + (b'' if rt & 0x80 else data))
        if st:
            raise IOError('control %02x %02x status %d' % (rt, req, st))
        return d

    def _enumerate(self):
        st, _ = self._req(self.T_RESET, 0)
        dev = self.control(0x80, 6, 0x100, 0, length=18)
        self.vid, self.pid = struct.unpack_from('<HH', dev, 8)
        self.control(0x00, 5, 1, 0)
        total = struct.unpack_from('<H', self.control(0x80, 6, 0x200, 0, length=9), 2)[0]
        cfg = self.control(0x80, 6, 0x200, 0, length=total)
        self.ep_out = self.ep_in = None
        off = 0
        while off + 2 <= len(cfg):
            ln, t = cfg[off], cfg[off + 1]
            if ln < 2:
                break
            if t == 4:
                self.if_class = cfg[off + 5]
            if t == 5 and cfg[off + 3] & 3 == 2:          # bulk
                if cfg[off + 2] & 0x80:
                    self.ep_in = self.ep_in or cfg[off + 2]
                else:
                    self.ep_out = self.ep_out or cfg[off + 2]
            off += ln
        self.control(0x00, 9, cfg[5], 0)

    def write(self, data):
        st, _ = self._req(self.T_OUT, self.ep_out, bytes(data))
        if st:
            raise IOError('bulk OUT status %d' % st)

    def read(self, n):
        st, d = self._req(self.T_IN, self.ep_in, b'', n)
        if st:
            raise IOError('bulk IN status %d' % st)
        return d


class PyusbCable:
    def __init__(self, *, bus=None, address=None, product=None):
        import usb.core
        import usb.util
        def matches(dev):
            return ((bus is None or (dev.bus, dev.address) == (bus, address))
                    and (product is None or dev.idProduct == product)
                    and any(interface.bInterfaceClass == 6
                            for config in dev for interface in config))

        dev = usb.core.find(idVendor=SONY_VID, custom_match=matches)
        if dev is None:
            raise SystemExit('no Sony camera in MTP/PTP mode found')
        try:
            if dev.is_kernel_driver_active(0):
                dev.detach_kernel_driver(0)
        except (NotImplementedError, usb.core.USBError):
            pass
        intf = dev.get_active_configuration()[(0, 0)]
        self.dev, self.vid, self.pid, self.if_class = dev, dev.idVendor, dev.idProduct, 6
        self.ep_out = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_OUT and e.bmAttributes & 3 == 2).bEndpointAddress
        self.ep_in = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_IN and e.bmAttributes & 3 == 2).bEndpointAddress

    def close(self):
        import usb.util
        usb.util.dispose_resources(self.dev)

    def write(self, data):
        self.dev.write(self.ep_out, data, 30000)

    def read(self, n):
        return bytes(self.dev.read(self.ep_in, n, 30000))


# ---------------------------------------------------------------- PTP
class Ptp:
    HDR = struct.Struct('<IHHI')

    def __init__(self, cable):
        self.c, self.tid = cable, 0

    def _cmd(self, code, params):
        self.tid += 1
        p = b''.join(struct.pack('<I', x) for x in params)
        self.c.write(self.HDR.pack(12 + len(p), 1, code, self.tid) + p)

    def _container(self):
        d = self.c.read(512)
        while not d:
            d = self.c.read(512)
        size, typ, code, tid = self.HDR.unpack_from(d)
        while len(d) < size:
            d += self.c.read(size - len(d))
        return typ, code, d[12:size]

    def _response(self):
        typ, code, _ = self._container()
        if typ != 3:
            raise IOError('expected a response container, got type %d' % typ)
        return code

    def command(self, code, params=()):
        self._cmd(code, params)
        return self._response()

    def write(self, code, params, data):
        self._cmd(code, params)
        self.c.write(self.HDR.pack(12 + len(data), 2, code, self.tid) + data)
        return self._response()

    def read(self, code, params=()):
        self._cmd(code, params)
        typ, rc, data = self._container()
        if typ == 3:                      # no data phase (error)
            return rc, b''
        return self._response(), data


def ext_command(ptp, payload, tries=200):
    for _ in range(tries):
        rc = ptp.write(0x9280, [EXT_CMD], payload)
        if rc != PTP_RC_BUSY:
            break
        time.sleep(0.05)
    if rc != PTP_RC_OK:
        hint = (' -- not attached on this plug: plug-in not loaded / stopped, or the camera did not take'
                ' the number this time (rare, usb/0003): unplug and plug again') if rc == 0x2006 else ''
        raise SystemExit('0x9280 SonyDiExtCmd_write [0x%x] -> 0x%04x%s' % (EXT_CMD, rc, hint))
    for _ in range(tries):
        rc, data = ptp.read(0x9281, [EXT_CMD])
        if rc != PTP_RC_BUSY:
            break
        time.sleep(0.05)
    if rc != PTP_RC_OK:
        raise SystemExit('0x9281 SonyDiExtCmd_read [0x%x] -> 0x%04x' % (EXT_CMD, rc))
    return data


seq = 0

def _round_trip(ptp, op, body, expect=None):
    global seq
    seq += 1
    resp = ext_command(ptp, struct.pack('<IHHII', MAGIC, op, 0, seq, len(body)) + body)
    if len(resp) < 16:
        raise SystemExit('short response (%d bytes)' % len(resp))
    magic, rop, status, rseq, ln = struct.unpack_from('<IHhII', resp)
    if magic != MAGIC or rseq not in (seq, expect):   # RESULT answers with the original seq
        raise SystemExit('bad response header magic=%08x seq=%d' % (magic, rseq))
    return seq, status, resp[16:16 + ln]


def a5kx(ptp, op, body=b'', wait=60):
    """one request; returns (status, payload, seconds). Handles busy (-16) and pending (-115)."""
    t0 = time.time()
    for _ in range(100):                       # -16: an earlier request still runs on the camera
        my, status, data = _round_trip(ptp, op, body)
        if status != ST_BUSY:
            break
        time.sleep(0.2)
    while status == ST_PENDING and time.time() - t0 < wait:   # fetch the late result
        time.sleep(0.2)
        _, status, data = _round_trip(ptp, OP_RESULT, struct.pack('<I', my), expect=my)
    return status, data, time.time() - t0


def load_key(path):
    k = open(path, 'rb').read().rstrip(b'\r\n')
    if not 16 <= len(k) <= 64:
        raise SystemExit('key file %s: need 16..64 bytes, got %d' % (path, len(k)))
    return k


def authenticate(ptp, key):
    for _ in range(20):                        # -11: a failed AUTH a moment ago, slow down
        st, nonce, _ = a5kx(ptp, OP_CHALLENGE)
        if st != ST_SLOWDOWN:
            break
        time.sleep(0.5)
    if st or len(nonce) != 16:
        raise SystemExit('CHALLENGE refused (status %d): %s' % (st, nonce.decode(errors='replace')))
    mac = hmac.new(key, AUTH_TAG + nonce, hashlib.sha256).digest()
    st, msg, _ = a5kx(ptp, OP_AUTH, mac)
    print('AUTH status %d: %s' % (st, msg.decode(errors='replace')))
    if st:
        raise SystemExit('authentication failed')


def download_panel(ptp, action):
    status, _, _ = a5kx(ptp, OP_PANEL, bytes((PANEL_ACTIONS.index(action),)))
    if status:
        raise SystemExit(f"PANEL {action} refused (status {status})")
    frame = bytearray()
    while len(frame) < 2 * 1024 * 1024:
        limit = 0xFFF0
        status, chunk, _ = a5kx(ptp, OP_READ, struct.pack("<II", len(frame), limit) + PANEL_FRAME)
        if status:
            raise SystemExit(f"PANEL frame read failed (status {status})")
        frame.extend(chunk)
        if len(chunk) < limit:
            break
    try:
        magic, dimensions, depth, pixels = frame.split(b"\n", 3)
        width, height = map(int, dimensions.split())
        if magic != b"P6" or depth != b"255" or len(pixels) != width * height * 3:
            raise ValueError("invalid PPM")
    except ValueError:
        raise SystemExit("PANEL returned an invalid or incomplete frame")
    return frame


def save_panel(ptp, action, path):
    # Reserve the host output before delivering an input.
    try:
        output = open(path, 'xb')
    except OSError as error:
        raise SystemExit(f"PANEL output: {error}")
    try:
        with output:
            output.write(download_panel(ptp, action))
    except BaseException:
        os.unlink(path)
        raise
    print(f"PANEL {action}: saved {path}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--socket', help='emulator A5KU address HOST:PORT')
    ap.add_argument('--hold', type=float, default=0, help='keep the cable plugged N s after the command')
    ap.add_argument('--key', default=os.environ.get('A5K_USBX_KEY'), help='shared secret file (= A5K/USBX.KEY on the card)')
    ap.add_argument('--no-auth', action='store_true', help='do not authenticate (to exercise the refused paths)')
    sp = ap.add_subparsers(dest='cmd', required=True)
    p = sp.add_parser('keygen'); p.add_argument('file')
    p = sp.add_parser('ping'); p.add_argument('text', nargs='?', default='hello from the host')
    p = sp.add_parser('read'); p.add_argument('path'); p.add_argument('--offset', type=int, default=0)
    p.add_argument('--max', type=int, default=0xFFF0); p.add_argument('--out')
    p = sp.add_parser('exec'); p.add_argument('command')
    p = sp.add_parser('launch'); p.add_argument('--parts', default='', help='A5K_PARTS for the launcher (default: its own default)')
    p = sp.add_parser('panel')
    p.add_argument('action', choices=PANEL_ACTIONS)
    p.add_argument('output')
    p = sp.add_parser('panel-walk')
    p.add_argument('directory', help='new directory for numbered PPM snapshots')
    p.add_argument('actions', nargs='+', choices=PANEL_ACTIONS)
    sp.add_parser('status')
    sp.add_parser('info')
    sp.add_parser('probe')
    a = ap.parse_args()
    if a.cmd == 'keygen':
        fd = os.open(a.file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        os.write(fd, os.urandom(32).hex().encode()[:32]); os.close(fd)    # 32 printable bytes
        print('wrote a 32-byte key to %s; copy it to A5K/USBX.KEY on the card' % a.file)
        return

    cable = A5kuCable(a.socket) if a.socket else PyusbCable()
    print('device %04x:%04x interface class %d, bulk out 0x%02x in 0x%02x' % (cable.vid, cable.pid, cable.if_class, cable.ep_out, cable.ep_in))
    ptp = Ptp(cable)
    rc = ptp.command(0x1002, [1])                     # OpenSession
    print('OpenSession -> 0x%04x' % rc)
    if a.cmd == 'probe':
        rc, info = ptp.read(0x1001)
        print('GetDeviceInfo -> 0x%04x, %d bytes; vendor ext ops 0x9280/0x9281 present: %s' % (
            rc, len(info), struct.pack('<H', 0x9280) in info and struct.pack('<H', 0x9281) in info))
        return
    if a.cmd in ('panel', 'panel-walk'):
        try:
            if rc != PTP_RC_OK:
                raise SystemExit(f"OpenSession refused (0x{rc:04x})")
            if not a.no_auth:
                if not a.key:
                    raise SystemExit("panel operations require --key FILE")
                authenticate(ptp, load_key(a.key))
            if a.cmd == 'panel':
                save_panel(ptp, a.action, a.output)
            else:
                os.mkdir(a.directory)
                for index, action in enumerate(a.actions):
                    save_panel(ptp, action, os.path.join(a.directory, f"{index:02d}-{action}.ppm"))
        finally:
            try:
                if rc == PTP_RC_OK:
                    ptp.command(0x1003)
            finally:
                if not a.hold:
                    cable.close()
        return
    if a.cmd in ('read', 'exec', 'status', 'launch') and not a.no_auth:
        if not a.key:
            raise SystemExit('%s needs --key FILE (the secret in A5K/USBX.KEY) or --no-auth' % a.cmd)
        authenticate(ptp, load_key(a.key))
    if a.cmd == 'ping':
        st, data, dt = a5kx(ptp, OP_PING, a.text.encode())
        print('PING status %d in %.0f ms: %s' % (st, dt * 1000, data.decode(errors='replace')))
    elif a.cmd == 'info':
        st, data, dt = a5kx(ptp, OP_INFO)
        print('INFO status %d: %s' % (st, data.decode(errors='replace')))
    elif a.cmd == 'status':
        st, data, dt = a5kx(ptp, OP_STATUS)
        print('STATUS status %d:' % st)
        sys.stdout.write(data.decode(errors='replace'))
    elif a.cmd == 'launch':
        st, data, dt = a5kx(ptp, OP_LAUNCH, a.parts.encode())
        print('LAUNCH status %d: %s' % (st, data.decode(errors='replace')))
    elif a.cmd == 'exec':
        st, data, dt = a5kx(ptp, OP_EXEC, a.command.encode())
        print('EXEC status %d (%.0f ms):' % (st, dt * 1000))
        sys.stdout.write(data.decode(errors='replace'))
    elif a.cmd == 'read':
        out, off, total, t0 = bytearray(), a.offset, 0, time.time()
        while True:
            st, data, dt = a5kx(ptp, OP_READ, struct.pack('<II', off, a.max) + a.path.encode() + b'\0')
            if st:
                raise SystemExit('READ %s -> status %d %s' % (a.path, st, data.decode(errors='replace')))
            out += data
            off += len(data)
            if len(data) < a.max or not a.out:
                break
        dt = time.time() - t0
        print('READ %s: %d bytes in %.2f s (%.1f KiB/s)' % (a.path, len(out), dt, len(out) / 1024 / max(dt, 1e-6)))
        if a.out:
            open(a.out, 'wb').write(out)
        else:
            sys.stdout.write(out.decode(errors='replace'))


if __name__ == '__main__':
    try:
        main()
    finally:
        h = next((float(sys.argv[i + 1]) for i, x in enumerate(sys.argv[:-1]) if x == '--hold'), 0)
        if h:
            time.sleep(h)
