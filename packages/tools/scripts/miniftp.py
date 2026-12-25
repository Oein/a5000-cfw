#!/usr/bin/env python3
# Minimal stdlib PASV FTP server, just enough for busybox ftpget to pull a file.
# Usage: python3 -I miniftp.py <root_dir> <port> <pasv_ip>
import os, socket, sys, threading

root = os.path.abspath(sys.argv[1]); port = int(sys.argv[2]); pasv_ip = sys.argv[3]


def handle(conn):
    conn.sendall(b"220 miniftp\r\n")
    f = conn.makefile("rb")
    data_listener = None
    def reply(s): conn.sendall((s + "\r\n").encode())
    try:
        while True:
            line = f.readline()
            if not line:
                break
            parts = line.decode(errors="replace").strip().split(" ", 1)
            cmd = parts[0].upper(); arg = parts[1] if len(parts) > 1 else ""
            if cmd == "USER": reply("331 ok")
            elif cmd == "PASS": reply("230 ok")
            elif cmd == "SYST": reply("215 UNIX Type: L8")
            elif cmd in ("TYPE", "NOOP", "MODE", "STRU"): reply("200 ok")
            elif cmd == "PWD": reply('257 "/"')
            elif cmd == "CWD": reply("250 ok")
            elif cmd == "SIZE":
                try: reply("213 %d" % os.path.getsize(os.path.join(root, arg)))
                except OSError: reply("550 no such file")
            elif cmd == "PASV":
                ls = socket.socket(); ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                ls.bind(("0.0.0.0", 0)); ls.listen(1)
                p = ls.getsockname()[1]
                h = pasv_ip.split(".")
                reply("227 Entering Passive Mode (%s,%d,%d)" % (",".join(h), p >> 8, p & 0xFF))
                data_listener = ls
            elif cmd == "RETR":
                path = os.path.join(root, arg)
                if not os.path.isfile(path) or data_listener is None:
                    reply("550 cannot RETR"); continue
                reply("150 opening data")
                dc, _ = data_listener.accept()
                with open(path, "rb") as fh:
                    while True:
                        b = fh.read(65536)
                        if not b: break
                        dc.sendall(b)
                dc.close(); data_listener.close(); data_listener = None
                reply("226 transfer complete")
            elif cmd == "QUIT":
                reply("221 bye"); break
            else:
                reply("200 ok")
    except OSError:
        pass
    finally:
        conn.close()


srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("0.0.0.0", port)); srv.listen(5)
print("miniftp root=%s port=%d pasv=%s" % (root, port, pasv_ip), flush=True)
while True:
    c, _ = srv.accept()
    threading.Thread(target=handle, args=(c,), daemon=True).start()
