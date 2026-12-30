#!/usr/bin/env python3
"""The only name server of the isolated test network: a few made-up records, and
"no such name" at once for all others. Listens where /etc/resolv.conf points."""
import os, re, socket, struct, sys

A, MX, TXT, SRV = 1, 15, 16, 33
HTTPS_PORT = int(sys.argv[1])

def name(s):
    return b"".join(bytes([len(p)]) + p.encode() for p in s.split(".") if p) + b"\0"

def text(s):
    return bytes([len(s)]) + s.encode()

ZONE = {
    ("example.net", TXT): [text("v=spf1 ip4:127.0.0.1 -all")],
    ("example.net", MX): [struct.pack(">H", 10) + name("mx.example.net")],  # Stalwart 1 refuses a recipient at once whose domain takes no mail
    ("mx.example.net", A): [bytes([192, 0, 2, 25])],  # an address for examples, and no way leads there: such a letter waits at the server
    ("bad.example.net", TXT): [text("v=spf1 -all")],
    ("_jmap._tcp.example.org", SRV): [struct.pack(">HHH", 0, 1, HTTPS_PORT) + name("localhost")],
    ("localhost", A): [bytes([127, 0, 0, 1])],
}
if "SERVED_AS" in os.environ: del ZONE["_jmap._tcp.example.org", SRV]  # behind a proxy nobody here knows the way out
known = {n for n, _ in ZONE}

def answer(q):
    labels, i = [], 12
    while q[i]:
        labels.append(q[i + 1:i + 1 + q[i]].decode("latin-1").lower())
        i += q[i] + 1
    kind = struct.unpack(">H", q[i + 1:i + 3])[0]
    question = q[12:i + 5]
    host = ".".join(labels)
    if "NAMES_ASKED" in os.environ: # a file: every name that a test looks up, to see what would leave without isolated.sh
        with open(os.environ["NAMES_ASKED"], "a") as f: f.write(f"{host} {kind}\n")
    found = ZONE.get((host, kind), [])
    rcode = 0 if host in known else 3
    out = q[:2] + struct.pack(">HHHHH", 0x8580 | rcode, 1, len(found), 0, 0) + question
    for data in found:
        out += b"\xc0\x0c" + struct.pack(">HHIH", kind, 1, 60, len(data)) + data
    return out

servers = re.findall(r"^nameserver\s+(127\.\S+)", open("/etc/resolv.conf").read(), re.M) or ["127.0.0.53"]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind((servers[0], 53))
while True:
    q, who = s.recvfrom(4096)
    try:
        s.sendto(answer(q), who)
    except (IndexError, struct.error):
        pass
