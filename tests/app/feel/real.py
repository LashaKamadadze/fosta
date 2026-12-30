"""What a script inside of the program cannot show: real input through a real compositor, and how long the
answer takes. Started by real.sh. Latency is read from the protocol log of sway: from the event it sends to
the next frame that the window commits."""
import os, re, subprocess, sys, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools"))
from wl_lab import *

KEY = dict(esc=1, tab=15, e=18, r=19, enter=28, a=30, d=32, j=36, k=37, z=44, x=45, c=46, down=108, delete=111, up=103)
LEFT, RIGHT = 272, 273
W, H = 1280, 800


def real():
    env = base_env("sway")
    config = os.path.join(work, "sway.conf")
    open(config, "w").write(f"output HEADLESS-1 mode {W}x{H} scale 1\ndefault_border none\nfocus_follows_mouse no\nseat * hide_cursor 0\n")
    server = Program(["sway", "-c", config], {**env, "WAYLAND_DEBUG": "server"}, "sway")
    if not wait_socket(env):
        return server.stop()
    time.sleep(0.5)
    hands = Program([os.path.join(build, "wl_input"), os.path.join(here, "../data/keymap/us_ge.xkb")], env, "input")
    hands.wait("^ready$")
    app = Program(["dbus-run-session", "--", os.environ["FOSTA"], "--demo"], {**env, "FOSTA_LOG": "1"}, "fosta")
    time.sleep(3)

    def do(*lines):
        for line in lines:
            hands.send(line)
            hands.wait("^ok$")

    def at(x, y): do(f"at {int(x)} {int(y)} {W} {H}")
    def tap(name, mods=0):
        if mods: do(f"mods {mods} 0 0 0")
        do(f"key {KEY[name]} 1"); time.sleep(.02); do(f"key {KEY[name]} 0")
        if mods: do("mods 0 0 0 0")
    def click(x, y, b=LEFT): at(x, y); time.sleep(.03); do(f"button {b} 1"); time.sleep(.04); do(f"button {b} 0")
    n = [0]
    def shot(name):
        n[0] += 1
        path = os.path.join(work, f"real-{n[0]:02d}-{name}.png")
        subprocess.run(["grim", path], env=env, timeout=20)
        return path
    def pixels(name):
        w, h, px = read_png(shot(name))
        return [px(x, y) for y in range(0, h, 4) for x in range(0, w, 4)]
    def differ(a, b): return sum(p != q for p, q in zip(a, b))

    def latency(what, pattern, action, times=12, gap=.45):
        got = []
        for _ in range(times):
            mark = len(server.lines)
            action()
            time.sleep(gap)
            sent = None
            for line in server.lines[mark:]:
                m = re.match(r"\[(\d+):(\d+):([\d.]+)\]", line)
                if not m: continue
                ms = (int(m[1]) * 3600 + int(m[2]) * 60 + float(m[3])) * 1000
                if sent is None and "->" in line and re.search(pattern, line): sent = ms
                elif sent is not None and "->" not in line and re.search(r"wl_surface[#@]\d+\.commit", line):
                    got.append(ms - sent)
                    break
        got.sort()
        if got: print(f"  {what}: median {got[len(got) // 2]:.1f} ms, worst {got[-1]:.1f} ms, {len(got)} of {times}", flush=True)
        else: fail(f"{what}: no frame seen; {[l for l in server.lines[-6:]]}")
        return got

    shot("start")
    print("real: latency", flush=True)
    at(440, 210); time.sleep(.5)
    y = [150]
    def hover(): y[0] = 150 if y[0] > 600 else y[0] + 77; at(440, y[0])
    latency("hover to frame", r"wl_pointer[#@]\d+\.motion", hover)
    latency("j to frame", r"wl_keyboard[#@]\d+\.key\(", lambda: tap("j"))
    latency("e (archive) to frame", r"wl_keyboard[#@]\d+\.key\(", lambda: tap("e"), 8, .6)
    shot("archived-eight")
    print("real: undo of all eight with ctrl+z", flush=True)
    for _ in range(8): tap("z", 4); time.sleep(.25)
    time.sleep(.5)
    shot("undone-eight")

    print("real: a drag cancelled with Escape, and one whose button is let go outside", flush=True)
    time.sleep(6)
    tap("esc"); time.sleep(.3); at(1000, 700); time.sleep(.4)
    before = pixels("before-drag")
    for how in ("esc", "outside"):
        at(440, 290); time.sleep(.1); do(f"button {LEFT} 1")
        for i in range(12): at(440 - 27 * i, 290 + 14 * i); time.sleep(.012)
        time.sleep(.2); shot("drag-" + how)
        if how == "esc": tap("esc"); time.sleep(.3); shot("drag-after-esc")
        else: at(1000, 760); time.sleep(.1)
        do(f"button {LEFT} 0"); time.sleep(.4); at(1000, 700); time.sleep(.5)
        d = differ(before, pixels("drag-over-" + how))
        print(f"  {how}: {d} of {W * H // 16} points differ from before", flush=True)
        check(d < 300, f"drag cancelled by {how}: the window is not as it was")

    print("real: fingers on the touchpad", flush=True)
    at(440, 290); time.sleep(.2)
    for i in range(15): do("finger 4 0"); time.sleep(.008)
    shot("fingers-short"); do("finger 0 0"); time.sleep(.5); at(1000, 700); time.sleep(.5)
    d = differ(before, pixels("fingers-short-over"))
    print(f"  60 px and lifted: {d} points differ", flush=True)
    check(d < 300, "a short swipe did not spring back")
    at(440, 290); time.sleep(.2)
    for i in range(20): do("finger 8 0"); time.sleep(.008)
    time.sleep(1.2); shot("fingers-rest")
    do("finger 0 0"); time.sleep(.5); shot("fingers-archived")
    latency("fingers to frame", r"wl_pointer[#@]\d+\.axis", lambda: do("finger 0 6"), 12, .1)
    do("finger 0 0"); time.sleep(.5)

    print("real: menu, right button held and let go on an item", flush=True)
    at(440, 290); time.sleep(.2)
    do(f"button {RIGHT} 1"); time.sleep(.25); shot("menu-pressed")
    do(f"button {RIGHT} 0"); time.sleep(.3); shot("menu-released")
    tap("esc"); time.sleep(.3); shot("menu-esc")

    print("real: send and take back", flush=True)
    click(440, 290); time.sleep(.8)
    tap("r"); time.sleep(.6)
    for k in ("a", "d", "d"): tap(k)
    time.sleep(.2); do("mods 4 0 0 0"); do(f"tap {KEY['enter']}"); do("mods 0 0 0 0"); time.sleep(1); shot("sent")
    tap("z", 4); time.sleep(.6); shot("sent-ctrl-z")
    check(app.p.poll() is None, "the program ended")
    server.stop()


run_all({"real": real})
