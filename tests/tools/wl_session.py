"""Runs the Wayland back end against real compositors, without a screen.

nix shell nixpkgs#{sway,weston,cage,wtype,wlrctl,grim,wl-clipboard,python3} -c \
    python3 tests/tools/wl_session.py BUILD_DIR [sway|weston|cage ...]

BUILD_DIR holds wl_demo and wl_input (see wl_session.sh, which builds them).
"""
import os, re, subprocess, time
from wl_lab import *


def sway():
    env = base_env("sway")
    config = os.path.join(work, "sway.conf")
    open(config, "w").write("""
output HEADLESS-1 mode 1200x900 scale 1
default_border none
focus_on_window_activation focus
focus_follows_mouse no
seat * hide_cursor 0
workspace 1
for_window [title="Second"] floating enable
""")
    server = Program(["sway", "-c", config], env, "sway")
    if not wait_socket(env):
        return server.stop()
    time.sleep(0.5)
    for f in os.listdir(env["XDG_RUNTIME_DIR"]):
        if f.startswith("sway-ipc"):
            env["SWAYSOCK"] = os.path.join(env["XDG_RUNTIME_DIR"], f)
    msg = lambda *a: subprocess.run(["swaymsg", *a], env=env, capture_output=True, text=True, timeout=10).stdout
    run = lambda *a, **k: subprocess.run(a, env=env, capture_output=True, timeout=20, **k)

    hands = Program([os.path.join(build, "wl_input"), os.path.join(here, "../data/keymap/us_ge.xkb")], env, "input")
    hands.wait("^ready$")

    def do(*lines):
        for line in lines:
            hands.send(line)
            hands.wait("^ok$")

    demo = Program(wrap + [os.path.join(build, "wl_demo")], env, "demo")
    demo.wait(r"^ready$")
    demo.wait(r"0 focus 1")
    demo.wait(r"0 resize 1200 900")
    demo.send("state")
    demo.wait(r"decorated 1")

    print("sway: scales", flush=True)
    for scale in (1, 1.5, 2, 1.25):
        msg("output", "HEADLESS-1", "scale", str(scale))
        if scale != 1:
            demo.wait(rf"0 resize \d+ \d+ {scale:.4f}")
        time.sleep(0.6)
        shot = os.path.join(work, f"sway-{scale}.png")
        run("grim", shot)
        w, h, px = read_png(shot)
        check((w, h) == (1200, 900), f"picture is {w}x{h}")
        # The one-pixel edges and the one-pixel stripes are exact when nothing was resampled
        check(px(600, 0) == (255, 0, 0) and px(600, 1) == (0x17, 0x20, 0x2C), f"top edge at {scale}: {px(600, 0)} {px(600, 1)}")
        check(px(600, h - 1) == (0, 255, 0), f"bottom edge at {scale}: {px(600, h - 1)}")
        check(px(0, 400) == (0, 0, 255) and px(1, 400) == (0x17, 0x20, 0x2C), f"left edge at {scale}: {px(0, 400)}")
        check(px(w - 1, 400) == (255, 255, 255), f"right edge at {scale}: {px(w - 1, 400)}")
        x0, y0 = round(20 * scale), round(35 * scale)
        stripes = [px(x0 + i, y0)[0] for i in range(40)]
        check(set(stripes) == {255, 0x17}, f"stripes at {scale}: {stripes[:12]}")
    msg("output", "HEADLESS-1", "scale", "1")
    time.sleep(0.3)

    print("sway: keyboard", flush=True)
    demo.drain()
    do("tap 30")
    demo.wait(r"0 key 61 mods 0"); demo.wait(r"text \[a\]")
    do("mods 1 0 0 0", "tap 30", "mods 0 0 0 0")
    demo.wait(r"0 key 61 mods 1"); demo.wait(r"text \[A\]")
    do("mods 0 0 2 0", "tap 30", "mods 0 0 0 0")
    demo.wait(r"text \[A\]")
    do("mods 0 0 0 1", "tap 30")  # Georgian
    demo.wait(r"0 key 10d0 mods 0"); demo.wait(r"text \[ა\]")
    do("mods 1 0 0 1", "tap 20", "mods 0 0 0 1")
    demo.wait(r"text \[თ\]")
    do("mods 4 0 0 1", "tap 46", "mods 0 0 0 1")
    demo.wait(r"0 key 63 mods 2")
    demo.send("notyping")
    time.sleep(0.2)
    do("tap 30")
    demo.wait(r"0 key 61 mods 0"); demo.wait(r"text \[ა\]")
    do("mods 0 0 0 0", "tap 28", "tap 103", "tap 59", "tap 57")
    demo.wait(r"key d mods"); demo.wait(r"key 110002 mods"); demo.wait(r"key 11000a mods"); demo.wait(r"key 20 mods"); demo.wait(r"text \[ \]")
    demo.drain()
    do("key 48 1"); time.sleep(1.2); do("key 48 0"); time.sleep(0.2)
    lines = demo.drain()
    repeats = [l for l in lines if "key 62" in l and "repeat" in l]
    check(8 <= len(repeats) <= 25, f"{len(repeats)} repeats in 0.6 s")
    time.sleep(0.3)
    check(not demo.drain(), "still repeating")
    run("wtype", "გამარჯობა ž€😀")
    typed = ""
    end = time.time() + 5
    while time.time() < end and typed != "გამარჯობა ž€😀":
        typed += "".join(re.findall(r"text \[(.*?)\]", "\n".join(demo.drain())))
        time.sleep(0.05)
    check(typed == "გამარჯობა ž€😀", f"wtype gave {typed}")
    do("tap 30")
    demo.wait(r"text \[a\]")

    print("sway: pointer", flush=True)
    demo.drain()
    do("at 100 200 1200 900")
    demo.wait(r"0 motion 100.00 200.00")
    do("mods 4 0 0 0")  # the pointer rests: what is held over a mailbox would be copied from now on
    demo.wait(r"0 motion 100.00 200.00 ctrl")
    do("wheel 1")
    demo.wait(r"scroll 0.00 80.00 ctrl")
    do("mods 0 0 0 0")
    demo.wait(r"0 motion 100.00 200.00$")
    do("button 272 1", "button 272 0", "button 272 1", "button 272 0")
    demo.wait(r"button 0 down clicks 1"); demo.wait(r"button 0 up clicks 1"); demo.wait(r"button 0 down clicks 2")
    do("button 273 1", "button 273 0", "button 275 1", "button 275 0")
    demo.wait(r"button 1 down clicks 1"); demo.wait(r"button 3 down")
    do("wheel 1", "wheel -2")
    demo.wait(r"scroll 0.00 80.00$"); demo.wait(r"scroll 0.00 -160.00$")
    do("finger 0 3.5", "finger 2 0", "finger 0 0")
    demo.wait(r"scroll 0.00 3.50 smooth$"); demo.wait(r"scroll 2.00 0.00 smooth$"); demo.wait(r"scroll 0.00 0.00 smooth stop$")
    for c in range(18):
        demo.send(f"cursor {c}")
    run("wlrctl", "pointer", "move", "10", "10")
    demo.wait(r"0 motion 110.00 210.00")
    demo.send("cursor 0")

    print("sway: clipboard", flush=True)
    demo.send("copy hello ფოსტა")
    demo.send("select primary text")
    time.sleep(0.3)
    check(run("wl-paste", "-n").stdout.decode() == "hello ფოსტა", "wl-paste text")
    check(run("wl-paste", "-n", "-t", "text/html").stdout == b"<b>rich</b>", "wl-paste html")
    types = run("wl-paste", "-l").stdout.decode().split()
    check(types[:3] == ["text/html", "text/plain;charset=utf-8", "UTF8_STRING"], f"types {types}")
    check(run("wl-paste", "-p", "-n").stdout == b"primary text", "wl-paste primary")
    demo.send("paste"); demo.wait(r"pasted text/plain .*\[hello ფოსტა\]")
    demo.send("pastehtml"); demo.wait(r"pasted text/html 11 \[<b>rich</b>\]")
    demo.send("copybig 20000000")
    mine = demo.wait(r"copied hash").split()[-1]
    time.sleep(0.3)
    big = run("wl-paste", "-n").stdout
    check(len(big) == 20000000 and big[:3] == bytes([97, 97 + 7, 97 + 14]), f"big copy: {len(big)}")
    big = bytes((i * 31 + i // 7) & 127 or 1 for i in range(1000)) * 20000
    p = subprocess.Popen(["wl-copy", "-f", "-t", "text/plain"], env=env, stdin=subprocess.PIPE)
    p.stdin.write(big); p.stdin.close()
    end, got = time.time() + 20, ""
    while time.time() < end and (not got or mine in got):  # until it is no longer our own
        time.sleep(0.3); demo.send("paste"); got = demo.wait(r"pasted text/plain 20000000 bytes", 20)
    check(got and mine not in got, "a large paste from another program")
    p.terminate(); p.wait()
    time.sleep(0.3)
    demo.send("has"); demo.wait(r"has text 0 image 0")
    demo.send("paste"); demo.wait(r"pasted .*\(nothing\)")
    p = subprocess.Popen(["wl-copy", "-f", "-p", "from others"], env=env); time.sleep(0.4)
    demo.send("pasteprimary"); demo.wait(r"primary text/plain 11 \[from others\]")
    p.terminate(); p.wait()
    p = subprocess.Popen(["wl-copy", "-f", "-t", "image/png"], env=env, stdin=subprocess.PIPE); p.stdin.write(b"PNG"); p.stdin.close(); time.sleep(0.4)
    demo.send("has"); demo.wait(r"has text 0 image 1")
    p.terminate(); p.wait()

    print("sway: drag and drop, windows", flush=True)
    do("at 600 400 1200 900")
    demo.drain()
    do("button 272 1")
    demo.wait("button 0 down")
    demo.send("dragicon"); time.sleep(0.3)
    do("move 10 10", "move 10 10")
    demo.wait(r"button 0 up .* at -10000")
    demo.wait(r"over \d+ \d+: text/plain$")
    do("button 272 0")
    demo.wait(r"lazy text/plain"); demo.wait(r"0 drop text/plain 12 \[dragged text\]")
    do("move 1 1"); demo.wait(r"0 motion")
    demo.send("refuse")
    do("button 272 1"); demo.wait("button 0 down")
    demo.send("drag"); time.sleep(0.3)
    do("move 10 10", "move 1 1"); demo.wait(r"over"); do("button 272 0")
    demo.wait(r"drag leave")
    demo.send("accept")
    demo.send("open")
    demo.wait(r"1 focus 1")
    demo.send("title Second window, renamed")
    time.sleep(0.4)
    tree = msg("-t", "get_tree")
    check("Second window, renamed" in tree and '"ge.fosta.Mail"' in tree, "title and app id")
    msg("[title=Second]", "resize", "set", "500", "350")
    demo.wait(r"1 resize 500 350")
    where = lambda: [int(v) for v in re.search(r'"rect": \{\s*"x": (-?\d+),\s*"y": (-?\d+)', msg("-t", "get_tree").split('"Second window, renamed"')[0].rsplit('"type"', 1)[1]).groups()]
    msg("[title=Second]", "move", "position", "300", "200"); time.sleep(0.3)
    before = where()
    do("at 400 300 1200 900", "button 272 1"); demo.wait(r"1 button 0 down")
    demo.send("move"); time.sleep(0.3)
    do("move 30 20"); time.sleep(0.2); do("button 272 0"); demo.wait(r"1 button 0 up .* -10000")
    check([a - b for a, b in zip(where(), before)] == [30, 20], f"moved from {before} to {where()}")
    demo.send("fullscreen"); demo.wait(r"1 resize 1200 900")
    demo.send("fullscreen"); demo.wait(r"1 resize 500 350")
    demo.send("use 0"); demo.send("activate"); demo.wait(r"0 focus 1")
    demo.send("token"); demo.wait(r"token yes")
    msg("[title=Second]", "kill"); demo.wait(r"1 close")

    print("sway: rest and pace", flush=True)
    demo.send("frames"); a = int(demo.wait(r"^frames").split()[1])
    before = cpu(demo.p.pid); time.sleep(1.5)
    demo.send("frames"); b = int(demo.wait(r"^frames").split()[1])
    check(a == b and cpu(demo.p.pid) - before <= 1, f"at rest: {b - a} frames, {cpu(demo.p.pid) - before} ticks")
    demo.send("animate"); time.sleep(1.5); demo.send("frames")
    c = int(demo.wait(r"^frames").split()[1])
    check(40 <= c - b <= 110, f"animated: {c - b} frames in 1.5 s")
    msg("workspace", "2"); time.sleep(0.5); demo.send("frames")
    d = int(demo.wait(r"^frames").split()[1]); time.sleep(1); demo.send("frames")
    e = int(demo.wait(r"^frames").split()[1])
    check(e - d <= 1, f"hidden, but {e - d} frames")
    time.sleep(5.5)  # the pixman renderer may hold on to the one that it shows
    kept = open(f"/proc/{demo.p.pid}/maps").read().count("memfd:fosta")
    check(kept <= 1, f"{kept} buffers kept while hidden")
    msg("workspace", "1"); time.sleep(0.5); demo.send("frames")
    check(int(demo.wait(r"^frames").split()[1]) > e, "drawing again when shown")
    demo.send("animate")
    maps = lambda: open(f"/proc/{demo.p.pid}/maps").read().count("memfd:fosta")
    demo.send("redraw"); time.sleep(6)
    check(maps() == 2, f"{maps()} buffers while one reads, one of them for a quick next frame")
    demo.send("rest 8"); demo.send("redraw"); time.sleep(10)
    check(maps() == 1, f"{maps()} buffers after a long rest")
    demo.send("redraw"); time.sleep(6)
    check(maps() == 2, f"{maps()} buffers after the next frame")

    print("sway: resized while hidden", flush=True)
    def shown_right(what):
        """The window's own edges are where its container ends: no white, nothing stale."""
        x, y, w, h = [int(v) for v in re.search(r'"rect": \{\s*"x": (-?\d+),\s*"y": (-?\d+),\s*"width": (\d+),\s*"height": (\d+)', msg("-t", "get_tree").split('"name": "Demo"')[0].rsplit('"type"', 1)[1]).groups()]
        shot = os.path.join(work, "hidden.png")
        run("grim", shot)
        px = read_png(shot)[2]
        edges = (px(x + w // 2, y + h - 1), px(x + w - 1, y + h // 2), px(x + w - 2, y + h // 2))
        check(edges == ((0, 255, 0), (255, 255, 255), (0x17, 0x20, 0x2C)), f"{what}: edges {edges} of {w}x{h}")
    demo.drain()
    msg("workspace", "2"); time.sleep(0.3)
    msg("[title=Demo]", "floating", "enable"); msg("[title=Demo]", "resize", "set", "700", "500")
    demo.wait(r"0 resize 700 500")
    demo.send("frames"); drawn = int(demo.wait(r"^frames").split()[1])
    check(drawn > int(e), "drawn at the new size while on another workspace")
    msg("workspace", "1"); time.sleep(0.1); shown_right("back from another workspace")
    for i in range(25):  # as when dragging an edge
        msg("[title=Demo]", "resize", "set", str(700 + i * 12), str(500 + i * 5))
    time.sleep(0.3); shown_right("after many sizes")
    msg("[title=Demo]", "floating", "disable"); msg("layout", "tabbed")
    other = Program([os.path.join(build, "wl_demo")], env, "other")
    other.wait(r"^ready$"); time.sleep(0.3)
    msg("gaps", "outer", "current", "set", "40"); time.sleep(0.3)
    msg("[title=Demo]", "focus"); time.sleep(0.3)
    other.send("quit"); other.wait("^bye$"); time.sleep(0.3); shown_right("behind another tab")
    msg("gaps", "outer", "current", "set", "0"); msg("layout", "splith"); time.sleep(0.3)
    demo.drain()

    print("sway: input method", flush=True)
    demo.send("open"); demo.wait(r"1 focus 1")
    do("method")
    hands.ever(r"method activate"); hands.ever(r"method around \[some text\] 9")
    do("preedit かん"); demo.wait(r"1 preedit \[かん\] 6")
    do("commit 漢"); demo.wait(r"1 preedit \[\] 0"); demo.wait(r"1 text \[漢\]")
    do("erase 3 1"); demo.wait(r"1 delete 3 1")
    demo.send("notyping"); hands.ever(r"method deactivate")
    demo.send("close"); demo.wait(r"0 focus 1")

    finish(demo)

    print("sway: the compositor ends", flush=True)
    demo = Program(wrap + [os.path.join(build, "wl_demo")], env, "demo")
    demo.wait(r"0 resize")
    msg("exit")
    demo.wait(r"fosta: The compositor is gone|fosta: The compositor closed")
    demo.wait(r"^lost$")
    check(demo.p.wait(5) == 1, "exit code after losing the compositor")
    hands.stop()
    server.stop()


def simple(name, args):
    """Another compositor: opens, draws, ends."""
    env = base_env(name)
    env["LOG"] = "1"
    server = Program(args, env, name)
    if not wait_socket(env):
        print("\n".join(server.lines[-20:]))
        return server.stop()
    time.sleep(1)
    demo = Program(wrap + [os.path.join(build, "wl_demo")], env, name + " demo")
    demo.wait(r"^ready$")
    time.sleep(1)
    demo.send("frames")
    check(int((demo.wait(r"^frames") or "frames 0").split()[1]) >= 1, "nothing drawn")
    demo.send("animate"); time.sleep(1); demo.send("frames")
    check(int((demo.wait(r"^frames") or "frames 0").split()[1]) >= (2 if wrap else 20), "slow animation")
    demo.send("animate")
    for c in ("state", "maximize", "maximize", "fullscreen", "fullscreen", "open", "close", "use 0", "minimize", "copy x", "paste"):
        demo.send(c)
        time.sleep(0.15)
    demo.wait(r"pasted text/plain 1 \[x\]")
    print("  ", [l for l in demo.lines if "state" in l or "resize" in l])
    finish(demo)
    server.stop()


run_all({
    "sway": sway,
    "weston": lambda: simple("weston", ["weston", "--backend=headless", "--renderer=pixman", "--width=1000", "--height=700", "--no-config"]),
    "cage": lambda: simple("cage", ["cage", "--", "sleep", "60"]),
})
