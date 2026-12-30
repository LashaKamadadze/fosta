"""459: the words below a picture stand where they stay from the first frame, also when the letter is opened for the first time.  RUN=../audit/picture_place.py tests/app/withdraw.sh"""
import os, struct, sys, time, zlib
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana = Server("ana")
def png(w, h, noise=40): # large enough that it takes a moment to be made
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    rows = b"".join(b"\0" + bytes([60, 120, 90 + y % noise]) * w for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 1)) + chunk(b"IEND", b"")
def bar(d): # the row where the bar below the picture begins, in a picture of the window; None: it is not there
    w, h, depth, kind = struct.unpack(">IIBB", d[16:26])
    n, at, z = {2: 3, 6: 4}[kind], 8, b""
    while at < len(d):
        size, tag = struct.unpack(">I4s", d[at:at + 8])
        if tag == b"IDAT": z += d[at + 8:at + 8 + size]
        at += size + 12
    raw, line, up = zlib.decompress(z), w * n + 1, bytearray(w * n)
    for y in range(h):
        f, row = raw[y * line], bytearray(raw[y * line + 1:(y + 1) * line])
        if f == 1:
            for i in range(n, len(row)): row[i] = row[i] + row[i - n] & 255
        elif f == 2: row = bytearray(a + b & 255 for a, b in zip(row, up))
        elif f == 3:
            for i in range(len(row)): row[i] = row[i] + ((row[i - n] if i >= n else 0) + up[i]) // 2 & 255
        elif f:
            for i in range(len(row)):
                a, b, c = (row[i - n], up[i], up[i - n]) if i >= n else (0, up[i], 0)
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c) & 255
        up = row
        x = int(w * .7) * n
        if tuple(row[x:x + 3]) == (255, 0, 255): return y
    return None
def opened(a, s, what):
    """Opens it and looks at every moment until all is there; the rows where the bar stood, in turn."""
    a.do(f'click "Outside, {s}"')
    frames, last, end, path = [], b"", time.time() + 1.5 * kit.SLOW, f"{a.home}/frame.png"
    while time.time() < end:
        a.tell(f"shot {path}")
        now = open(path, "rb").read()
        if now != last: frames.append(now)
        last = now
    rows = [y for y in map(bar, frames) if y is not None]
    note(f"{what}: {len(frames)} frames, the bar at {rows}")
    rows = sorted(set(rows))
    a.shot(what.replace(" ", "-"))
    check(len(rows) == 1 and rows[0] > 300, f"{what}: the words stay where they are", rows)
def letter(s, w, h):
    page = f'<table width=600><tr><td>Look<br><img width=600 src="cid:p@x"><div style="background:#ff00ff;color:#ff00ff;height:24px">.</div></td></tr></table>'
    body = f'--q\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{page}\r\n--q\r\nContent-Type: image/png\r\nContent-ID: <p@x>\r\nContent-Disposition: inline\r\nContent-Transfer-Encoding: base64\r\n\r\n{base64.encodebytes(png(w, h)).decode()}\r\n--q--\r\n'
    deliver("ana", s, text=body.replace("\r\n", "\n"), headers={"Content-Type": "multipart/related; boundary=q"})
@test("459")
def the_place_is_free():
    letter("Before", 2400, 900)
    a = App("place", size="1280x860")
    a.do("theme light", 'expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    letter("Now", 2000, 1000)
    letter("Later", 2200, 800)
    letter("Other", 2200, 700)
    for s in ("Before", "Now", "Later", "Other"): becomes(lambda: a.email(s), f"{s} is here", 15)
    a.do("wait 2500")
    opened(a, "Before", "first time")
    opened(a, "Now", "came while it ran")
    opened(a, "Before", "again")
    a.quit()
    a = App("place", size="1280x860")
    a.do("theme light", "wait 1000")
    opened(a, "Before", "after a new start")
    opened(a, "Later", "first time after a new start")
    a.quit()
sys.exit(kit.run([]))
