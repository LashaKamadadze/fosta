#!/usr/bin/env python3
"""A proxy as many offices have it: only CONNECT, only to port 443, and the only way out there is.
  proxy.py PORT TO NAME:PASSWORD LOG NAMES...   TO: the port here that stands for port 443 of every one of NAMES
NAME:PASSWORD may be "-": everybody may use it. Each line of LOG: the status, and what was asked for."""
import base64, socket, sys, threading

port, to, login, log, names = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5:]

def pump(a, b):
    try:
        while data := a.recv(65536): b.sendall(data)
    except OSError: pass
    for s in (a, b):
        try: s.shutdown(socket.SHUT_RDWR)
        except OSError: pass

def serve(c):
    head = b""
    while b"\r\n\r\n" not in head:
        more = c.recv(1)
        if not more: return c.close()
        head += more
    first, *lines = head.decode("latin-1").split("\r\n")
    verb, what = (first.split(" ") + [""])[:2]
    auth = next((l.split(" ")[2] for l in lines if l.lower().startswith("proxy-authorization: basic ")), "")
    status = 407 if login != "-" and base64.b64decode(auth).decode() != login else 200 if verb == "CONNECT" and what in [n + ":443" for n in names] else 403
    with open(log, "a") as f: f.write(f"{status} {verb} {what}\n")
    c.sendall(f"HTTP/1.1 {status} So\r\n".encode() + (b'Proxy-Authenticate: Basic realm="office"\r\n' if status == 407 else b"") + b"\r\n")
    if status != 200: return c.close()
    s = socket.create_connection(("127.0.0.1", to))
    threading.Thread(target=pump, args=(s, c), daemon=True).start()
    pump(c, s)

l = socket.create_server(("127.0.0.1", port))
print("up", flush=True)
while True: threading.Thread(target=serve, args=(l.accept()[0],), daemon=True).start()
