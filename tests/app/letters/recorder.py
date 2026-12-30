#!/usr/bin/env python3
"""Every name leads to 93.184.216.34 (on this loopback), and whatever comes there is written down,
with who asked: Stalwart 1.x fetches its web pages and spam rules from github.com, and letters hold links to it too.
  recorder.py names FILE            the name server
  recorder.py web FILE SERVER_DIR   ports 80 and 443, the latter with a certificate for every host of the collection and of LETTERS"""
import email, glob, http.server, os, re, socket, ssl, struct, subprocess, sys, threading, time
HERE = os.path.dirname(os.path.abspath(__file__))
WORLD = "93.184.216.34"
what, path = sys.argv[1:3]
def note(line):
    with open(path, "a") as f:
        f.write(f"{time.time():.3f} {line}\n")

def asker(proto, addr):
    """Who holds the socket that asks: "server" only when it is Stalwart itself (the process in SERVER_DIR/pid, which runs
    the program STALWART), otherwise the name of the program, or "?". It waits for our answer, so it is still there."""
    want = f"{struct.unpack('=I', socket.inet_aton(addr[0]))[0]:08X}:{addr[1]:04X}"
    rows = [l.split() for l in open(f"/proc/net/{proto}").read().splitlines()[1:]]
    # a UDP socket may be bound to no address, only to a port
    sockets = {f"socket:[{f[9]}]" for f in rows if f[9] != "0" and (f[1] == want or (proto == "udp" and f[1] == f"00000000:{addr[1]:04X}"))}
    def leads_to(link): # others are closed while we look: that says nothing about this one
        try:
            return os.readlink(link)
        except OSError:
            return ""
    owners = set()
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            if any(leads_to(f"/proc/{pid}/fd/{fd}") in sockets for fd in os.listdir(f"/proc/{pid}/fd")):
                owners.add((pid, os.path.realpath(f"/proc/{pid}/exe")))
        except OSError: # a process that has ended, or one that lets nobody look: the boxes of Fosta, which then count as "?"
            continue
    if len(owners) != 1:
        return "?"
    pid, exe = owners.pop()
    try:
        server = open(os.path.dirname(path) + "/server/pid").read().strip()
    except OSError:
        server = ""
    return "server" if pid == server and exe == os.path.realpath(os.environ["STALWART"]) else os.path.basename(exe)

def names():
    def name(s): return b"".join(bytes([len(p)]) + p.encode() for p in s.split(".") if p) + b"\0"
    zone = {("example.net", 16): bytes([30]) + b"v=spf1 ip4:127.0.0.1 -all     ", ("_jmap._tcp.example.org", 33): struct.pack(">HHH", 0, 1, 18443) + name("localhost"),
            ("localhost", 1): bytes([127, 0, 0, 1])}
    where = (re.findall(r"^nameserver\s+(127\.\S+)", open("/etc/resolv.conf").read(), re.M) or ["127.0.0.53"])[0]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((where, 53))
    while True:
        q, who = s.recvfrom(4096)
        labels, i = [], 12
        while i < len(q) and q[i]:
            labels.append(q[i + 1:i + 1 + q[i]].decode("latin-1").lower())
            i += q[i] + 1
        host, kind = ".".join(labels), struct.unpack(">H", q[i + 1:i + 3])[0]
        data = zone.get((host, kind))
        if data is None and kind == 1 and not host.endswith("example.org") and host != "localhost":
            data = socket.inet_aton(WORLD)
        note(f"name {host} {kind} by {asker('udp', who)}")
        out = q[:2] + struct.pack(">HHHHH", 0x8580, 1, 1 if data else 0, 0, 0) + q[12:i + 5]
        if data:
            out += b"\xc0\x0c" + struct.pack(">HHIH", kind, 1, 1, len(data)) + data
        s.sendto(out, who)

def web(server):
    sys.path.insert(0, HERE + "/../../letters")
    import base, c1_makers, c2_people, c3_world, c4_rest  # noqa: F401
    text = " ".join(x if isinstance(x, str) else x.decode("latin-1") for l in base.LETTERS for x in (l.html, l.raw) if x)
    for f in glob.glob(os.environ.get("LETTERS", "-") + "/*.eml"):
        m = email.message_from_bytes(open(f, "rb").read())
        text += " ".join(p.get_payload(decode=True).decode("latin-1") for p in m.walk() if p.get_content_maintype() == "text")
    hosts = sorted(set(re.findall(r"https?://([a-z0-9.-]+\.[a-z]+)", text)))
    d = os.path.dirname(path)
    open(d + "/ext", "w").write("subjectAltName=" + ",".join("DNS:" + h for h in hosts) + "\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n")
    for c in (["req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-subj", "/CN=world", "-keyout", d + "/w.key", "-out", d + "/w.csr"],
              ["x509", "-req", "-in", d + "/w.csr", "-CA", server + "/ca.pem", "-CAkey", server + "/ca.key", "-CAcreateserial", "-days", "30", "-out", d + "/w.pem", "-extfile", d + "/ext"]):
        subprocess.run(["openssl", *c], check=True, capture_output=True)
    img = os.path.normpath(HERE + "/../../../build/letters/img")
    who = {} # the socket of a connection stays with whoever opened it, and may be gone when something goes wrong
    class Any(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def do_GET(self):
            note(f"ask {self.command} {self.headers.get('Host')} {self.path} by {who.get(self.client_address, '?')} | " + "; ".join(f"{k}: {v}" for k, v in self.headers.items() if k.lower() not in ("host", "accept", "connection")))
            f = os.path.join(img, os.path.basename(self.path.split("?")[0]) or "-")
            body = open(f, "rb").read() if os.path.isfile(f) else open(img + "/icon-star.png", "rb").read()
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Set-Cookie", "who=mariam; Max-Age=99999")
            self.end_headers()
            self.wfile.write(body)
        do_POST = do_HEAD = do_PUT = do_OPTIONS = do_GET
        def log_message(self, *a): pass
    class Server(http.server.ThreadingHTTPServer):
        def get_request(self):
            s, a = self.socket.accept()
            who[a] = asker("tcp", a)
            note(f"connection to port {self.server_address[1]} by {who[a]}")
            return s, a
        def finish_request(self, s, a):
            if self.server_address[1] == 443:
                s = tls.wrap_socket(s, server_side=True)
            super().finish_request(s, a)
        def handle_error(self, s, a): note(f"trouble {sys.exc_info()[1]} by {who.get(a, '?')}")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(d + "/w.pem", d + "/w.key")
    threading.Thread(target=Server((WORLD, 80), Any).serve_forever, daemon=True).start()
    note("ready")
    Server((WORLD, 443), Any).serve_forever()

names() if what == "names" else web(sys.argv[3])
