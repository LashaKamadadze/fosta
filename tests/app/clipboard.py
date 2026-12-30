"""Run by clipboard.sh."""
import base64, os, re, shutil, struct, subprocess, sys, threading, time, zlib
APP_TESTS = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [APP_TESTS + "/live", APP_TESTS]
from kit import *
import kit
from desk import Desk, until as desk_until, GLib

HITS = DIR + "/hits"
OURS = re.compile(r" name (.*\.)?(example\.org|localhost)\b| name example\.net\b| ready$")
def hits(since): return [l for l in open(HITS).read().splitlines() if float(l.split()[0]) >= since and not OURS.search(l)]
def png(w, h):
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress((b"\0" + b"\x23\x80\x6b" * w) * h)) + chunk(b"IEND", b"")
PAGE = ('<p>Before it</p><p><img src="cid:own@x" alt="Our own picture"></p><p>and <img src="https://pics.rioni.example/walrus.png?who=ana" width="80" height="60" alt="A walrus on ice"> '
        '<a href="https://rioni.example/more">read more</a></p><p style="background:url(https://pics.rioni.example/ground.png)">On a ground</p><img src="https://t.rioni.example/open.gif?id=77" width="1" height="1"><p>The end</p>')
RAW = ("From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Pictures\r\nMessage-ID: <pictures@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n"
       "--m\r\nContent-Type: multipart/related; boundary=r\r\n\r\n--r\r\nContent-Type: text/html; charset=utf-8\r\n\r\n" + PAGE + "\r\n--r\r\nContent-Type: image/png\r\nContent-ID: <own@x>\r\nContent-Transfer-Encoding: base64\r\n\r\n"
       + base64.b64encode(png(120, 50)).decode() + "\r\n--r--\r\n--m\r\nContent-Type: text/html; name=\"page.html\"\r\nContent-Disposition: attachment; filename=\"page.html\"\r\n\r\n" + PAGE + "\r\n--m--\r\n")

class Other:
    """The GTK window."""
    def __init__(self, desk):
        env = dict(desk.env, GTK_A11Y="none", GSK_RENDERER="cairo", GDK_BACKEND="wayland", GTK_USE_PORTAL="0", GDK_DEBUG="no-portals", NO_AT_BRIDGE="1")
        script = f'. {os.environ["LAB"]}/env; export XDG_DATA_DIRS="$LAB_SCHEMAS"; exec {os.environ["LAB"]}/bin/lab-python {APP_TESTS}/../tools/wl_gtk.py Toolkit'
        self.p = subprocess.Popen(["bash", "-c", script], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(desk.path("gtk.log"), "w"), text=True, bufsize=1, start_new_session=True)
        desk.running.append(self.p)
        self.lines = []
        threading.Thread(target=lambda: self.lines.extend(iter(self.p.stdout.readline, "")), daemon=True).start()
        self.wait("ready", 30)
    def wait(self, start, seconds=8):
        got = until(lambda: next((l for l in self.lines if l.startswith(start)), None), seconds)
        return got or ""
    def ask(self, line, start):
        self.lines.clear()
        self.p.stdin.write(line + "\n")
        return self.wait(start)

@test("288")
def a_letter_goes_to_other_programs():
    a = App("base")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    deliver("ana", "", raw=RAW)
    until(lambda: a.email("Pictures"), 10)
    a.do("wait 1000")
    a.quit()
    since = time.time()
    d = Desk(os.environ["FOSTA"])
    for k in ("config", "data", "cache"): shutil.copytree(f"{DIR}/base/{k}", d.path(k), dirs_exist_ok=True)
    try:
        d.fosta()
        desk_until(d.windows, 10, "the window")
        hands = subprocess.Popen([os.environ["HANDS"], APP_TESTS + "/../data/keymap/us_ge.xkb"], env=d.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        d.running.append(hands)
        hands.stdout.readline()
        def hand(*lines):
            for l in lines: hands.stdin.write(l + "\n"); hands.stdout.readline(); time.sleep(.02)
        def ctrl(code): hand("key 29 1", "mods 4 0 0 0", f"tap {code}", "key 29 0", "mods 0 0 0 0")
        def where(name, role=None):
            n = d.see(name, role)
            x, y, w, h = d.at(d.owner, n[4], "GetExtents", GLib.Variant("(u)", (0,)), "Component")[0]
            return x + w / 2, y + h / 2
        time.sleep(2)
        d.press("Outside, Pictures", "list item")
        time.sleep(1.5)
        x, y = where("read more", "link")
        hand(f"at {int(x + 120)} {int(y)} 1280 860", "button 272 1", "button 272 0")
        time.sleep(.3)
        ctrl(30); time.sleep(.2); ctrl(46); time.sleep(.3)
        d.shot(os.environ["SHOTS"] + "/clipboard-copied.png")
        g = Other(d)
        subprocess.run(["swaymsg", '[title="Toolkit"]', "focus"], env=d.env, capture_output=True)
        time.sleep(.5)
        html = g.ask("paste html", "pasted html")
        text = g.ask("paste text", "pasted text")
        note(html[:400])
        check("read more" in html and "The end" in html, "the letter arrives as HTML", html[:600])
        got = re.search(r'src="data:image/(png|jpeg);base64,([^"]+)"', html)
        body = base64.b64decode(got.group(2)) if got else b""
        size = struct.unpack(">II", body[16:24]) if body[:4] == b"\x89PNG" else tuple(reversed(struct.unpack(">HH", body[body.index(b"\xff\xc0") + 5:][:4]))) if body[:2] == b"\xff\xd8" else None
        check(size == (120, 50), "its own picture is in it, whole", (size, html[:600]))
        check("cid:" not in html, "and no name that only the letter knows")
        check("pics.rioni" not in html and "t.rioni" not in html, "no address of a picture that was kept back, of a ground or of a tracker", re.findall(r"https?://[^\"')\s]+", html))
        check("A walrus on ice" in html, "but its description")
        check('href="https://rioni.example/more"' in html, "a link stays a link")
        check("read more" in text and "rioni.example/open" not in text, "the plain text", text)
        # A page that is attached, dragged over: as a file, not as text that the other one would show
        x, y = where("page.html", "button")
        rects = json.loads(subprocess.run(["swaymsg", "-t", "get_tree"], env=d.env, capture_output=True, text=True).stdout)
        def find(n): return n["rect"] if n.get("name") == "Toolkit" else next((r for k in n.get("nodes", []) + n.get("floating_nodes", []) for r in [find(k)] if r), None)
        r = find(rects)
        tx, ty = r["x"] + r["width"] / 2, r["y"] + r["height"] / 2
        g.lines.clear()
        hand(f"at {int(x)} {int(y)} 1280 860", "button 272 1")
        for i in range(1, 13): hand(f"at {int(x + (tx - x) * i / 12)} {int(y + (ty - y) * i / 12)} 1280 860"); time.sleep(.06)
        kinds = g.wait("enter")
        d.shot(os.environ["SHOTS"] + "/clipboard-dragged.png")
        hand("button 272 0")
        check("text/uri-list" in kinds, "the attached page can be dragged over as a file", kinds)
        check(kinds and "text/html" not in kinds, "and is not offered as HTML", kinds)
        time.sleep(2)
        h = hits(since)
        check(not h, "nobody has asked the world for anything", h[:10])
        with open(d.path("fosta.log"), errors="replace") as f: log = f.read()
        check("Sanitizer" not in log and "runtime error" not in log, "nothing for the sanitizers", log[-3000:])
    finally: d.end()

until(lambda: os.path.exists(HITS) and "ready" in open(HITS).read(), 20)
sys.exit(kit.run([]))
