"""Stands between a nested compositor and its parent and gives the parent's seat a touch screen.

wl_touch.py LISTEN_PATH PARENT_PATH, then on standard input: down ID X Y | move ID X Y | up ID | cancel
(in the nested output's logical pixels). No kernel device is needed. The request for a wl_touch, which the
parent would refuse, goes out as a sync of the same number, whose answer is dropped.
HIDE="interface ..." keeps globals from the client, so that it falls back to what it does without them.
It also lowers versions that the client asks for too high, which some nested back ends do.
"""
import array, os, select, socket, struct, sys, time


def receive(s):
    data, extra, _, _ = s.recvmsg(65536, socket.CMSG_SPACE(4 * 100))
    fds = []
    for level, kind, c in extra:
        if kind == socket.SCM_RIGHTS:
            a = array.array("i")
            a.frombytes(c[:len(c) - len(c) % 4])
            fds += a
    return data, fds


def send(s, data, fds=()):
    fds = list(fds)
    while data or fds:
        now, fds = fds[:28], fds[28:]
        n = s.sendmsg([data[:1] if fds else data], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", now))] if now else [])
        data = data[n:]
        for f in now:
            os.close(f)


class Relay:
    def __init__(self, client, parent):
        self.c, self.p = client, parent
        self.up = self.down = b""
        self.registries, self.offered, self.seats, self.touches, self.fake = set(), {}, set(), [], set()
        self.surface, self.compositor = None, set()
        self.serial = 900000

    def messages(self, buf):
        at = 0
        while len(buf) - at >= 8:
            obj, head = struct.unpack_from("II", buf, at)
            if len(buf) - at < head >> 16:
                break
            yield obj, head & 0xFFFF, bytearray(buf[at:at + (head >> 16)])
            at += head >> 16
        self.used = at

    def from_client(self, data, fds):
        self.up += data
        out = bytearray()
        for obj, op, m in self.messages(self.up):
            if obj == 1 and op == 1:
                self.registries.add(struct.unpack_from("I", m, 8)[0])
            elif obj in self.registries and op == 0:
                name, n = struct.unpack_from("II", m, 8)
                k = 16 + (n + 3 & ~3)
                iface = bytes(m[16:16 + n - 1]).decode()
                version, new = struct.unpack_from("II", m, k)
                struct.pack_into("I", m, k, min(version, self.offered.get(name, version)))
                if iface == "wl_seat":
                    self.seats.add(new)
                if iface == "wl_compositor":
                    self.compositor.add(new)
            elif obj in self.seats and op == 2:
                new = struct.unpack_from("I", m, 8)[0]
                self.touches.append(new)
                self.fake.add(new)
                m = bytearray(struct.pack("III", 1, 12 << 16, new))
            elif obj in self.touches and op == 0:
                self.touches.remove(obj)
                continue
            elif obj in self.compositor and op == 0 and self.surface is None:
                self.surface = struct.unpack_from("I", m, 8)[0]
            out += m
        self.up = self.up[self.used:]
        send(self.p, bytes(out), fds)

    def from_parent(self, data, fds):
        self.down += data
        out = bytearray()
        for obj, op, m in self.messages(self.down):
            if obj in self.registries and op == 0:
                name, n = struct.unpack_from("II", m, 8)
                if bytes(m[16:16 + n - 1]).decode() in os.environ.get("HIDE", "").split():
                    continue
                self.offered[name] = struct.unpack_from("I", m, 16 + (n + 3 & ~3))[0]
            elif obj in self.seats and op == 0:
                struct.pack_into("I", m, 8, struct.unpack_from("I", m, 8)[0] | 4)
            elif obj in self.fake or (obj == 1 and op == 1 and struct.unpack_from("I", m, 8)[0] in self.fake):
                continue
            out += m
        self.down = self.down[self.used:]
        send(self.c, bytes(out), fds)

    def touch(self, line):
        word, *rest = line.split()
        t = int(time.monotonic() * 1000) & 0xFFFFFFFF
        fix = lambda v: int(float(v) * 256)
        for obj in self.touches[-1:]:
            self.serial += 1
            if word == "down":
                body = 0, struct.pack("IIIiii", self.serial, t, self.surface, int(rest[0]), fix(rest[1]), fix(rest[2]))
            elif word == "up":
                body = 1, struct.pack("IIi", self.serial, t, int(rest[0]))
            elif word == "move":
                body = 2, struct.pack("Iiii", t, int(rest[0]), fix(rest[1]), fix(rest[2]))
            else:
                body = 4, b""
            msg = struct.pack("II", obj, (8 + len(body[1])) << 16 | body[0]) + body[1]
            send(self.c, msg + (struct.pack("II", obj, 8 << 16 | 3) if word != "cancel" else b""))


listener = socket.socket(socket.AF_UNIX)
listener.bind(sys.argv[1])
listener.listen(1)
client, _ = listener.accept()
parent = socket.socket(socket.AF_UNIX)
parent.connect(sys.argv[2])
r = Relay(client, parent)
print("ready", flush=True)
stdin = b""
while True:
    for f in select.select([client, parent, 0], [], [])[0]:
        if f == 0:
            data = os.read(0, 4096)
            if not data:
                sys.exit()
            stdin += data
            while b"\n" in stdin:
                line, stdin = stdin.split(b"\n", 1)
                r.touch(line.decode())
                print("ok", len(r.touches), flush=True)
            continue
        data, fds = receive(f)
        if not data:
            sys.exit()
        (r.from_client if f is client else r.from_parent)(data, fds)
