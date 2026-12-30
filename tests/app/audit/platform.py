"""What tests/app/audit/platform.sh runs. The hands and the desktop come from tests/tools/wl_desktop.py."""
import os, re, subprocess, sys, time

tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools")
sys.path.insert(0, tools)
source = open(os.path.join(tools, "wl_desktop.py")).read().split("\nrun_all(")[0]
sys.argv[0] = __file__
__file__ = os.path.join(tools, "wl_desktop.py")
exec(compile(source, __file__, "exec"))
KEYMAP = os.path.join(build, "intl.xkb")  # US with dead keys, and Georgian
PROGRAM = os.path.join(build, "program")
FLOAT = 'for_window [app_id="ge.fosta.Mail"] floating enable\n'
CODE = dict(zip("qwertyuiop", range(16, 26))) | dict(zip("asdfghjkl;'", range(30, 41))) | dict(zip("zxcvbnm,./", range(44, 54))) | \
    dict(zip("1234567890-=", range(2, 14))) | {" ": 57, "enter": 28, "tab": 15, "esc": 1, "backspace": 14}


class Fosta(Session):
    """The program with its demo mail, filling a private screen"""

    def __init__(self, name, *args, config="", size=(1200, 900), **more):
        super().__init__(name, config, size=size, **more)
        self.prog = Program(wrap + [PROGRAM, "--demo", "--theme", "dark", *args], self.env, "fosta")
        time.sleep(2)

    def run(self, *a, **k):
        return subprocess.run(a, env=self.env, capture_output=True, timeout=20, **k).stdout

    def keys(self, text, mods=0, layout=0):
        """mods: 1 Shift, 4 Ctrl, 8 Alt"""
        for c in [text] if text in CODE else text:
            shift = 1 if c.isupper() else 0
            self.hands.do(f"mods {mods | shift} 0 0 {layout}", f"tap {CODE[c.lower() if len(c) == 1 else c]}")
            time.sleep(0.03)
        self.hands.do(f"mods 0 0 0 {layout}")
        time.sleep(0.05)

    def click(self, x, y, b=272):
        self.hands.at(x, y); time.sleep(0.05); self.hands.click(b); time.sleep(0.3)

    def pasted(self, *a):
        return self.run("wl-paste", "-n", *a)

    def field(self):
        """All the text of the field that has the focus, by way of the clipboard"""
        self.keys("a", 4); self.keys("c", 4); time.sleep(0.3)
        return self.pasted("-t", "text/plain;charset=utf-8").decode()

    def close(self):
        check(self.prog.p.poll() is None, "the program is still there")
        self.prog.stop(); self.end()


def scales():
    """the lines between the columns are sharp at every scale"""
    s = Fosta("scales")
    for scale in (1, 1.25, 1.5, 1.75, 2):
        s.msg("output", "HEADLESS-1", "scale", str(scale)); time.sleep(1)
        s.shot(f"scale-{scale}")
    s.close()


def compose(s, subject=(740, 372)):
    """A new letter, the cursor in its subject"""
    s.keys("c"); time.sleep(0.8); s.click(*subject)


def keys():
    """layouts, levels, dead keys and repeat, in a subject line"""
    s = Fosta("keys"); compose(s)
    for what, do, want in (
        ("two levels", lambda: s.keys("Abc 1"), "Abc 1"),
        ("Georgian", lambda: s.keys("abg", layout=1), "აბგ"),
        ("a dead key", lambda: (s.keys("'"), s.keys("e"), s.keys("'"), s.keys(" ")), "é'"),
        ("caps lock", lambda: (s.hands.do("mods 0 0 2 0", "tap 30", "mods 0 0 0 0")), "A"),
    ):
        s.keys("a", 4); s.keys("backspace"); do()
        got = s.field(); check(got == want, f"{what}: {got!r}")
    s.keys("a", 4); s.keys("backspace"); s.hands.do("key 48 1"); time.sleep(1.2); s.hands.do("key 48 0"); time.sleep(0.2)
    got = s.field(); check(5 < len(got) < 60 and set(got) == {"b"}, f"a held key repeats: {got!r}")
    s.shot("keys"); s.close()


def pointer():
    """the wheel, two fingers with momentum, and the shapes of the pointer"""
    s = Fosta("pointer"); h = s.hands
    look = lambda name: open(s.shot(name), "rb").read()
    h.at(420, 400); a = look("wheel-0"); h.do("wheel 3"); time.sleep(0.6); b = look("wheel-1"); check(a != b, "the wheel scrolls the list")
    h.do("wheel -9"); time.sleep(0.8)
    for i in range(8): h.do("finger 0 14"); time.sleep(0.012)
    h.do("finger 0 0"); a = look("glide-0"); time.sleep(0.25); b = look("glide-1"); check(a != b, "the list glides on after the fingers are gone")
    time.sleep(2.5); a = look("glide-2"); time.sleep(0.3); check(a == look("glide-3"), "and comes to rest")
    compose(s)
    seen = {}
    for name, (x, y) in {"row": (420, 400), "button": (100, 26), "split": (616, 200)}.items():
        h.at(x - 1, y); h.at(x, y); time.sleep(0.4)
        p = s.shot("shape-" + name, "-c", "-g", f"{x - 16},{y - 16} 40x40"); seen[name] = open(p, "rb").read()
    check(len(set(seen.values())) == 3, "different shapes")
    s.close()


def clipboard():
    """text, HTML, pictures and files; the primary selection"""
    s = Fosta("clip", size=(1536, 960)); h = s.hands
    s.click(420, 130); time.sleep(1.2)
    h.at(728, 399); time.sleep(0.1); h.do("button 272 1"); h.path(728, 399, 1000, 422, 6); h.do("button 272 0"); time.sleep(0.4)
    primary = s.run("wl-paste", "-p", "-n").decode(); check(len(primary) > 20, f"selecting fills the primary selection: {primary!r}")
    s.keys("c", 4); time.sleep(0.4)
    check(s.pasted("-t", "text/plain").decode() == primary, "copied text"); check(len(s.pasted("-t", "text/html")) > 20, "copied HTML")
    s.shot("copied")
    compose(s, (1000, 432))
    p = subprocess.Popen(["wl-copy", "-f", "-p", "middle"], env=s.env); time.sleep(0.3)
    s.click(1000, 432, 274); p.terminate(); got = s.field(); check(got == "middle", f"the middle button pastes what is selected: {got!r}")
    s.keys("tab"); time.sleep(0.2)
    p = subprocess.Popen(["wl-copy", "-f", "-t", "text/html"], env=s.env, stdin=subprocess.PIPE); p.stdin.write(b"one <b>bold</b> word"); p.stdin.close(); time.sleep(0.4)
    s.keys("v", 4); time.sleep(0.5); p.terminate()
    made = os.path.join(work, "picture.png"); s.shot("picture", "-g", "0,0 120x80")
    p = subprocess.Popen(["wl-copy", "-f", "-t", "image/png"], env=s.env, stdin=open(made, "rb")); time.sleep(0.4)
    s.keys("v", 4); time.sleep(0.8); p.terminate()
    s.shot("pasted-picture")
    note = os.path.join(work, "a note.txt"); open(note, "w").write("hello")
    p = subprocess.Popen(["wl-copy", "-f", "-t", "text/uri-list"], env=s.env, stdin=subprocess.PIPE); p.stdin.write(("file://" + note.replace(" ", "%20") + "\r\n").encode()); p.stdin.close(); time.sleep(0.4)
    s.keys("v", 4); time.sleep(0.8); p.terminate()
    s.shot("pasted-file")
    s.keys("a", 4); s.keys("c", 4); time.sleep(0.4); html = s.pasted("-t", "text/html").decode()
    check("<b>bold</b>" in html or "strong" in html or "font-weight" in html, "bold arrives and leaves again: " + html[:300]); check("<img" in html, "the picture is in the letter")
    s.close()


def drop():
    """files from another program into a letter that is being written"""
    names = [os.path.join(work, "report ფ.txt"), os.path.join(work, "two.bin")]
    for n in names: open(n, "w").write("x" * 3000)
    s = Fosta("drop", config=FLOAT + 'for_window [title="Toolkit"] floating enable\n', size=(1800, 900))
    other = Program(["lab-python", os.path.join(tools, "wl_gtk.py"), "Toolkit", *names], s.env, "gtk"); other.wait("^ready$", 40)
    s.msg('[app_id="ge.fosta.Mail"] resize set 1200 860, move position 10 20'); s.msg('[title="Toolkit"] move position 1300 300'); time.sleep(0.6)
    s.click(110, 46); time.sleep(0.8); other.send("give files"); other.wait("^ok")
    h = s.hands
    h.at(1500, 420); time.sleep(0.2); h.do("button 272 1"); h.path(1500, 420, 800, 600, 14); time.sleep(0.4); s.shot("drop-over"); h.do("button 272 0"); time.sleep(1); s.shot("dropped")
    s.close()


def method():
    """an input method in the subject and in the letter"""
    s = Fosta("method"); h = s.hands; compose(s)
    h.do("method"); h.p.ever("method activate")
    h.do("preedit かん"); time.sleep(0.3); s.shot("preedit"); h.do("commit 漢字"); time.sleep(0.3)
    got = s.field(); check(got == "漢字", f"in the subject: {got!r}")
    s.keys("tab"); time.sleep(0.3); h.do("preedit かん"); time.sleep(0.3); s.shot("preedit-letter"); h.do("commit 漢字"); time.sleep(0.3)
    got = s.field(); check(got.startswith("漢字"), f"in the letter: {got!r}")
    s.keys("esc"); s.keys("esc"); time.sleep(0.5); s.keys("/"); time.sleep(0.4); h.do("commit თბილისი"); time.sleep(0.4); s.shot("method-search")
    s.close()


def windows():
    """a letter and a conversation in windows of their own"""
    s = Fosta("windows", config=FLOAT, size=(1700, 1000)); titles = lambda: re.findall(r'"name": "([^"]*Fosta[^"]*|[^"]*)",(?=[^{}]*"app_id": "ge.fosta.Mail")', s.msg("-t", "get_tree"))
    count = lambda: s.msg("-t", "get_tree").count('"app_id": "ge.fosta.Mail"')
    s.keys("j"); time.sleep(0.2); s.keys("O"); time.sleep(1.2); check(count() == 2, f"a conversation in its own window: {count()}"); s.shot("own-window")
    s.keys("r"); time.sleep(1); s.shot("own-window-reply"); check(count() == 3, "the answer opens beside the letter, not behind it")
    s.close()
    s = Fosta("compose-window"); compose(s); s.click(1130, 259); time.sleep(1)
    check(s.msg("-t", "get_tree").count('"app_id": "ge.fosta.Mail"') == 2, "a letter being written in its own window"); s.shot("own-compose")
    s.keys("tab"); s.keys("Still here"); time.sleep(0.4); s.shot("own-compose-typed"); s.close()


def rest():
    """no work at rest, none while hidden"""
    s = Fosta("rest"); pid = s.prog.p.pid; time.sleep(3)
    a = cpu(pid); time.sleep(5); b = cpu(pid); check(b - a <= 1, f"at rest: {b - a} ticks in 5 s")
    s.msg("workspace", "2"); time.sleep(1); a = cpu(pid); time.sleep(5); b = cpu(pid); check(b - a <= 1, f"hidden: {b - a} ticks in 5 s")
    s.close()


run_all({k: globals()[k] for k in ("scales", "keys", "pointer", "clipboard", "drop", "method", "windows", "rest")})
