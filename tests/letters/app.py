#!/usr/bin/env python3
"""The letters in the whole program: each .eml is opened as a person would, looked at in several windows,
in both themes, in its own colours, smaller and larger, with pictures blocked, then with them there.
  app.py look [name…]        pictures in build/letters/app; says what failed or took long
  app.py answer [name…]      reply and forward: what the composer shows, and what goes out
  app.py copy [name…]        select all and copy in the program's own window, find, print
PROGRAM=path of the program (tests/tools/fresh.sh), JOBS=3"""
import concurrent.futures as cf, os, re, subprocess, sys, tempfile, time
sys.dont_write_bytecode = True
from letters import OUT, base, chosen
import letters

PROGRAM = os.environ.get("PROGRAM") or subprocess.run([letters.ROOT + "/tests/tools/fresh.sh"], capture_output=True, text=True).stdout.strip()
SHOTS = OUT + "/app"


def embedded(l):
    """The same letter with its web pictures inside: what one sees after allowing them."""
    if l.html is None or isinstance(l.html, bytes) or l.raw is not None:
        return None
    html = re.sub(r"https://[a-z.]+/m/([a-z0-9-]+\.(?:png|jpg|gif|webp))", r"cid:\1", l.html)
    if html == l.html:
        return None
    k = {a: getattr(l, a) for a in ("text", "subject", "frm", "charset", "cte", "attach", "headers")}
    n = len(base.LETTERS)
    m = base.Letter("x-" + l.name, "x", html, **k)
    del base.LETTERS[n:]
    return m


def run(script, eml, size="1440x1300", theme="dark", limit=120, env=None):
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(d + "/run", mode=0o700)
        with open(d + "/s.txt", "w") as f:
            f.write(script)
        e = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS")}
        e.update(XDG_RUNTIME_DIR=d + "/run", TMPDIR=d, HOME=d, TZ="Asia/Tbilisi", FOSTA_LOG="1", **(env or {}))
        t = time.time()
        try:
            r = subprocess.run([PROGRAM, "--demo", "--headless", d + "/s.txt", "--size", size, "--theme", theme, eml], cwd=d, env=e, capture_output=True, text=True, errors="replace", timeout=limit)
            code, out = r.returncode, r.stdout + r.stderr
        except subprocess.TimeoutExpired as x:
            code, out = "timeout", str(x.stdout)
        got = {f: open(os.path.join(p, f), "rb").read() for p, _, fs in os.walk(d) for f in fs if f.endswith((".pdf", ".eml", ".txt", ".html")) and f != "s.txt" and os.path.getsize(os.path.join(p, f)) < 60e6}
        m = re.findall(r"/tmp/fosta-headless-\w+", out)
        return code, out, round(time.time() - t, 1), got, m


LOOK = """wait 350
shot {o}-dark-1440.png
theme light
wait 200
shot {o}-light-1440.png
theme dark
size 420 1300 1
wait 300
shot {o}-dark-420.png
size 2000 1300 1
wait 300
shot {o}-dark-2000.png
size 1440 1300 1
wait 100
click "More"
wait 200
print menu
"""


def look(l):
    o = f"{SHOTS}/{l.name}"
    eml = f"{OUT}/eml/{l.name}.eml"
    res = []
    code, out, t, _, _ = run(LOOK.format(o=o) + "quit\n", eml)
    if code:
        res.append(f"blocked: {code} {out[-300:]}")
    if t > 12:
        res.append(f"slow {t} s")
    m = embedded(l)
    if m:
        eml = f"{OUT}/eml/x-{l.name}.eml"
        open(eml, "wb").write(base.eml(m, OUT + "/img"))
    if l.html is None:
        return l.name, res
    s = f"wait 600\nshot {o}-full-dark-1440.png\ncmd zoom-out\ncmd zoom-out\nwait 200\nshot {o}-full-z08.png\ncmd zoom-reset\n" + "cmd zoom-in\n" * 7 + f"wait 300\nshot {o}-full-z20.png\ncmd zoom-reset\nsize 420 1300 1\nwait 300\nshot {o}-full-dark-420.png\nsize 1440 1300 1\ntheme light\nwait 200\nshot {o}-full-light-1440.png\nquit\n"
    code, out, t, _, _ = run(s, eml)
    if code:
        res.append(f"pictures there: {code} {out[-300:]}")
    return l.name, res


if __name__ == "__main__":
    os.makedirs(SHOTS, exist_ok=True)
    what, names = sys.argv[1], sys.argv[2:]
    ls = [l for l in base.LETTERS if not names or l.name in names or l.family in names]
    print("program", PROGRAM)
    with cf.ThreadPoolExecutor(int(os.environ.get("JOBS", "3"))) as ex:
        for name, res in ex.map({"look": look}[what], ls):
            for r in res:
                print(name, r, flush=True)
    print("done", len(ls))
