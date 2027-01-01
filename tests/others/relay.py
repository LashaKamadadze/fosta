#!/usr/bin/env python3
"""A small SMTP server on 127.0.0.1 in front of a mail server that takes letters over LMTP (Cyrus): what goes to
@example.org is handed on, everything else is taken and only written down. relay.py PORT LMTP-SOCKET LOG-DIRECTORY"""
import os, queue, socket, socketserver, sys, threading, time
port, lmtp, log = int(sys.argv[1]), sys.argv[2], sys.argv[3]
os.makedirs(log, exist_ok=True); count, lock = [0], threading.Lock()
def hand_in(sender, to, data):
    s = socket.socket(socket.AF_UNIX); s.connect(lmtp); f = s.makefile("rwb", 0)
    def said():
        while True:
            l = f.readline()
            if not l or l[3:4] != b"-": return l.decode().strip()
    said()
    for c in ("LHLO relay", f"MAIL FROM:<{sender}>", f"RCPT TO:<{to}>"):
        f.write(c.encode() + b"\r\n"); a = said()
        if a[:1] != "2": return a
    f.write(b"DATA\r\n"); a = said()
    if a[:1] != "3": return a
    f.write(data + b".\r\n"); a = said(); f.write(b"QUIT\r\n"); return a
waiting = queue.Queue()
def carry():
    while True:
        sender, to, data = waiting.get()
        a = hand_in(sender, to, data)
        if a[:1] != "2": open(f"{log}/log", "a").write(f"    refused for {to}: {a}\n")
class H(socketserver.StreamRequestHandler):
    def say(self, t): self.wfile.write(t.encode() + b"\r\n")
    def handle(self):
        self.say("220 relay"); sender, to, how = "", [], ""
        while True:
            raw = self.rfile.readline()
            if not raw: return
            l = raw.decode("latin-1").strip(); u = l.upper()
            if u.startswith("EHLO"): self.wfile.write(b"250-relay\r\n250-8BITMIME\r\n250-SIZE 100000000\r\n250-SMTPUTF8\r\n250-DSN\r\n250-FUTURERELEASE 44236800 2030-01-01T00:00:00Z\r\n250 ENHANCEDSTATUSCODES\r\n")
            elif u.startswith("HELO"): self.say("250 relay")
            elif u.startswith("MAIL FROM:"): sender, to, how = l.split("<", 1)[1].split(">")[0], [], l; self.say("250 ok")
            elif u.startswith("RCPT TO:") and l.endswith("@example.org>") and l.split("<", 1)[1].split("@")[0] not in ("ana", "beka", "dato"): self.say("550 5.1.1 nobody here has this name")
            elif u.startswith("RCPT TO:"): to.append(l.split("<", 1)[1].split(">")[0]); self.say("250 ok")
            elif u == "DATA":
                self.say("354 go on"); lines = []
                while True:
                    d = self.rfile.readline()
                    if d in (b".\r\n", b""): break
                    lines.append(d)
                data = b"".join(lines)
                with lock:
                    count[0] += 1; n = count[0]
                    open(f"{log}/{n:04}.eml", "wb").write(data)
                    open(f"{log}/log", "a").write(f"{time.time():.2f} {n} {how} -> {to}\n")
                for t in to:
                    if t.endswith("@example.org"): waiting.put((sender, t, data))
                self.say("250 taken") # as any relay: it hands on afterwards, for the server may hold a mailbox locked until we have answered
            elif u == "QUIT": self.say("221 bye"); return
            elif u in ("RSET", "NOOP"): to = []; self.say("250 ok")
            else: self.say("500 what?")
class S(socketserver.ThreadingTCPServer): allow_reuse_address = True; daemon_threads = True
for _ in range(3): threading.Thread(target=carry, daemon=True).start()
S(("127.0.0.1", port), H).serve_forever()
