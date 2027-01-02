"""winmail.dat ([MS-OXTNEF]) and .msg ([MS-OXMSG] in [MS-CFB]), written from the same items, for outlook.py. An item: {(set, id): (type, value)}, with its files under "files" and a letter in one under "inside"."""
import struct, datetime
APPOINTMENT, MEETING = b"\x02\x20\x06\0\0\0\0\0\xC0\0\0\0\0\0\0\x46", b"\x90\xDA\xD8\x6E\x0B\x45\x1B\x10\x98\xDA\0\xAA\0\x3F\x13\x05"
SETS = [APPOINTMENT, MEETING]
def text(s): return 0x1F, s.encode("utf-16-le")
def data(b): return 0x102, b
def number(n, kind=3): return kind, struct.pack("<q", n)
def when(t): return 0x40, struct.pack("<Q", int((t - datetime.datetime(1601, 1, 1)).total_seconds()) * 10000000)  # UTC
def props(it): return [(k, v) for k, v in it.items() if isinstance(k, tuple)]
LONG = (0x1E, 0x1F, 0x102)

def tnef(it):
    def attribute(level, tag, b): return bytes([level]) + struct.pack("<II", tag, len(b)) + b + struct.pack("<H", sum(b) & 0xFFFF)
    def pad(b): return b + bytes(-len(b) % 4)
    def listed(it):
        out = b""
        for i, ((guid, id_), (kind, v)) in enumerate(props(it)):
            out += struct.pack("<HH", kind, 0x8000 + i if guid else id_) + (guid + struct.pack("<II", 0, id_) if guid else b"")
            out += struct.pack("<II", 1, len(v)) + pad(v) if kind in LONG else v[:8 if kind == 0x40 else 4]
        n = len(props(it))
        if "inside" in it:
            n += 1; v = b"\x07\x03\x02\0\0\0\0\0\xC0\0\0\0\0\0\0\x46" + tnef(it["inside"]); out += struct.pack("<III", 0x3701000D, 1, len(v)) + pad(v)
        return struct.pack("<I", n) + out
    out = struct.pack("<IH", 0x223E9F78, 1) + attribute(1, 0x00089006, b"\0\0\1\0") + attribute(1, 0x00069007, struct.pack("<II", 1252, 0)) + attribute(1, 0x00069003, listed(it))
    for f in it.get("files", []): out += attribute(2, 0x00069002, b"\1\0" + bytes(12)) + attribute(2, 0x00069005, listed(f))
    return out

def msg(it):
    nodes, entries = [["Root Entry", 5, None, b""]], b""  # name, kind, parent, bytes
    def add(name, kind, parent, b=b""): nodes.append([name, kind, parent, b]); return len(nodes) - 1
    def put(at, it, head):
        nonlocal entries
        short = bytes(head)
        for (guid, id_), (kind, v) in props(it):
            if guid: n = len(entries) // 8; entries += struct.pack("<IHH", id_, (SETS.index(guid) + 3) << 1, n); id_ = 0x8000 + n
            short += struct.pack("<HHI", kind, id_, 6) + (struct.pack("<II", len(v), 0) if kind in LONG else v)
            if kind in LONG: add(f"__substg1.0_{id_:04X}{kind:04X}", 2, at, v)
        add("__properties_version1.0", 2, at, short)
        for i, f in enumerate(it.get("files", [])): put(add(f"__attach_version1.0_#{i:08X}", 1, at), f, 8)
        for i, f in enumerate(it.get("people", [])): put(add(f"__recip_version1.0_#{i:08X}", 1, at), f, 8)
        if "inside" in it: put(add("__substg1.0_3701000D", 1, at), it["inside"], 24)
    put(0, it, 32); names = add("__nameid_version1.0", 1, 0); add("__substg1.0_00020102", 2, names, b"".join(SETS)); add("__substg1.0_00030102", 2, names, entries); add("__substg1.0_00040102", 2, names)
    fat, body, small_fat, small, at = [], b"", [], b"", {}
    def store(b):
        nonlocal body
        if not b: return 0xFFFFFFFE
        first, n = len(fat), -(-len(b) // 512); fat.extend([*range(first + 1, first + n), 0xFFFFFFFE]); body += b + bytes(-len(b) % 512); return first
    for i, (name, kind, parent, b) in enumerate(nodes):
        if kind != 2: continue
        if len(b) >= 4096: at[i] = store(b); continue
        first, n = len(small_fat), -(-len(b) // 64); at[i] = first if n else 0xFFFFFFFE
        if n: small_fat.extend([*range(first + 1, first + n), 0xFFFFFFFE]); small += b + bytes(-len(b) % 64)
    small_at, links = store(small), struct.pack(f"<{len(small_fat)}I", *small_fat); links_at = store(links); directory = b""; none = 0xFFFFFFFF
    kids = {i: [k for k, n in enumerate(nodes) if n[2] == i] for i in range(len(nodes))}
    for i, (name, kind, parent, b) in enumerate(nodes):
        after = kids[parent][kids[parent].index(i) + 1:][:1] if parent is not None else []; u = name.encode("utf-16-le")
        directory += u + bytes(64 - len(u)) + struct.pack("<HBBIII", len(u) + 2, kind, 1, none, after[0] if after else none, kids[i][0] if kids[i] else none) + bytes(36) + struct.pack("<IQ", small_at if not i else at.get(i, 0), len(small) if not i else len(b))
    dir_at = store(directory); tables = 1
    while (len(fat) + tables + 127) // 128 > tables: tables += 1
    table_at = len(fat); fat += [0xFFFFFFFD] * tables; fat += [none] * (128 * tables - len(fat))
    head = b"\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1" + bytes(16) + struct.pack("<HHHHH", 0x3E, 3, 0xFFFE, 9, 6) + bytes(10) + struct.pack("<IIIIIIII", tables, dir_at, 0, 4096, links_at, -(-len(links) // 512), 0xFFFFFFFE, 0)
    return head + struct.pack("<109I", *[table_at + i if i < tables else none for i in range(109)]) + body + struct.pack(f"<{len(fat)}I", *fat)
