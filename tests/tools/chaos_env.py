#!/usr/bin/env python3
"""The program in places where it is not at home: full, read-only and vanishing
directories, damaged files, no fonts, no HOME, odd locales and time zones, several
copies, stopped and continued, asked to end at any moment. Shut in like monkey.py.

  chaos_env.py [--san] [--rounds N] [--seed N] [part of a name ...]
"""
import argparse, os, pathlib, random, re, shutil, signal, subprocess, sys, tempfile, time
sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import monkey

USE = """wait 400
cmd compose
wait 200
type ana@example.org
key tab
type A subject
key tab
type Some words, ქართულად too
wait 3000
cmd go-calendar
wait 300
cmd go-contacts
wait 300
cmd go-inbox
cmd settings
wait 300
key esc
theme light
wait 2500
theme dark
cmd search
type lisbon
key enter
wait 500
key esc
click 500 300
wait 1200
key e
wait 2500
"""
SETUP = "wait 500\ncmd compose\ntype ana@example.org\nkey tab\ntype x\nkey tab\ntype y\nwait 4000\nkey esc\ncmd settings\nwait 2000\nkey esc\nwait 3000\n"


class Place:
    def __init__(self, binary, plain):
        self.binary, self.plain = binary, plain
        self.bad, self.done = [], 0

    def work(self):
        return pathlib.Path(tempfile.mkdtemp(prefix="env-", dir=monkey.OUT / "tmp"))

    def go(self, name, script=USE, env=None, home=None, demo=True, extra=(), okay=(0,), drop=(), binary=None, seconds=300, before=None):
        """Runs the script; notes a failure unless the exit code is one of okay and nothing complained"""
        work = home or self.work()
        try:
            (work / "script.txt").write_text(script)
            c = monkey.command(binary or self.binary, "/work/script.txt", work, env=env)
            for v in drop:
                while v in c:
                    i = c.index(v)
                    del c[i - 1:i + 2]
            if not demo:
                c.remove("--demo")
            at = c.index("--chdir")
            c[at:at] = list(extra)
            if before:
                before(work)
            try:
                p = subprocess.run(c, capture_output=True, timeout=seconds)
                code, text = p.returncode, (p.stdout + p.stderr).decode(errors="replace")
            except subprocess.TimeoutExpired as e:
                code, text = 124, (e.stderr or b"").decode(errors="replace") + "\nMONKEY timeout: did not end\n"
            text = monkey.symbols(binary or self.binary, text)
            self.done += 1
            wrong = code not in okay or "Sanitizer" in text or "runtime error" in text or re.search(r"^MONKEY (?!good)(?!script)", text, re.M)
            if wrong:
                self.note(name, code, text)
            return code, text
        finally:
            if not home:
                self.clear(work)

    def note(self, name, code, text):
        sig = monkey.signature(monkey.Result(code or 1, text, "", 0, []))
        self.bad.append((name, code, sig, text))
        print(f"FAILED  {name}: exit {code}, {sig}", flush=True)
        d = monkey.OUT / "env"
        d.mkdir(exist_ok=True)
        (d / (re.sub(r"[^\w-]+", "_", name)[:100] + ".txt")).write_text(text)

    @staticmethod
    def clear(work):
        subprocess.run(["chmod", "-R", "u+rwX", str(work)], stderr=subprocess.DEVNULL)
        shutil.rmtree(work, ignore_errors=True)

    def filled(self, demo=True):
        """A home that has been lived in"""
        w = self.work()
        self.go("filling a home", SETUP, home=w, demo=demo)
        (w / "home/config/fosta").mkdir(parents=True, exist_ok=True)
        (w / "home/data/fosta/letters").mkdir(parents=True, exist_ok=True)
        (w / "home/data/fosta/keys/peers").mkdir(parents=True, exist_ok=True)
        (w / "home/cache/fosta").mkdir(parents=True, exist_ok=True)
        put = lambda p, t: (w / "home" / p).exists() or (w / "home" / p).write_text(t)
        put("config/fosta/allowed-senders", "a@example.org\n@example.com\n")
        put("config/fosta/words.txt", "fosta\nწერილი\n")
        put("data/fosta/emoji", "👍 12\n😀 3\n")
        put("data/fosta/accounts.json", '{"accounts":[{"id":1,"email":"a@localhost","name":"A","url":"https://127.0.0.1:9/jmap","user":"a","color":4281098131}]}')
        put("data/fosta/lock", "x")
        put("data/fosta/letters/1", "{}")
        put("data/fosta/1.log", "FOSTA\0\1\2\3")
        put("data/fosta/key.check", "0123456789")
        put("data/fosta/keys/autocrypt", '{"on":true}')
        put("data/fosta/keys/0011223344556677.pgp", "not a key")
        put("data/fosta/keys/peers/00", "{}")
        return w


def damage(rng, path):
    """One file, spoiled in one of many ways; says how"""
    data = path.read_bytes() if path.is_file() else b""
    how = rng.choice(["empty", "cut", "flip", "flip", "flip", "noise", "huge number", "long line", "nul", "directory", "loop", "unreadable", "twice", "crlf", "deep json", "swap"])
    if how in ("directory", "loop"):
        path.unlink()
        path.mkdir() if how == "directory" else path.symlink_to(path.name)
        return how
    if how == "unreadable":
        path.chmod(0)
        return how
    b = bytearray(data)
    if how == "empty":
        b = bytearray()
    elif how == "cut":
        b = b[:rng.randrange(len(b) + 1)]
    elif how == "flip":
        for _ in range(rng.choice([1, 3, 30, 300])):
            if b:
                b[rng.randrange(len(b))] = rng.choice([0, 255, 128, 127, rng.randrange(256)])
    elif how == "noise":
        b = bytearray(rng.randbytes(rng.choice([1, 100, 100000])))
    elif how == "huge number":
        b = bytearray(re.sub(rb"\d+", lambda m: rng.choice([b"99999999999999999999", b"-1", b"-2147483649", b"1e999", b"nan", b"0", m[0]]), bytes(b)))
    elif how == "long line":
        b += b"key = " + b"x" * 2_000_000
    elif how == "nul":
        b[len(b) // 2:len(b) // 2] = b"\0" * 5000
    elif how == "twice":
        b = b * 3
    elif how == "crlf":
        b = bytearray(b"\xef\xbb\xbf" + bytes(b).replace(b"\n", b"\r\n"))
    elif how == "deep json":
        b = bytearray(b"[" * 200000)
    elif how == "swap":
        b = b[len(b) // 2:] + b[:len(b) // 2]
    path.write_bytes(bytes(b))
    return how


# ── The places ──────────────────────────────────────────────────
def t_readonly(p, rng):
    for name in ("home", "home/config", "home/data", "home/cache"):
        w = p.filled()
        for d, _, fs in os.walk(w / name):
            for f in fs:
                os.chmod(os.path.join(d, f), 0o400)
        for d, _, _ in sorted(os.walk(w / name), reverse=True):
            os.chmod(d, 0o500)
        p.go(f"read-only {name}", home=w)
        p.go(f"read-only {name}, no demo", home=w, demo=False)
        p.clear(w)
    p.go("read-only mount", extra=["--ro-bind", str(monkey.FILES), "/work/home"])


def t_full(p, rng):
    for size in (4096, 16384, 65536, 262144):
        for demo in (True, False):
            p.go(f"a disk of {size} bytes, demo {demo}", extra=["--size", str(size), "--tmpfs", "/work/home"], demo=demo)


def t_vanishing(p, rng):
    for how in ("gone", "closed", "full"):
        for at in (1, 6, 14, 24):
            lines = USE.splitlines()
            lines.insert(at, "wreck " + how)
            p.go(f"home {how} after line {at}", "\n".join(lines) + "\n", extra=["--size", "3000000", "--tmpfs", "/work/home"], demo=at % 4 != 0)


def t_no_home(p, rng):
    xdg = ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR")
    p.go("HOME unset, XDG set", drop=("HOME",))
    p.go("HOME and XDG unset", drop=("HOME",) + xdg)  # a headless run then makes its own in /tmp
    for v in ("", "/", "relative/path", "/work/script.txt", "/nowhere/at/all", "/work/" + "x" * 3000, "/proc/self/fd", "/dev/null"):
        p.go(f"directories in {v[:30]!r}", env={"HOME": v, **{x: v for x in xdg}})
        p.go(f"directories in {v[:30]!r}, no demo", env={"HOME": v, **{x: v for x in xdg}}, demo=False)


def t_damaged(p, rng):
    base = {True: p.filled(True), False: p.filled(False)}
    names = sorted({str(f.relative_to(b / "home")) for b in base.values() for f in (b / "home").rglob("*") if f.is_file()})
    for i in range(p.rounds):
        demo = rng.random() < .5
        w = p.work()
        shutil.rmtree(w)
        shutil.copytree(base[demo], w)
        done = []
        for name in rng.sample(names, rng.choice([1, 1, 2, len(names)])):
            f = w / "home" / name
            if f.exists():
                done.append(f"{name} {damage(rng, f)}")
        n = len(p.bad)
        p.go(f"damaged {i}: " + ", ".join(done)[:150], home=w, demo=demo)
        if len(p.bad) > n:
            keep = monkey.OUT / "env" / f"home-{i}"
            if not keep.exists():
                subprocess.run(["cp", "-a", str(w), str(keep)], stderr=subprocess.DEVNULL)
        p.clear(w)
    for b in base.values():
        p.clear(b)


def t_fonts(p, rng):
    e = p.work()
    (e / "conf").mkdir()
    (e / "broken").mkdir()
    (e / "broken/fonts.conf").write_text("<fontconfig><dir>/work/ttf</dir><include>/work/broken/fonts.conf</include>" + "<match>" * 5000)
    empty = ["--ro-bind", str(e / "conf"), "/etc/fonts", "--tmpfs", "/run/current-system"]
    code, text = p.go("no fonts at all", extra=empty, okay=(0, 1))
    if code == 1 and "font" not in text:
        p.note("no fonts at all: says nothing about fonts", code, text)
    p.go("a broken fonts.conf", extra=["--ro-bind", str(e / "broken"), "/etc/fonts", "--ro-bind", str(e / "broken"), "/work/broken", "--tmpfs", "/run/current-system"], okay=(0, 1))
    # One font only, then spoiled copies of it
    found = [f for f in subprocess.run(["fc-list", ":", "file"], capture_output=True, text=True).stdout.replace(":", "").split("\n") if f.strip().endswith((".ttf", ".otf", ".ttc"))][:400]
    ttf = e / "ttf"
    ttf.mkdir()
    (e / "one").mkdir()
    (e / "one/fonts.conf").write_text("<fontconfig><dir>/fonts</dir></fontconfig>")
    for i in range(max(6, p.rounds // 3)):
        for f in ttf.iterdir():
            f.unlink()
        src = pathlib.Path(rng.choice(found).strip())
        if src.stat().st_size > 5_000_000:
            continue
        shutil.copy(src, ttf / src.name)
        (ttf / src.name).chmod(0o600)
        how = damage(rng, ttf / src.name) if i else "whole"
        if how == "loop" or how == "unreadable" or how == "directory":
            how += ""
        p.go(f"only {src.name}, {how}", extra=["--ro-bind", str(e / "one"), "/etc/fonts", "--tmpfs", "/run/current-system", "--ro-bind", str(ttf), "/fonts"], okay=(0, 1))
        if len(p.bad) and p.bad[-1][0].startswith(f"only {src.name}") and (ttf / src.name).is_file():
            shutil.copy(ttf / src.name, monkey.OUT / "env" / f"font-{i}-{src.name}")
        if not (ttf / src.name).is_file() and (ttf / src.name).is_dir() and not (ttf / src.name).is_symlink():
            (ttf / src.name).rmdir()
    p.clear(e)


def t_locales(p, rng):
    for l in ("C", "POSIX", "", "ka_GE.UTF-8", "tr_TR.UTF-8", "ar_EG.UTF-8", "de_DE", "xx_XX.nothing", "ka", "-", "../../x", "x" * 5000, "\xff\xfe", "en_US.UTF-8@euro"):
        p.go(f"locale {l[:20]!r}", env={"LANG": l, "LC_ALL": l, "LANGUAGE": l, "LC_PAPER": l, "LC_TIME": l})


def t_zones(p, rng):
    for z in ("", ":", "UTC", "Asia/Tbilisi", "Pacific/Apia", "Australia/Lord_Howe", "America/St_Johns", "Africa/Casablanca", "Asia/Kathmandu", "Etc/GMT+12", "Pacific/Kiritimati", "nowhere", "../../../etc/passwd",
              "/etc/passwd", "/work", "/dev/zero", "<+99>99", "EST5EDT,M3.2.0,M11.1.0", "XXX-24:59:59YYY,J1/0,J365/167", "A" * 4000, "\xff", "x,y,z", "Europe"):
        s = USE + "cmd go-calendar\njump 8640000\nwait 300\njump 15552000\nwait 300\njump -60000000\nwait 300\njump 3000000000\nwait 300\njump -5000000000\nwait 500\n"
        p.go(f"zone {z[:24]!r}", s, env={"TZ": z})
    p.go("no zone files", env={"TZ": "Asia/Tbilisi", "TZDIR": "/nowhere"}, extra=["--tmpfs", "/etc/zoneinfo", "--ro-bind", "/dev/null", "/etc/localtime"])


def start(p, work, script, demo=True, env=None):
    """The plain program, in real time"""
    (work / "script.txt").write_text(script)
    c = monkey.command(p.plain, "/work/script.txt", work, env=env)
    if not demo:
        c.remove("--demo")
    return subprocess.Popen(c, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def inner(proc):
    """The process inside bwrap"""
    for _ in range(200):
        todo, seen = [proc.pid], []
        while todo:
            x = todo.pop()
            try:
                kids = open(f"/proc/{x}/task/{x}/children").read().split()
            except OSError:
                continue
            for k in kids:
                todo.append(int(k))
                seen.append(int(k))
        for s in seen:
            try:
                if os.readlink(f"/proc/{s}/exe").endswith("fosta") or b"--headless" in open(f"/proc/{s}/cmdline", "rb").read().split(b"\0") and open(f"/proc/{s}/comm").read().strip() == "fosta":
                    return s
            except OSError:
                pass
        time.sleep(.01)
    return None


def judge(p, name, proc, okay=(0,), seconds=60):
    try:
        out, err = proc.communicate(timeout=seconds)
        code = proc.returncode
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()
        code, err = 124, err + b"\ndid not end\n"
    text = (out + err).decode(errors="replace")
    p.done += 1
    if code not in okay or "Sanitizer" in text or "runtime error" in text:
        p.note(name, code, text)
    return code, text


def t_copies(p, rng):
    for n in (2, 3):
        for demo in (True, False):
            w = p.work()
            procs = [start(p, w, USE, demo) for _ in range(n)]
            for i, q in enumerate(procs):
                judge(p, f"copy {i + 1} of {n} at once, demo {demo}", q, seconds=180)
            f = w / "home/config/fosta/settings"
            if f.exists() and b"\0" in f.read_bytes():
                p.note(f"{n} copies: the settings are spoiled", 1, f.read_text(errors="replace"))
            p.clear(w)


def t_signals(p, rng):
    for i in range(max(6, p.rounds // 4)):
        w = p.work()
        q = start(p, w, USE, i % 2 == 0)
        at = inner(q)
        time.sleep(rng.random() * 2.5)
        what = rng.choice(["stop", "stop often", "term", "int", "hup"])
        try:
            if what == "stop":
                os.kill(at, signal.SIGSTOP); time.sleep(1.5); os.kill(at, signal.SIGCONT)
            elif what == "stop often":
                for _ in range(40):
                    os.kill(at, signal.SIGSTOP); time.sleep(.02); os.kill(at, signal.SIGCONT); time.sleep(.01)
            else:
                os.kill(at, {"term": signal.SIGTERM, "int": signal.SIGINT, "hup": signal.SIGHUP}[what])
        except (ProcessLookupError, TypeError):
            pass
        judge(p, f"signal {i}: {what}", q, okay=(0,) if what != "hup" else (0, 129, -1))
        p.clear(w)


def t_descriptors(p, rng):
    """Few files may be open, little memory, no threads"""
    import resource
    for name, what, value in (("16 files", resource.RLIMIT_NOFILE, 16), ("10 files", resource.RLIMIT_NOFILE, 10), ("no files written", resource.RLIMIT_FSIZE, 0)):
        w = p.work()
        (w / "script.txt").write_text(USE)
        c = monkey.command(p.binary, "/work/script.txt", w)
        r = subprocess.run(c[:c.index("/src/fosta")] + c[c.index("/src/fosta"):], capture_output=True, timeout=300, restore_signals=False, preexec_fn=lambda: (signal.signal(signal.SIGXFSZ, signal.SIG_IGN), resource.setrlimit(what, (value, value))))
        text = monkey.symbols(p.binary, (r.stdout + r.stderr).decode(errors="replace"))
        p.done += 1
        if r.returncode not in (0, 1) or "Sanitizer" in text:
            p.note(f"limit: {name}", r.returncode, text)
        p.clear(w)


TESTS = {n[2:]: f for n, f in list(globals().items()) if n.startswith("t_")}


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("names", nargs="*")
    a.add_argument("--san", action="store_true")
    a.add_argument("--rounds", type=int, default=24)
    a.add_argument("--seed", type=int, default=1)
    o = a.parse_args()
    for d in ("bin", "tmp", "found", "env"):
        (monkey.OUT / d).mkdir(parents=True, exist_ok=True)
    monkey.make_files()
    binary = monkey.build("san" if o.san else "qa")
    plain = subprocess.run([monkey.ROOT / "tests/tools/fresh.sh"] + (["san"] if o.san else []), capture_output=True, text=True).stdout.strip()
    keep = [monkey.OUT / "bin" / f"held-{os.getpid()}-{x.name}" for x in (binary, pathlib.Path(plain))]
    shutil.copy2(binary, keep[0])
    shutil.copy2(plain, keep[1])
    p = Place(*keep)
    p.rounds = o.rounds
    try:
        for name, fn in TESTS.items():
            if o.names and not any(n in name for n in o.names):
                continue
            n, b = p.done, len(p.bad)
            fn(p, random.Random(f"{o.seed} {name}"))
            print(f"{name}: {p.done - n} runs, {len(p.bad) - b} failed", flush=True)
    finally:
        for k in keep:
            k.unlink(missing_ok=True)
    with open(monkey.OUT / "env.tsv", "a") as f:
        f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')}\t{binary.name}\t{p.done}\t{len(p.bad)}\n")
    return 1 if p.bad else 0


if __name__ == "__main__":
    sys.exit(main())
