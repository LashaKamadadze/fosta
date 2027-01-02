"""The Wayland back end beside real programs: drags and the clipboard with GTK 4 and Qt 6, our own title bar in
labwc and weston, touch in a nested sway, several outputs and seats, pointer shapes. Run by wl_session.sh desktop.
"""
from wl_lab import *

KEYMAP = os.path.join(here, "../data/keymap/us_ge.xkb")
GREY = (0x17, 0x20, 0x2C)
STATIC = "default_border none\nfocus_follows_mouse no\nseat * hide_cursor 0\nseat * xcursor_theme Adwaita 24\n"


def lab_env(name):
    env = base_env(name)
    env.update(XCURSOR_THEME="Adwaita", XCURSOR_SIZE="24", XCURSOR_PATH=os.environ["LAB_ICONS"], GTK_A11Y="none", GSK_RENDERER="cairo", GDK_BACKEND="wayland",
               QT_QPA_PLATFORM="wayland", GSETTINGS_BACKEND="memory", GTK_USE_PORTAL="0", GDK_DEBUG="no-portals", LC_ALL="C.UTF-8", NO_AT_BRIDGE="1",
               XDG_DATA_DIRS=os.environ["LAB_SCHEMAS"] + ":" + env.get("XDG_DATA_DIRS", ""))
    return env


class Session:
    """A headless sway with hands."""

    def __init__(self, name, config="", outputs=1, size=(1200, 900), seat=None, scale_line=True):
        self.env, self.size = lab_env(name), size
        self.env["WLR_HEADLESS_OUTPUTS"] = str(outputs)
        conf = os.path.join(work, name + ".conf")
        first = f"output HEADLESS-1 mode {size[0]}x{size[1]} position 0 0 scale 1\n" if scale_line else ""
        open(conf, "w").write(first + STATIC + config)
        self.server = Program(["sway", "-c", conf], self.env, "sway")
        wait_socket(self.env)
        time.sleep(0.5)
        for f in os.listdir(self.env["XDG_RUNTIME_DIR"]):
            if f.startswith("sway-ipc"):
                self.env["SWAYSOCK"] = os.path.join(self.env["XDG_RUNTIME_DIR"], f)
        self.hands = Hands(self.env, size, seat)

    def msg(self, *a):
        return subprocess.run(["swaymsg", *a], env=self.env, capture_output=True, text=True, timeout=10).stdout

    def rect(self, title):
        text = self.msg("-t", "get_tree").split(f'"name": "{title}"')[0].rsplit('"type"', 1)[1]
        return [int(v) for v in re.search(r'"rect": \{\s*"x": (-?\d+),\s*"y": (-?\d+),\s*"width": (\d+),\s*"height": (\d+)', text).groups()]

    def shot(self, name, *a):
        path = os.path.join(work, name + ".png")
        subprocess.run(["grim", *a, path], env=self.env, timeout=20)
        return path

    def end(self):
        self.hands.stop()
        self.server.stop()


class Hands:
    def __init__(self, env, size, seat=None):
        self.size = size
        self.p = Program([os.path.join(build, "wl_input"), KEYMAP] + ([seat] if seat else []), env, "input")
        self.p.wait("^ready$")

    def do(self, *lines):
        for line in lines:
            self.p.send(line)
            self.p.wait("^ok$")

    def at(self, x, y):
        self.do(f"at {int(x)} {int(y)} {self.size[0]} {self.size[1]}")

    def click(self, b=272):
        self.do(f"button {b} 1", f"button {b} 0")

    def path(self, x0, y0, x1, y1, steps=8):
        for i in range(1, steps + 1):
            self.at(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps)
            time.sleep(0.03)

    def stop(self):
        self.p.stop()


def demo_in(env):
    d = Program(wrap + [os.path.join(build, "wl_demo")], env, "demo")
    d.wait("^ready$")
    return d


def without(env, *interfaces):
    """The environment for one program that shall not see these globals: as on compositors that lack them."""
    path = os.path.join(env["XDG_RUNTIME_DIR"], "relay")
    Program(["lab-python", os.path.join(here, "wl_touch.py"), path, os.path.join(env["XDG_RUNTIME_DIR"], env["WAYLAND_DISPLAY"])], dict(env, HIDE=" ".join(interfaces)), "relay")
    time.sleep(0.4)
    return dict(env, WAYLAND_DISPLAY=path)


# ── Other programs ──────────────────────────────────────────────
def toolkit(name, script):
    s = Session(name, f"for_window [title=\"Toolkit\"] floating enable\nfor_window [title=\"Demo\"] floating enable\n")
    files = [os.path.join(work, "from toolkit ფ.txt"), os.path.join(work, "two.bin")]
    open(files[0], "w").write("file one")
    open(files[1], "wb").write(bytes(range(256)) * 10)
    demo = demo_in(s.env)
    other = Program(["lab-python", os.path.join(here, script), "Toolkit", *files], s.env, name)
    other.wait("^ready$", 40)
    time.sleep(0.5)
    s.msg('[title="Demo"] move position 50 200'); s.msg('[title="Toolkit"] move position 650 200')
    time.sleep(0.6)
    h = s.hands
    ours, theirs = (250, 350), (850, 350)

    def drag(a, b, start=None):
        h.at(*a); time.sleep(0.1)
        h.do("button 272 1"); time.sleep(0.1)
        if start: demo.wait("button 0 down"); demo.send(start); time.sleep(0.3)
        h.path(*a, *b)
        time.sleep(0.25)
        h.do("button 272 0")

    print(" ", "drag out", flush=True)
    for kind, want in (("text", r"dropped text 'from fosta ფოსტა'"), ("html", r"dropped html .*<b>from fosta ფ</b>"),
                       ("files", r"dropped files .*/private/წერილი nino.eml \d+ b'From: nino@example.org"), ("image", r"dropped image 64x32 first \[44, 95, 147, 255\]")):
        other.send("want " + kind); other.wait("^ok")
        demo.drain()
        drag(ours, theirs, "dragas " + kind)
        demo.wait(r"0 button 0 up .* at -10000")
        other.wait(want)
        made = [l for l in demo.lines if l.startswith("made ")]
        h.at(*ours); h.at(ours[0] + 3, ours[1]); demo.wait("0 motion")
    private = os.path.join(s.env["XDG_RUNTIME_DIR"], "private")
    check(os.stat(private).st_mode & 0o777 == 0o700 and all(os.stat(os.path.join(private, f)).st_mode & 0o777 == 0o600 for f in os.listdir(private)), "the file is private")
    check("made message/rfc822" not in made, "types that nobody wants are not made")

    print(" ", "drag in", flush=True)
    who = script[3:-3]
    for kind, mime, want in (("text", "text/plain", rf"0 drop text/plain \d+ \[from {who} ფოსტა\]"), ("html", "text/html", rf"0 drop text/html .*<i>from {who} ფ</i>"),
                             ("files", "text/uri-list", r"0 drop text/uri-list \d+ \[file://.*from%20toolkit%20%E1%83%A4.txt")):
        other.send("give " + kind); other.wait("^ok")
        demo.send("want " + mime)
        other.drain()
        drag(theirs, ours)
        demo.wait(rf"0 over .*{re.escape(mime)}")
        demo.wait(want)
        other.wait("drag end")
    demo.send("refuse")
    drag(theirs, ours); demo.wait("0 drag leave"); demo.send("accept")

    print(" ", "clipboard", flush=True)
    for kind, copy, want in (("text", "copy ours ფ", r"pasted text 'ours ფ'"), ("html", "copy x", r"pasted html .*<b>rich</b>"),
                             ("image", "copyas image", r"pasted image 64x32 first \[44, 95, 147, 255\]"), ("files", "copyas files", r"pasted files .*nino.eml \d+ b'From: nino")):
        h.at(ours[0], 300); h.click(); demo.wait("button 0 up")
        demo.send(copy); time.sleep(0.4)
        s.msg('[title="Toolkit"] focus'); time.sleep(0.4)
        other.send("paste " + kind); other.wait(want)
    for kind, paste, want in (("text", "paste", rf"pasted text/plain \d+ \[from {who} ფოსტა\]"), ("html", "pastehtml", rf"pasted text/html .*from {who} ფ"),
                              ("image", "pasteimage", r"picture image/png 40x30 first ffc8385a"), ("files", "pastefiles", r"pasted text/uri-list .*(from%20toolkit|hash)")):
        h.at(*theirs); h.click(); time.sleep(0.3)
        other.send("copy " + kind); other.wait("copied .* True"); time.sleep(0.4)
        s.msg('[title="Demo"] focus'); time.sleep(0.4)
        demo.send(paste); demo.wait(want)
    other.send("quit"); other.wait("^bye$")
    finish(demo)
    s.end()


def app():
    """The program itself with its demo mail: a letter and an attachment dragged into GTK."""
    fosta = os.path.join(build, "fosta")
    if not os.path.exists(fosta):
        return print("   (skipped: no", fosta + ")")
    s = Session("app", 'for_window [title="Toolkit"] floating enable\nfor_window [app_id="ge.fosta.Mail"] floating enable\n', size=(1800, 900))
    prog = Program(wrap + [fosta, "--demo", "--theme", "dark"], s.env, "fosta")
    other = Program(["lab-python", os.path.join(here, "wl_gtk.py"), "Toolkit"], s.env, "gtk"); other.wait("^ready$", 40)
    time.sleep(1.5)
    s.msg('[app_id="ge.fosta.Mail"] resize set 1200 860, move position 10 20'); s.msg('[title="Toolkit"] move position 1260 300'); time.sleep(1)
    s.shot("app")
    other.send("want files"); other.wait("^ok")
    h = s.hands

    def out(what, x, y, want):
        h.at(x, y); time.sleep(0.4); h.do("button 272 1"); time.sleep(0.15)
        h.path(x, y, 1500, 420, 24); time.sleep(0.6); s.shot("app-" + what)
        h.do("button 272 0"); other.wait(want); time.sleep(0.4)
    out("letter", 420, 380, r"dropped files /\S+/fosta-open/drag-\d+/.+\.eml \d+ b'")
    h.at(430, 693); h.click(); time.sleep(0.8)          # Davit's letters: the first one has a file
    h.at(860, 173); h.click(); time.sleep(1.2); s.shot("app-opened")
    out("attachment", 790, 657, r"dropped files /.+/motors\.log 208 b'")
    path = [l for l in other.lines if "motors.log" in l][-1].split()[2]
    check(os.stat(path).st_mode & 0o777 == 0o400 and os.stat(os.path.dirname(path)).st_mode & 0o777 == 0o700, "the attachment's file is private, and to be read only")
    check(prog.p.poll() is None, "the program is still there")
    prog.stop(); other.stop(); s.end()


def clipboard():
    """wl-copy and wl-paste: pictures and files, both ways, byte for byte."""
    s = Session("clipboard")
    demo = demo_in(s.env); demo.wait("0 focus 1"); time.sleep(0.6)
    s.hands.at(300, 300); s.hands.click(); demo.wait("button 0 up")
    run = lambda *a, **k: subprocess.run(a, env=s.env, capture_output=True, timeout=20, **k)
    demo.send("copyas image"); time.sleep(0.4)
    png = run("wl-paste", "-t", "image/png").stdout
    path = os.path.join(work, "clip.png"); open(path, "wb").write(png)
    check(read_png(path)[:2] == (64, 32) and read_png(path)[2](5, 5) == (0x2C, 0x5F, 0x93), "our picture through wl-paste")
    demo.send("pasteimage"); demo.wait("picture image/png 64x32")
    demo.send("copyas files"); time.sleep(0.4)
    uris = run("wl-paste", "-n", "-t", "text/uri-list").stdout.decode()
    check(re.fullmatch(r"file:///\S+nino\.eml\r\n", uris), f"files: {uris!r}")
    check(run("wl-paste", "-n", "-t", "x-special/gnome-copied-files").stdout.decode() == "copy\n" + uris.strip(), "files as GNOME wants them")

    def copying(mime, data):
        p = subprocess.Popen(["wl-copy", "-f", "-t", mime], env=s.env, stdin=subprocess.PIPE)
        p.stdin.write(data); p.stdin.close(); time.sleep(0.5)
        return p
    p = copying("image/png", png)
    demo.send("has"); demo.wait("has text 0 image 1")
    demo.send("pasteimage"); demo.wait("picture image/png 64x32 first ff2c5f93")
    p.terminate(); p.wait()
    p = copying("text/uri-list", b"file:///tmp/a%20b\r\nfile:///tmp/c\r\n"); demo.send("pastefiles"); demo.wait(r"pasted text/uri-list 34 \[file:///tmp/a%20b"); p.terminate(); p.wait()
    p = copying("x-special/gnome-copied-files", b"cut\nfile:///tmp/a%20b\nfile:///tmp/c"); demo.send("pastefiles"); demo.wait(r"pasted text/uri-list 34 \[file:///tmp/a%20b"); p.terminate(); p.wait()
    finish(demo)
    s.end()


# ── Our own title bar ───────────────────────────────────────────
def title_bar(demo, h, where, name, menu_shot, can_maximize=True):
    """Every edge and corner, moving, double click and the menu. where: the window's rectangle on the screen."""
    x, y, w, hh = where()
    print("  ", name, "window at", (x, y, w, hh), flush=True)
    for edge, fx, fy, dx, dy, dw, dh in (("E", 1, .5, 40, 0, 40, 0), ("S", .5, 1, 0, 30, 0, 30), ("W", 0, .5, -30, 0, 30, 0), ("N", .5, 0, 0, -20, 0, 20),
                                         ("SE", 1, 1, 30, 20, 30, 20), ("NW", 0, 0, -20, -20, 20, 20), ("NE", 1, 0, 20, -10, 20, 10), ("SW", 0, 1, -10, 20, 10, 20)):
        x, y, w, hh = where()
        px, py = x + min(max(w * fx, 2), w - 3), y + min(max(hh * fy, 2), hh - 3)
        h.at(px, py); time.sleep(0.1)
        h.do("button 272 1"); time.sleep(0.15)
        h.path(px, py, px + dx, py + dy, 6)
        time.sleep(0.1)
        h.do("button 272 0"); time.sleep(0.35)
        n = where()
        check(abs(n[2] - w - dw) <= 2 and abs(n[3] - hh - dh) <= 2, f"{name} edge {edge}: {(x, y, w, hh)} became {n}")
        still_x, still_y = (n[0] + n[2] - x - w if dx < 0 else n[0] - x), (n[1] + n[3] - y - hh if dy < 0 else n[1] - y)
        check(abs(still_x) <= 2 and abs(still_y) <= 2, f"{name} edge {edge}: the other side stays: {(x, y, w, hh)} became {n}")
    x, y, w, hh = where()
    h.at(x + 100, y + 18); h.do("button 272 1"); time.sleep(0.1)
    h.path(x + 100, y + 18, x + 160, y + 58); time.sleep(0.1); h.do("button 272 0"); time.sleep(0.4)
    n = where()
    check(abs(n[0] - x - 60) <= 8 and abs(n[1] - y - 40) <= 8 and n[2:] == [w, hh], f"{name} moved: {(x, y, w, hh)} became {n}")
    x, y, w, hh = n
    demo.drain()
    h.at(x + 200, y + 18); time.sleep(0.5); h.click(273); time.sleep(0.6)
    menu_shot()
    h.do("tap 1"); time.sleep(0.4)
    h.at(x + 30, y + hh - 40); h.click(); time.sleep(0.5)
    if can_maximize:
        h.at(x + 200, y + 18); h.click(); h.click()
        demo.wait("0 resize"); time.sleep(0.3)
        demo.send("state"); demo.wait("maximized 1")
        m = where()
        h.at(m[0] + 200, m[1] + 18); time.sleep(0.6); h.click(); h.click(); time.sleep(0.5)
        demo.send("state"); demo.wait("maximized 0")
        check(where()[2:] == [w, hh], f"{name}: the old size is back")


def find_window(path):
    """Our window in a picture: blue line at the left, red at the top, white right, green below."""
    w, h, px = read_png(path)
    for y in range(0, h, 7):
        row = [x for x in range(w) if px(x, y) == (0, 0, 255)]
        if not row:
            continue
        x = row[0]
        top = y
        while top > 0 and px(x, top - 1) == (0, 0, 255):
            top -= 1
        if px(x, top) == (0, 0, 255):
            top -= 1 if top and px(x + 5, top - 1) == (255, 0, 0) else 0
        bottom = y
        while bottom + 1 < h and px(x, bottom + 1) in ((0, 0, 255), (0, 255, 0)):
            bottom += 1
        mid = (top + bottom) // 2
        right = next((i for i in range(x + 1, w) if px(i, mid) == (255, 255, 255)), w - 1)
        return [x, top, right - x + 1, bottom - top + 1]
    return None


def labwc_with(size, tag):
    env = lab_env(tag)
    conf = os.path.join(work, tag + "-conf"); os.makedirs(conf)
    open(os.path.join(conf, "rc.xml"), "w").write('<?xml version="1.0"?><labwc_config><core><decoration>client</decoration></core></labwc_config>')
    server = Program(["labwc", "-C", conf], env, "labwc")
    wait_socket(env)
    time.sleep(1)
    subprocess.run(["wlr-randr", "--output", "HEADLESS-1", "--custom-mode", f"{size[0]}x{size[1]}"], env=env, capture_output=True)
    time.sleep(0.4)

    def shot(name):
        path = os.path.join(work, name + ".png")
        subprocess.run(["grim", path], env=env)
        return path
    return server, env, Hands(env, size), shot


def labwc():
    server, env, h, shot = labwc_with((1200, 900), "labwc")
    demo = demo_in(without(env, "zxdg_decoration_manager_v1")); time.sleep(0.8)
    demo.send("state"); demo.wait("decorated 0")

    def where():
        time.sleep(0.15)
        return find_window(shot("labwc"))
    title_bar(demo, h, where, "labwc", lambda: shot("labwc-menu"))
    finish(demo); h.stop(); server.stop()


def app_bar():
    """The program's own title bar and edges, on a black screen."""
    server, env, h, shot = labwc_with((1800, 1100), "app-bar")
    prog = Program(wrap + [os.path.join(build, "fosta"), "--demo", "--theme", "dark"], without(env, "zxdg_decoration_manager_v1"), "fosta")
    time.sleep(2.5)

    def where(name="app-bar"):
        w, hh, px = read_png(shot(name))
        rows = [y for y in range(0, hh, 1) if any(px(x, y) != (0, 0, 0) for x in range(0, w, 60))]
        cols = [x for x in range(0, w, 1) if any(px(x, y) != (0, 0, 0) for y in range(0, hh, 60))]
        return [cols[0], rows[0], cols[-1] - cols[0] + 1, rows[-1] - rows[0] + 1]

    def pull(x0, y0, x1, y1):
        h.at(x0, y0); time.sleep(0.3); h.do("button 272 1"); time.sleep(0.2)
        h.path(x0, y0, x1, y1, 10); time.sleep(0.2); h.do("button 272 0"); time.sleep(0.7)
    x, y, w, hh = where()
    pull(x + w - 3, y + hh - 3, x + w - 103, y + hh - 63)
    n = where()
    check(abs(n[2] - w + 100) <= 3 and abs(n[3] - hh + 60) <= 3, f"resized by the corner: {(x, y, w, hh)} became {n}")
    x, y, w, hh = n
    pull(x + 1, y + hh // 2, x + 61, y + hh // 2)
    n = where()
    check(abs(n[0] - x - 60) <= 3 and abs(n[2] - w + 60) <= 3, f"resized by the left edge: {(x, y, w, hh)} became {n}")
    x, y, w, hh = n
    pull(x + 200, y + 16, x + 280, y + 66)
    n = where("app-bar-moved")
    check(abs(n[0] - x - 80) <= 12 and abs(n[1] - y - 50) <= 12 and n[2:] == [w, hh], f"moved: {(x, y, w, hh)} became {n}")
    h.at(n[0] + 200, n[1] + 16); time.sleep(0.6); h.click(); h.click(); time.sleep(1)
    m = where("app-bar-maximized")
    check(m[2] >= 1790 and m[3] >= 1000, f"maximised: {m}")
    h.at(m[0] + 200, m[1] + 16); time.sleep(0.6); h.click(); h.click(); time.sleep(1)
    check(where()[2:] == [w, hh], "and back")
    prog.stop(); h.stop(); server.stop()


def weston_in(s, through=None):
    """weston has no virtual input: it runs inside a sway that has. Returns it and the environment inside."""
    host = s.env["XDG_RUNTIME_DIR"]
    env = dict(s.env, XDG_RUNTIME_DIR=os.path.join(host, "in"), WAYLAND_DISPLAY=through or os.path.join(host, s.env["WAYLAND_DISPLAY"]))
    os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
    ini = os.path.join(work, "weston.ini"); open(ini, "w").write("[shell]\npanel-position=none\nlocking=false\nbackground-color=0xff404040\nanimation=none\nstartup-animation=none\n")
    server = Program(["weston", "--backend=wayland", "--renderer=pixman", "--width=1200", "--height=900", "-c", ini], env, "weston")
    inner = dict(env); inner.pop("WAYLAND_DISPLAY")
    if not wait_socket(inner): print("\n".join(server.lines[-14:]))
    time.sleep(1.5)
    return server, inner


HOST = 'for_window [app_id=".*"] fullscreen enable\n'


def weston():
    s = Session("weston-host", HOST)
    server, inner = weston_in(s)
    demo = demo_in(inner); time.sleep(0.8)
    demo.send("state"); demo.wait("decorated 0")

    def where():
        s.hands.at(1190, 890); time.sleep(0.25)  # weston paints its own pointer: out of the picture with it
        return find_window(s.shot("weston"))
    title_bar(demo, s.hands, where, "weston", lambda: s.shot("weston-menu"))
    finish(demo); server.stop(); s.end()


# ── Touch ───────────────────────────────────────────────────────
def touch_screen(s, margin=0):
    """A relay before the parent, and a function that moves fingers on it."""
    run = os.path.join(s.env["XDG_RUNTIME_DIR"], "in"); os.makedirs(run, mode=0o700)
    screen = Program(["lab-python", os.path.join(here, "wl_touch.py"), os.path.join(run, "relay"), os.path.join(s.env["XDG_RUNTIME_DIR"], s.env["WAYLAND_DISPLAY"])], s.env, "touch screen")
    time.sleep(0.5)

    def finger(*lines):
        for line in lines:
            word, *n = line.split()
            if len(n) == 3: n[1:] = [str(int(n[1]) + margin), str(int(n[2]) + margin)]
            screen.send(" ".join([word, *n])); screen.wait("^ok [1-9]")
    return screen, finger, run


def touch():
    s = Session("touch-host")
    screen, finger, run = touch_screen(s)
    server, env = nested_sway(s, run, 'for_window [title="Demo"] floating enable\n')
    msg = lambda *a: subprocess.run(["swaymsg", *a], env=env, capture_output=True, text=True, timeout=10).stdout
    s.env = dict(env)
    demo = demo_in(env)
    time.sleep(0.5)
    msg('[title="Demo"] move position 50 200'); time.sleep(0.6)
    demo.drain()
    finger("down 1 250 350", "up 1")
    demo.wait(r"scroll 0.00 0.00 smooth touch"); demo.wait(r"motion 200.00 150.00 touch"); demo.wait(r"button 0 down .*touch"); demo.wait("button 0 up .*touch"); demo.wait("0 leave")
    finger("down 1 250 350", "move 1 250 320", "move 1 250 300", "up 1")
    demo.wait(r"scroll 0.00 30.00 smooth touch"); demo.wait(r"scroll 0.00 20.00 smooth touch"); demo.wait(r"scroll 0.00 0.00 smooth stop touch")
    finger("down 1 250 350"); time.sleep(0.8); finger("up 1"); demo.wait(r"button 1 down .*touch"); demo.wait("button 1 up")
    finger("down 1 250 350"); time.sleep(0.8); finger("move 1 280 350", "move 1 300 360", "up 1")
    demo.wait(r"button 0 down .*at 200 150 touch"); demo.wait(r"motion 250.00 160.00 touch"); demo.wait(r"button 0 up .*at 250 160 touch")
    finger("down 1 200 350", "down 2 300 350", "move 2 330 350", "up 1", "up 2"); demo.wait(r"scroll 0.00 -35.00 touch ctrl")
    finger("down 1 200 350", "down 2 300 350", "up 2", "up 1"); demo.wait(r"button 1 down .*at 150 150 touch")
    finish(demo); server.stop(); screen.stop(); s.end()


def nested_sway(s, run, config):
    conf = os.path.join(work, "inner.conf"); open(conf, "w").write(STATIC + config)
    env = dict(s.env, XDG_RUNTIME_DIR=run, WLR_BACKENDS="wayland", WAYLAND_DISPLAY=os.path.join(run, "relay")); env.pop("SWAYSOCK")
    server = Program(["sway", "-c", conf], env, "inner sway")
    if not wait_socket(env): print("\n".join(server.lines[-14:]))
    time.sleep(1.2)
    env["SWAYSOCK"] = next(os.path.join(run, f) for f in os.listdir(run) if f.startswith("sway-ipc"))
    return server, env


def app_touch():
    """The program itself, by finger. Pictures to look at: WORK/touch-*.png (KEEP=1)."""
    s = Session("app-touch")
    screen, finger, run = touch_screen(s)
    server, env = nested_sway(s, run, "")
    prog = Program(wrap + [os.path.join(build, "fosta"), "--demo", "--theme", "dark"], env, "fosta")
    time.sleep(2.5)
    s.env = env
    shots = {}

    def look(name):
        shots[name] = open(s.shot("touch-" + name), "rb").read()
    look("start")
    finger("down 1 420 500", "up 1"); time.sleep(1); look("tap")
    finger("down 1 420 700")
    for i in range(12): finger(f"move 1 420 {700 - i * 25}"); time.sleep(0.016)
    finger("up 1"); time.sleep(3); look("swipe")  # until it has stopped gliding: a finger that catches it does only that
    finger("down 1 420 400"); time.sleep(0.8); look("held"); finger("up 1"); time.sleep(0.5); look("menu")
    finger("down 1 900 850", "up 1"); time.sleep(0.5); look("closed")
    finger("down 1 420 400"); time.sleep(0.8)
    for i in range(1, 11): finger(f"move 1 {420 - i * 32} {400 + i * 5}"); time.sleep(0.03)
    look("dragging"); finger("up 1"); time.sleep(0.8); look("dropped")
    names = list(shots)
    check(all(shots[a] != shots[b] for a, b in zip(names, names[1:])), "every gesture changes something")
    check(prog.p.poll() is None, "the program is still there")
    prog.stop(); server.stop(); screen.stop(); s.end()


def settings_of(run):
    """What the demo has written down: in a folder of its own beside the files it hands out (demo_home.c)"""
    found = [os.path.join(d, f) for d, _, files in os.walk(run) for f in files if f == "settings"]
    return "".join(open(f).read() for f in found)


def beside_touch():
    """The day beside the mail by finger, and a letter that leaves the window with the mouse and comes back onto a time. Pictures: WORK/bt-*.png (KEEP=1)."""
    s = Session("beside-touch", size=(1400, 900))
    screen, finger, run = touch_screen(s)
    server, env = nested_sway(s, run, "")
    subprocess.run(["swaymsg", "output * mode 1400x900"], env=env, capture_output=True)
    prog = Program(wrap + [os.path.join(build, "fosta"), "--demo", "--theme", "dark"], env, "fosta")
    time.sleep(3)
    s.env = env
    shots = {}

    def look(name):
        time.sleep(0.5); p = s.shot("bt-" + name); shots[name] = open(p, "rb").read()
        return read_png(p)
    w, h, px = look("start")
    check((w, h) == (1400, 900), f"the inner screen is {w}x{h}")

    def tap(x, y): finger(f"down 1 {x} {y}", "up 1")

    def slide(x, y, dx, dy, steps=12):
        finger(f"down 1 {x} {y}")
        for i in range(1, steps + 1): finger(f"move 1 {x + dx * i // steps} {y + dy * i // steps}"); time.sleep(0.016)
        finger("up 1")
    # A swipe over a letter that nobody finishes: taken away by the compositor, or by a second finger
    def rows(name): px = look(name)[2]; return [px(x, y) for x in range(252, 600, 9) for y in range(90, 700, 7)]
    was = rows("rows")
    for how in ("cancel",), ("down 2 300 600", "up 2", "up 1"):
        finger("down 1 560 300")
        for i in range(1, 13): finger(f"move 1 {560 - 20 * i} 300"); time.sleep(0.016)
        finger(*how); time.sleep(1.2)
        check(rows("taken-" + how[0].split()[0]) == was, "nothing came of a swipe that ended with " + how[0])
    # A letter that is held and carried onto the trash, and then the second finger: it is where it was
    finger("down 1 440 300"); time.sleep(0.9)
    for i in range(1, 17): finger(f"move 1 {440 - 340 * i // 16} {300 + 212 * i // 16}"); time.sleep(0.02)
    time.sleep(0.3); finger("down 2 800 600"); time.sleep(0.1); finger("up 1", "up 2"); time.sleep(1.2)
    check(rows("carried") == was, "nothing came of a letter that was carried when a second finger came")
    shots.clear(); look("start")
    tap(w - 28, 26); time.sleep(0.6); look("open")
    slide(w - 60, 700, -180, 0); time.sleep(0.6); look("next-day")
    slide(w - 240, 700, 180, 0); time.sleep(0.6); look("day-before")
    slide(w - 120, 700, 0, -200); time.sleep(2.5); look("scrolled")
    finger(f"down 1 {w - 200} 500", f"down 2 {w - 100} 500")  # two fingers apart: taller hours
    for i in range(1, 13): finger(f"move 1 {w - 200 - 4 * i} {500 - 10 * i}", f"move 2 {w - 100 + 4 * i} {500 + 10 * i}"); time.sleep(0.016)
    finger("up 1", "up 2"); look("pinched")
    tap(w - 120, 850); time.sleep(0.5); look("new-event")
    tap(w - 700, 300); time.sleep(0.5); look("shut")
    names = list(shots)
    check(all(shots[a] != shots[b] for a, b in zip(names, names[1:])), "every gesture changes something: " + str([a for a, b in zip(names, names[1:]) if shots[a] == shots[b]]))
    now = settings_of(run)
    check("calendar.beside = yes" in now, "the button opened it")
    tall = re.search(r"calendar.hour = (\d+)", now)
    check(tall and int(tall[1]) > 60, "the hours have grown: " + str(tall and tall[1]))
    check(prog.p.poll() is None, "the program is still there")
    prog.stop(); server.stop(); screen.stop(); s.end()


def drag_back():
    """A letter out of the window and in again, with a real compositor: it is a letter still, and falls on a time"""
    s = Session("drag-back", 'for_window [app_id="ge.fosta.Mail"] floating enable\n', size=(1700, 1000))
    prog = Program(wrap + [os.path.join(build, "fosta"), "--demo", "--theme", "dark"], s.env, "fosta"); time.sleep(3)
    s.msg('[app_id="ge.fosta.Mail"] resize set 1400 900, move position 20 20'); time.sleep(1)
    h = s.hands
    h.at(20 + 1400 - 28, 20 + 26); h.click(); time.sleep(0.8); s.shot("db-open")
    h.at(440, 390); time.sleep(0.4); h.do("button 272 1"); time.sleep(0.15)
    h.path(440, 390, 1600, 500, 24); time.sleep(1.2); s.shot("db-out")
    h.path(1600, 500, 1300, 700, 16); time.sleep(0.6); a = open(s.shot("db-back"), "rb").read()
    h.do("button 272 0"); time.sleep(1); b = open(s.shot("db-dropped"), "rb").read()
    check(a != b, "it was taken")
    w, hh, px = read_png(s.shot("db-form"))
    check(sum(px(20 + 30, 20 + 26)) < 400, "the form of the event lies over the window: the yellow button is dim")
    check(prog.p.poll() is None, "the program is still there")
    prog.stop(); s.end()


def drag_ctrl():
    """Ctrl goes down when a letter that has come back rests over a mailbox: then it is copied there, and stays where it was"""
    s = Session("drag-ctrl", 'for_window [app_id="ge.fosta.Mail"] floating enable\n', size=(1700, 1000))
    prog = Program(wrap + [os.path.join(build, "fosta"), "--demo", "--theme", "dark"], s.env, "fosta"); time.sleep(3)
    s.msg('[app_id="ge.fosta.Mail"] resize set 1400 900, move position 20 20'); time.sleep(1)
    h = s.hands

    def rows(name): px = read_png(s.shot("dc-" + name))[2]; return [px(x, y) for x in range(400, 620, 4) for y in range(270, 780, 3)]  # beside the shadow of the menu
    def onto_house(name, ctrl):
        h.at(440, 390); time.sleep(0.4); h.do("button 272 1"); time.sleep(0.15)
        h.path(440, 390, 1600, 500, 24); time.sleep(1.2)
        h.path(1600, 500, 100, 660, 16); time.sleep(0.5)
        if ctrl: h.do("mods 4 0 0 0"); time.sleep(0.3)
        if ctrl: h.do("button 272 0", "mods 0 0 0 0")  # let go of in the same moment
        else: h.do("button 272 0")
        time.sleep(1.2)
        if not ctrl: h.at(900, 950); time.sleep(.8)
        return rows(name)
    def house(name): h.at(100, 660); h.click(); h.at(900, 950); time.sleep(1); is_ = rows(name); h.at(100, 92); h.click(); h.at(900, 950); time.sleep(1); return is_
    empty = house("house"); was = rows("before")
    # sway says only after the drop what is down: it is asked. Nothing has happened yet; "Copy to a mailbox" is the second
    check(onto_house("asked", True) == was, "with Ctrl nothing happens before somebody says so")
    h.do("tap 108", "tap 108", "tap 28"); h.at(900, 950); time.sleep(1.2)
    check(rows("copied") == was, "a copy: the letter is still in the list")
    there = house("house-copied"); check(there != empty, "and it is in the other mailbox as well")
    onto_house("moved", False)
    if rows("asked-too") == was: h.do("tap 108", "tap 28"); h.at(900, 950); time.sleep(1.2)
    check(rows("moved") != was, "without Ctrl it is gone from there")
    check(prog.p.poll() is None, "the program is still there")
    prog.stop(); s.end()


def touch_drag():
    """Moving the window and dragging into another program, by finger. sway allows neither to anybody
    (it takes a move only from a mouse button, and its touch grab leaves the drag where it began), weston does."""
    s = Session("drag-host", HOST)
    screen, finger, run = touch_screen(s, 32)  # the shadow around weston's own window
    server, env = weston_in(s, os.path.join(run, "relay"))
    other = Program(["lab-python", os.path.join(here, "wl_gtk.py"), "Toolkit"], env, "gtk"); other.wait("^ready$", 40); time.sleep(0.6)
    w, h, px = read_png(s.shot("gtk-alone"))
    lit = [(x, y) for y in range(40, h - 20, 5) for x in range(20, w - 20, 5) if sum(px(x, y)) > 600 and (x > 130 or y > 130)]  # weston's pointer rests at 100, 100
    gx, gy = min(p[0] for p in lit), min(p[1] for p in lit)
    gx2, gy2 = max(p[0] for p in lit), max(p[1] for p in lit)
    demo = demo_in(env); time.sleep(0.8)
    x, y, dw, dh = find_window(s.shot("both"))

    def slide(ax, ay, bx, by, steps=14):
        for i in range(1, steps + 1):
            finger(f"move 1 {ax + (bx - ax) * i // steps} {ay + (by - ay) * i // steps}"); time.sleep(0.03)
    # The title bar, held first; to the corner that leaves the other window free
    tx = 20 if gx + gx2 > w else w - 30 - dw
    ty = 40 if gy + gy2 > h else h - 30 - dh
    finger(f"down 1 {x + 100} {y + 18}"); time.sleep(0.8)
    slide(x + 100, y + 18, tx + 100, ty + 18); finger("up 1"); time.sleep(0.5)
    n = find_window(s.shot("moved"))
    check(abs(n[0] - tx) <= 60 and abs(n[1] - ty) <= 60,  # it starts counting after the first step
          f"moved by finger to {tx, ty}: {(x, y)} became {n}")
    demo.wait("button 0 up .*at -10000 -10000 touch")
    x, y = n[:2]
    demo.drain(); finger(f"down 1 {x + 200} {y + 150}", "up 1"); demo.wait("button 0 down .*at 200 150 touch")
    # Hold a thing and drag it into the other program
    free = next((a, b) for a in range(gx + 40, gx2 - 40, 20) for b in range(gy + 70, gy2 - 40, 20) if not (x - 10 < a < x + dw + 10 and y - 10 < b < y + dh + 10))
    other.send("want text"); other.wait("^ok"); demo.drain()
    finger(f"down 1 {x + 200} {y + 150}"); time.sleep(0.8); finger(f"move 1 {x + 225} {y + 150}"); demo.wait("button 0 down")
    demo.send("dragas text"); time.sleep(0.4)
    slide(x + 225, y + 150, *free); time.sleep(0.4); s.shot("touch-drag"); finger("up 1")
    demo.wait("button 0 up .*at -10000"); other.wait("dropped text 'from fosta ფოსტა'")
    demo.drain(); finger(f"down 1 {x + 200} {y + 150}", "up 1"); demo.wait("button 0 down .*at 200 150 touch")
    other.send("quit"); other.wait("^bye$")
    finish(demo); server.stop(); screen.stop(); s.end()


# ── Outputs and seats ───────────────────────────────────────────
def edges_exact(path, scale, rect, what):
    """The lines at the edges are one pixel wide and unblended. rect: in the picture's pixels."""
    x, y, w, h = rect
    px = read_png(path)[2]
    got = (px(x + w // 2, y), px(x + w // 2, y + 1), px(x, y + h // 2), px(x + 1, y + h // 2), px(x + w - 1, y + h // 2), px(x + w // 2, y + h - 1))
    want = ((255, 0, 0), GREY, (0, 0, 255), GREY, (255, 255, 255), (0, 255, 0))
    check(got == want, f"{what} at {scale}: {got}")
    stripes = {px(x + round(20 * scale) + i, y + round(35 * scale))[0] for i in range(40)}
    check(stripes == {255, 0x17}, f"{what} at {scale}: blended stripes {stripes}")


def outputs():
    s = Session("outputs", "output HEADLESS-2 mode 1200x900 position 1200 0 scale 2\noutput HEADLESS-3 mode 1200x900 position 1800 0 scale 1.5\n"
                           "workspace 1 output HEADLESS-1\nworkspace 2 output HEADLESS-2\nworkspace 3 output HEADLESS-3\nworkspace 1\n", outputs=3)
    demo = demo_in(s.env); demo.wait("0 focus 1"); time.sleep(0.5)
    demo.send("open"); demo.wait("1 focus 1"); time.sleep(0.4)
    s.msg('[title="Second"] floating enable'); s.msg('[title="Second"] resize set 400 300')
    s.msg('[title="Demo"] move container to workspace 2'); demo.wait(r"0 resize 600 450 2.0000")
    s.msg('[title="Second"] move container to workspace 3'); demo.wait(r"1 resize \d+ \d+ 1.5000"); time.sleep(0.6)
    edges_exact(s.shot("two", "-o", "HEADLESS-2"), 2, (0, 0, 1200, 900), "the first window")
    r = s.rect("Second window")
    edges_exact(s.shot("three", "-o", "HEADLESS-3"), 1.5, (round((r[0] - 1800) * 1.5), round(r[1] * 1.5), 600, 450), "the second window")
    for place, scale in ((1, 1), (3, 1.5), (2, 2), (1, 1)): # around, while it draws
        demo.send("use 0")
        if place == 1: demo.send("animate")
        s.msg(f'[title="Demo"] move container to workspace {place}'); time.sleep(0.8)
        size = (1200, 900) if place == 1 else (600, 450) if place == 2 else (800, 600)
        last = [l for l in demo.lines if l.startswith("0 resize")][-1]
        check(last == f"0 resize {size[0]} {size[1]} {scale:.4f}", f"on output {place}: {last}")
        s.msg(f"workspace {place}"); time.sleep(0.4)
        if place != 3: edges_exact(s.shot(f"at{place}", "-o", f"HEADLESS-{place}"), scale, (0, 0, 1200, 900), "the moved window")
    # Across the border between two outputs it follows the larger one, and the output that goes away
    s.msg("workspace 3"); demo.drain()
    s.msg("output HEADLESS-3 unplug"); time.sleep(0.8)
    demo.send("use 1"); demo.send("frames"); demo.wait("^frames")
    finish(demo); s.end()


def seats():
    s = Session("seats", "seat second fallback false\n")
    s.msg('seat second cursor set 10 10'); time.sleep(0.2)
    second = Hands(s.env, s.size, "second")
    demo = demo_in(s.env); time.sleep(0.6); demo.send("open"); demo.wait("1 resize"); time.sleep(0.6)
    a, b = s.rect("Demo"), s.rect("Second window")
    demo.drain()
    s.hands.at(a[0] + 100, a[1] + 200); demo.wait("0 motion 100.00 200.00")
    second.at(b[0] + 50, b[1] + 60); demo.wait("1 motion 50.00 60.00")
    s.hands.do("button 272 1"); demo.wait("0 button 0 down")
    second.do("button 272 1"); demo.wait("1 button 0 down")
    second.do("button 272 0"); demo.wait("1 button 0 up"); s.hands.do("button 272 0"); demo.wait("0 button 0 up")
    demo.drain(); s.hands.do("tap 30"); demo.wait(r"text \[a\]")
    second.do("tap 48"); demo.wait(r"text \[b\]")
    second.click(); demo.send("use 1"); demo.send("copy by the second"); time.sleep(0.4)
    got = subprocess.run(["wl-paste", "-n", "-s", "second"], env=s.env, capture_output=True, timeout=10).stdout
    check(got == b"by the second", f"the second seat's clipboard: {got}")
    second.stop(); time.sleep(0.5); demo.drain()
    s.hands.at(a[0] + 120, a[1] + 220); demo.wait("0 motion 120.00 220.00")
    finish(demo); s.end()


def shapes():
    """One picture of all the pointer shapes, for the eye: WORK/shapes-*.png (KEEP=1)."""
    for how in ("by name", "by theme"):
        s = Session("shapes-" + how[3:])
        env = dict(s.env)
        if how == "by theme":
            env = without(env, "wp_cursor_shape_manager_v1")
        demo = demo_in(env); demo.wait("0 focus 1"); time.sleep(0.4)
        seen = {}
        for scale in (1, 2):
            s.msg(f"output HEADLESS-1 scale {scale}"); time.sleep(0.5)
            for c in range(18):
                s.hands.at(400, 500); demo.send(f"cursor {c}"); time.sleep(0.15)
                p = s.shot(f"cursor-{how[3:]}-{scale}-{c}", "-c", "-g", f"{400 // scale - 32 // scale},{500 // scale - 32 // scale} {64 // scale}x{64 // scale}")
                seen[c, scale] = open(p, "rb").read()
        check(len(set(seen[c, 1] for c in range(18))) >= 15, f"{how}: only {len(set(seen[c, 1] for c in range(18)))} shapes differ")
        finish(demo); s.end()


run_all({"gtk": lambda: toolkit("gtk", "wl_gtk.py"), "qt": lambda: toolkit("qt", "wl_qt.py"), "app": app, "clipboard": clipboard, "labwc": labwc, "app_bar": app_bar, "weston": weston,
         "touch": touch, "touch_drag": touch_drag, "app_touch": app_touch, "beside_touch": beside_touch, "drag_back": drag_back, "drag_ctrl": drag_ctrl, "outputs": outputs, "seats": seats, "shapes": shapes})
