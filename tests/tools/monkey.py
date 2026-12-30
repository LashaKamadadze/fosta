#!/usr/bin/env python3
"""Random but reproducible sessions with the whole program (monkey.c, monkey.sh).

  monkey.py run [--san|--valgrind] [--jobs N] [--steps N] [--seed N] [--events N] [--sessions N] [--minutes N]
                            sessions until so many events, minutes or new failures; a failure is
                            shrunk and put into build/chaos/found/SIGNATURE/
  monkey.py one SEED STEPS [--san]        one session, what it says
  monkey.py play FILE [--san] [--loud]    plays a script back
  monkey.py shrink FILE [--san] [-o OUT]  the shortest script that fails in the same way
  monkey.py found [PART ...]              shrinks the found ones that have not been
  monkey.py crash [--san] [N ...]         the regression tests, tests/app/crash/N.txt
  monkey.py soak HOURS SEED TABLE [--san] a long run in made time, sampled into a table
  monkey.py stats                         the totals of build/chaos/runs.tsv

Every run is shut in: no network, no session bus, no home, nothing of the machine but the
system, the build and tests/ to read; so nothing it clicks, types or runs can do harm.
"""
import argparse, collections, concurrent.futures as cf, fcntl, os, pathlib, re, resource, shutil, struct, subprocess, sys, tempfile, threading, time, zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "build/chaos"
FILES = OUT / "files"
VALGRIND = shutil.which("valgrind")


def build(kind):
    p = subprocess.run([ROOT / "tests/tools/monkey.sh"] + (["san"] if kind == "san" else []), capture_output=True, text=True)
    if p.stderr.strip():
        print(p.stderr.strip(), file=sys.stderr)
    return pathlib.Path(p.stdout.strip().splitlines()[-1])


# ── Files to drop, paste and receive: good, broken, huge, with odd names ─
def png(w, h, body=None):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    rows = body if body is not None else zlib.compress((b"\0" + b"\x40\x80\xc0" * w) * h)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", rows) + chunk(b"IEND", b"")


def letter(subject, body, extra="", sender="Ana Example <ana@example.org>", kind="text/plain"):
    return (f"From: {sender}\r\nTo: mariam@kobalia.example\r\nSubject: {subject}\r\nDate: Thu, 24 Dec 2026 09:00:00 +0400\r\n"
            f"Message-ID: <{zlib.crc32((subject + body).encode())}@example.org>\r\nMIME-Version: 1.0\r\n{extra}Content-Type: {kind}; charset=utf-8\r\n\r\n{body}").encode()


def make_files():
    mark = FILES / "made-3"
    if mark.exists():
        return
    shutil.rmtree(FILES, ignore_errors=True)
    FILES.mkdir(parents=True)
    w = lambda name, data: (FILES / name).write_bytes(data)
    w("empty.txt", b"")
    w("empty.png", b"")
    w("small.png", png(8, 8))
    w("wide.png", png(6000, 2))
    w("tall.png", png(1, 9000))
    w("liar.png", png(60000, 60000, zlib.compress(b"\0")))
    w("short.png", png(400, 300)[:-60])
    w("random.bin", bytes((i * 7919 >> 3) & 255 for i in range(70000)))
    w("random.jpg", b"\xff\xd8\xff\xe0" + bytes((i * 104729 >> 5) & 255 for i in range(20000)))
    with open(FILES / "huge.bin", "wb") as f:
        f.truncate(60_000_000)
    w("huge.txt", ("A long text that goes on. გრძელი ტექსტი. " * 60 + "\n").encode() * 700)
    w("oneline.txt", b"x" * 1_500_000)
    w("broken-utf8.txt", b"\xff\xfe\xc3(\xe2\x82 abc \xf0\x9f\x98 \0 after a NUL \xed\xa0\x80")
    w("no name ending in dot.", b"text")
    w("ქართული სახელი.txt", "ტექსტი".encode())
    w("-rf --help.txt", b"text")
    w("a'b\"c`d$(e);f&g|h.txt", b"text")
    w("x" * 240 + ".txt", b"text")
    w("\u202egnp.exe", b"MZ")
    w("bad\xff name.txt".encode("latin1").decode("latin1"), b"text")
    w("event.ics", b"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//y//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:monkey-1\r\nDTSTAMP:20261224T080000Z\r\nDTSTART:20261225T100000Z\r\nDTEND:20261225T110000Z\r\nSUMMARY:Party\r\nRRULE:FREQ=DAILY;COUNT=400\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
    w("bad.ics", b"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nDTSTART:99999999T999999\r\nDTEND:00000000\r\nRRULE:FREQ=SECONDLY;INTERVAL=0;COUNT=-1\r\nSUMMARY:\r\nEND:VEVENT\r\n")
    w("people.vcf", "".join(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Person {i}\r\nEMAIL:p{i}@example.org\r\nEND:VCARD\r\n" for i in range(60)).encode())
    w("bad.vcf", b"BEGIN:VCARD\r\nVERSION:9\r\nFN;CHARSET=x:\r\nPHOTO;ENCODING=b:%%%%\r\nBDAY:0000-99-99\r\n")
    w("plain.eml", letter("A plain letter", "Hello,\r\n\r\nthis is all.\r\n"))
    w("nothing.eml", b"\r\n\r\n")
    w("headers.eml", b"Subject: only a head\r\nFrom: x\r\n")
    w("strange.eml", letter("=?utf-8?b?4oCuZ25w?= =?x-none?q?=FF=FE?= " + "long " * 400, "text\0with a NUL\x07", sender="\"\" <@>"))
    w("rtl.eml", letter("مرحبا بك في البريد الإلكتروني", "<div dir=rtl>" + "مرحبا abc 123 <b>عالم</b> " * 60 + "</div>", kind="text/html"))
    w("deep.eml", letter("Deep", "<div>" * 3000 + "x" + "</div>" * 3000, kind="text/html"))
    w("table.eml", letter("Wide table", "<table>" + ("<tr>" + "<td colspan=3 width=900>cell</td>" * 30 + "</tr>") * 80 + "</table>", kind="text/html"))
    w("css.eml", letter("Hostile style", "<style>*{width:1e30px;margin:-1e30px;font-size:1e9px;line-height:0;letter-spacing:-1e9em}p{position:absolute;left:-99999999px}</style><p>one<p>two<img src=cid:none width=99999999 height=-5>", kind="text/html"))
    w("newsletter.eml", letter("News", "<h1>News</h1><p>One</p>", "List-Unsubscribe: <https://example.org/u>, <mailto:u@example.org>\r\nList-Unsubscribe-Post: List-Unsubscribe=One-Click\r\n", kind="text/html"))
    w("invite.eml", letter("Invitation", (FILES / "event.ics").read_text(), kind="text/calendar; method=REQUEST"))
    parts = "".join(f"--b\r\nContent-Type: {t}\r\nContent-Disposition: attachment; filename=\"{n}\"\r\n\r\n{d}\r\n" for t, n, d in
                    [("text/plain", "../../etc/passwd", "x"), ("image/png", "not.png", "not a picture"), ("application/pdf", "bad.pdf", "%PDF-1.7\n1 0 obj<</Type/Catalog/Pages 1 0 R>>endobj trailer<</Root 1 0 R>>"), ("text/calendar", "", "BEGIN:VCALENDAR")])
    w("files.eml", letter("Attachments", "--b\r\nContent-Type: text/plain\r\n\r\nsee the files\r\n" + parts + "--b--\r\n", kind="multipart/mixed; boundary=b"))
    w("nest.eml", letter("Nested", "".join(f"--b{i}\r\nContent-Type: multipart/mixed; boundary=b{i + 1}\r\n\r\n" for i in range(200)), kind="multipart/mixed; boundary=b0"))
    for i, page in enumerate(sorted((ROOT / "tests/html").glob("*.html"))):
        w(f"page-{i:02}.eml", letter(page.stem, page.read_text(errors="replace"), kind="text/html"))
    w("many.mbox", b"".join(b"From x Thu Dec 24 09:00:00 2026\r\n" + letter(f"Letter {i} of many", "text\r\n\r\n") for i in range(300)))
    paths = sorted("build/chaos/files/" + p.name for p in FILES.iterdir())
    paths += sorted(str(p.relative_to(ROOT)) for p in (ROOT / "tests/media").iterdir() if p.suffix != ".gz" and p.is_file())
    paths += ["tests/media", "build/chaos/files/not-there.txt"]
    (FILES / "list").write_text("\n".join(paths) + "\n")
    mark.write_text("")


# ── Shut in ─────────────────────────────────────────────────────
Result = collections.namedtuple("Result", "code err log seconds dir")
PASS_ON = ("MONKEY_",)


def command(binary, script, work, valgrind=False, env=None, home=None):
    tz, lang = "Asia/Tbilisi", "C.UTF-8"
    e = {"HOME": "/work/home", "XDG_RUNTIME_DIR": "/work/run", "XDG_CONFIG_HOME": "/work/home/config", "XDG_DATA_HOME": "/work/home/data", "XDG_CACHE_HOME": "/work/home/cache",
         "XDG_STATE_HOME": "/work/home/state", "FOSTA_HOME_OK": "1", "FOSTA_DEBUG": "1", "TZ": tz, "LANG": lang, "PATH": "/none", "MONKEY_DIR": "/work", "MONKEY_LOG": "/work/log",
         "MONKEY_FILES": "build/chaos/files/list", "XDG_DATA_DIRS": "/run/current-system/sw/share",
         "ASAN_OPTIONS": "detect_leaks=1:exitcode=79:allocator_may_return_null=1:max_allocation_size_mb=3000:detect_stack_use_after_return=1:strict_string_checks=1:quarantine_size_mb=64",
         "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1:exitcode=79", "MONKEY_HANG": "2"}
    if "san-" in binary.name:
        e.update(MONKEY_HANG="12", MONKEY_MB="4000", MONKEY_COMPARE="60")
    if valgrind:
        e.update(MONKEY_HANG="120", MONKEY_MB="4000", MONKEY_COMPARE="25")
    e.update({k: v for k, v in os.environ.items() if k.startswith(PASS_ON)})
    e.update(env or {})
    for d in ("home", "run", "bin"):
        (work / d).mkdir(exist_ok=True)
    c = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv", "--ro-bind", "/nix", "/nix", "--ro-bind", "/etc/fonts", "/etc/fonts", "--ro-bind", "/etc/static", "/etc/static",
         "--ro-bind-try", "/etc/localtime", "/etc/localtime", "--ro-bind-try", "/etc/zoneinfo", "/etc/zoneinfo", "--ro-bind-try", "/etc/ssl", "/etc/ssl", "--ro-bind", "/run/current-system", "/run/current-system",
         "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp", "--bind", str(work), "/work", "--ro-bind", str(ROOT / "tests"), "/src/tests", "--ro-bind", str(FILES), "/src/build/chaos/files",
         "--ro-bind", str(binary), "/src/fosta", "--chdir", "/src"]
    if home:
        c += ["--bind", str(home), "/work/home"]
    for k, v in e.items():
        c += ["--setenv", k, v]
    if valgrind:
        c += [VALGRIND, "-q", "--error-exitcode=80", "--exit-on-first-error=yes", "--errors-for-leak-kinds=definite", "--leak-check=full", "--num-callers=30"]
    return c + ["/src/fosta", "--demo", "--headless", script]


def run(binary, script, valgrind=False, env=None, timeout=900, keep=False, home=None):
    """script: "monkey:SEED:STEPS" or the text of a script"""
    work = pathlib.Path(tempfile.mkdtemp(prefix="monkey-", dir=OUT / "tmp"))
    try:
        if not script.startswith("monkey:"):
            (work / "script.txt").write_text(script)
            script = "/work/script.txt"
        t = time.time()

        def limits():
            resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
            resource.setrlimit(resource.RLIMIT_FSIZE, (1 << 30, 1 << 30))  # the memory of a box counts as a file, too: 556 MB of addresses
            os.nice(10)
        p = subprocess.Popen(command(binary, script, work, valgrind, env, home), stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL, preexec_fn=limits)
        try:
            out, err = p.communicate(timeout=timeout)
            code = p.returncode
        except subprocess.TimeoutExpired:
            p.kill()
            out, err = p.communicate()
            code, err = 124, err + b"\nMONKEY timeout: the run did not end in time\n"
        text = err.decode(errors="replace")
        if os.environ.get("MONKEY_LOUD"):
            text = out.decode(errors="replace") + text
        log = (work / "log").read_text(errors="surrogateescape") if (work / "log").exists() else ""
        pictures = [(p.name, p.read_bytes()) for p in work.glob("*.png")]
        return Result(code, symbols(binary, text), log, time.time() - t, pictures)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def symbols(binary, text):
    """Names and lines for the addresses of backtrace()"""
    at = re.findall(r"/src/fosta\([^)]*?\+?(0x[0-9a-f]+)\) \[", text)
    at_all = re.findall(r"^(/src/fosta\(([^)]*)\) \[0x[0-9a-f]+\])$", text, re.M)
    if not at_all:
        return text
    names = {}
    out = subprocess.run(["nm", "-n", str(binary)], capture_output=True, text=True).stdout
    for l in out.splitlines():
        f = l.split()
        if len(f) == 3:
            names.setdefault(f[2], int(f[0], 16))
    want = []
    for whole, inside in at_all:
        name, _, off = inside.partition("+")
        want.append((whole, (names.get(name, 0) if name else 0) + int(off or "0", 16)))
    r = subprocess.run(["addr2line", "-Cfpe", str(binary)] + [hex(max(a - 1, 0)) for _, a in want], capture_output=True, text=True).stdout.splitlines()
    for (whole, _), line in zip(want, r):
        text = text.replace(whole, "    " + line.replace(str(ROOT) + "/", ""), 1)
    return text


OURS = re.compile(r"(monkey|script_run|run_line|own_command|session|replay|one_thing|on_crash|trace_to|on_exit|say\b)")


def signature(r):
    """What makes two failures the same: the kind and the innermost functions of the program"""
    if r.code == 0:
        return None
    t = r.err
    kind = "exit%d" % r.code
    m = re.search(r"^MONKEY (?!good)(\w+): (.*)", t, re.M)
    detail = ""
    if m:
        kind = m[1]
        if kind in ("counts", "list", "state", "undo", "overlay", "redrawing", "script", "memory"):
            detail = re.sub(r"\"[^\"]*\"", "Q", re.sub(r"undone:.*", "", m[2]))
            detail = re.sub(r"-?\d[\da-f.]*", "N", detail)[:90]
    m = re.search(r"ERROR: AddressSanitizer:? ([\w-]+)", t) or re.search(r"runtime error: ([^\n]*)", t)
    if m:
        kind = "asan" if "AddressSanitizer" in m[0] else "ubsan"
        detail = re.sub(r"0x[0-9a-f]+|-?\d+(\.\d+)?(e[+-]?\d+)?", "N", m[1])[:80]
    if "LeakSanitizer" in t and not m:
        kind = "leak"
    if r.code == 80:
        kind = "valgrind"
    names = re.findall(r"#\d+ 0x[0-9a-f]+ in (\w+) (src/\S+|/\S*?src/\S+)", t) or re.findall(r"^\s+(\w+) at (\S*src/\S+)", t, re.M) or re.findall(r"by 0x\w+: (\w+) \((\w+\.c:\d+)\)|at 0x\w+: (\w+) \((\w+\.c:\d+)\)", t)
    frames = [n[0] or n[2] if len(n) > 2 else n[0] for n in names if not OURS.search(n[0] or n[-2]) and "monkey" not in n[-1]]
    skip = ("xmalloc", "xcalloc", "xrealloc", "xstrdup", "xstrndup", "buf_add", "die")
    frames = [f for f in frames if f not in skip][:3]
    return " ".join([kind, detail] + frames).replace("  ", " ").strip()


# ── Shrinking ───────────────────────────────────────────────────
def shrink(binary, lines, want, valgrind=False, jobs=2, env=None, budget=900):
    end = time.time() + budget
    tries = [0]

    def fails(part):
        tries[0] += 1
        return signature(run(binary, "\n".join(part) + "\n", valgrind, env, timeout=400)) == want
    if not fails(lines) and not fails(lines):
        return None
    # The end first: what comes last is most often what matters
    n = 1
    while n < len(lines) and time.time() < end:
        if fails(lines[-n:]):
            lines = lines[-n:]
            break
        n *= 2
    parts = 2
    with cf.ThreadPoolExecutor(jobs) as pool:
        while len(lines) > 1 and time.time() < end:
            size = max(1, len(lines) // parts)
            cuts = [lines[:i] + lines[i + size:] for i in range(0, len(lines), size)]
            hit = None
            for i in range(0, len(cuts), jobs):
                group = cuts[i:i + jobs]
                for c, ok in zip(group, pool.map(fails, group)):
                    if ok and hit is None:
                        hit = c
                if hit or time.time() > end:
                    break
            if hit is not None:
                lines, parts = hit, max(parts - 1, 2)
            elif size == 1:
                break
            else:
                parts = min(parts * 2, len(lines))
    return lines


# ── Campaigns ───────────────────────────────────────────────────
def note_run(kind, binary, seed, steps, r, sig):
    m = re.search(r"MONKEY good: (\d+) steps, (\d+) frames, (\d+) compared, ([\d.]+) h, longest turn ([\d.]+) s", r.err)
    done = int(m[1]) if m else r.log.count("\n")
    row = [time.strftime("%Y-%m-%d %H:%M:%S"), kind, binary.name, str(seed), str(done), f"{r.seconds:.1f}", m[4] if m else "0", m[5] if m else "0", sig or "good"]
    with open(OUT / "runs.tsv", "a") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        f.write("\t".join(row) + "\n")
    return done


def campaign(a):
    kind = "san" if a.san else "valgrind" if a.valgrind else "qa"
    binary = build("san" if a.san else "qa")
    copy = OUT / "bin" / f"held-{os.getpid()}-{binary.name}"
    shutil.copy2(binary, copy)
    seed, events, bad, start = a.seed or int(time.time()) % 1000000 * 100, 0, 0, time.time()
    first = seed
    known = {p.name for p in (OUT / "found").iterdir()}
    lock = threading.Lock()
    fresh = []

    def one(s):
        r = run(copy, f"monkey:{s}:{a.steps}", a.valgrind, timeout=a.timeout)
        return s, r, signature(r)
    try:
        with cf.ThreadPoolExecutor(a.jobs) as pool:
            waiting = set()
            while True:
                stop = (a.sessions and seed >= first + a.sessions) or (a.events and events >= a.events) or (a.minutes and time.time() - start > a.minutes * 60) or len(fresh) >= a.new
                while not stop and len(waiting) < a.jobs and not (a.sessions and seed >= first + a.sessions):
                    waiting.add(pool.submit(one, seed))
                    seed += 1
                if not waiting:
                    break
                done, waiting = cf.wait(waiting, return_when=cf.FIRST_COMPLETED)
                for f in done:
                    s, r, sig = f.result()
                    events += note_run(kind, binary, s, a.steps, r, sig)
                    if not sig:
                        continue
                    bad += 1
                    name = folder(sig)
                    d = OUT / "found" / name
                    d.mkdir(exist_ok=True)
                    with open(d / "seeds", "a") as g:
                        g.write(f"{kind} {binary.name} {s} {a.steps} {r.log.count(chr(10))}\n")
                    if name in known:
                        continue
                    known.add(name)
                    fresh.append(name)
                    print(f"NEW {name} (seed {s}, {kind})", flush=True)
                    (d / "report").write_text(r.err)
                    (d / "session.txt").write_text(r.log, errors="surrogateescape")
                    for n, data in r.dir:
                        (d / n).write_bytes(data)
    finally:
        if not fresh or a.no_shrink:
            copy.unlink(missing_ok=True)
    if not a.no_shrink:
        for name in fresh:
            shrink_found(copy, name, a)
        copy.unlink(missing_ok=True)
    spent = time.time() - start
    print(f"{kind} {binary.name}: {events} events in {spent / 60:.1f} min ({events / max(spent, 1):.0f}/s), {bad} sessions failed, {len(fresh)} new kinds")
    return 1 if bad else 0


def folder(sig):
    return re.sub(r"[^\w.-]+", "_", sig)[:120]


def shrink_found(binary, name, a):
    """The found session, played back: any failure of its own counts, as the build may be newer"""
    d = OUT / "found" / name
    lines = (d / "session.txt").read_text(errors="surrogateescape").splitlines()
    want = signature(run(binary, "\n".join(lines) + "\n", a.valgrind))
    small = want and shrink(binary, lines, want, a.valgrind, a.jobs, budget=a.shrink)
    if not small:
        print(f"  {name}: does not fail when played back with {binary.name}", flush=True)
        (d / "unsteady").write_text(binary.name + "\n")
        return
    r = run(binary, "\n".join(small) + "\n", a.valgrind)
    (d / "small.txt").write_text("\n".join(small) + "\n", errors="surrogateescape")
    (d / "small-report").write_text(r.err)
    print(f"  {name}: {len(small)} lines{'' if folder(want) == name else ', now ' + want}", flush=True)


def stats():
    rows = [l.rstrip("\n").split("\t") for l in open(OUT / "runs.tsv")] if (OUT / "runs.tsv").exists() else []
    by = collections.OrderedDict()
    for r in rows:
        k = by.setdefault((r[1], r[2]), [0, 0, 0.0, 0.0, 0, r[0]])
        k[0] += 1; k[1] += int(r[4]); k[2] += float(r[5]) / 3600; k[3] += float(r[6]); k[4] += r[8] != "good"
    print("first run            kind      build            sessions  events     machine h  made h   failed  events between failures")
    for (kind, b), k in by.items():
        print(f"{k[5]}  {kind:8}  {b:15}  {k[0]:7}  {k[1]:9}  {k[2]:8.2f}  {k[3]:7.1f}  {k[4]:5}   {k[1] // k[4] if k[4] else 'none failed'}")
    streak = 0
    for r in reversed(rows):
        if r[8] != "good":
            break
        streak += int(r[4])
    print(f"all: {sum(int(r[4]) for r in rows)} events, {sum(float(r[5]) for r in rows) / 3600:.2f} machine hours, {sum(float(r[6]) for r in rows):.1f} h of made time; {streak} events since the last failure")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("what", choices=["run", "one", "play", "shrink", "found", "crash", "soak", "stats", "build"])
    p.add_argument("rest", nargs="*")
    for f in ("san", "valgrind", "loud", "no-shrink"):
        p.add_argument("--" + f, action="store_true")
    p.add_argument("--jobs", type=int, default=2)
    p.add_argument("--steps", type=int, default=600)
    p.add_argument("--seed", type=int)
    p.add_argument("--events", type=int)
    p.add_argument("--sessions", type=int)
    p.add_argument("--minutes", type=float)
    p.add_argument("--timeout", type=int, default=900)
    p.add_argument("--new", type=int, default=6, help="stop after so many new kinds of failure")
    p.add_argument("--shrink", type=int, default=400, help="seconds for each")
    p.add_argument("--binary")
    p.add_argument("-o")
    a = p.parse_args()
    for d in ("bin", "tmp", "found"):
        (OUT / d).mkdir(parents=True, exist_ok=True)
    make_files()
    kind = "san" if a.san else "qa"
    if a.loud:
        os.environ["MONKEY_LOUD"] = "1"
    if a.what == "stats":
        return stats()
    if a.what == "run":
        return campaign(a)
    binary = pathlib.Path(a.binary) if a.binary else build(kind)
    if a.what == "found":  # shrinks what has not been yet
        copy = OUT / "bin" / f"held-{os.getpid()}-{binary.name}"
        shutil.copy2(binary, copy)
        for d in sorted((OUT / "found").iterdir()):
            if not (d / "small.txt").exists() and not (d / "unsteady").exists() and (not a.rest or any(x in d.name for x in a.rest)):
                shrink_found(copy, d.name, a)
        copy.unlink(missing_ok=True)
    elif a.what == "build":
        print(binary)
    elif a.what == "one":
        r = run(binary, f"monkey:{a.rest[0]}:{a.rest[1]}", a.valgrind)
        if a.o:
            pathlib.Path(a.o).write_text(r.log, errors="surrogateescape")
        print(r.err[-6000:], f"exit {r.code}, {r.seconds:.1f} s, signature: {signature(r)}")
        return r.code
    elif a.what == "play":
        r = run(binary, pathlib.Path(a.rest[0]).read_text(errors="surrogateescape"), a.valgrind)
        for name, data in r.dir:  # what the script shot: "shot /work/a.png"
            if a.o:
                (pathlib.Path(a.o) / name).write_bytes(data)
        print(r.err[-9000:], f"exit {r.code}, {r.seconds:.1f} s, signature: {signature(r)}")
        return r.code
    elif a.what == "shrink":
        lines = pathlib.Path(a.rest[0]).read_text(errors="surrogateescape").splitlines()
        want = signature(run(binary, "\n".join(lines) + "\n", a.valgrind))
        small = want and shrink(binary, lines, want, a.valgrind, a.jobs, budget=a.shrink)
        if not small:
            print("does not fail (again)")
            return 1
        text = "\n".join(small) + "\n"
        pathlib.Path(a.o).write_text(text, errors="surrogateescape") if a.o else print(text)
        print(want)
    elif a.what == "crash":
        bad = 0
        tests = sorted((ROOT / "tests/app/crash").glob("*.txt"), key=lambda f: int(re.sub(r"\D", "", f.stem) or 0))
        for f in tests:
            if a.rest and f.stem not in a.rest:
                continue
            r = run(binary, f.read_text(errors="surrogateescape"), a.valgrind)
            bad += r.code != 0
            print(f"{'ok      ' if r.code == 0 else 'FAILED  '} {f.stem}  {signature(r) or ''}")
        return 1 if bad else 0
    elif a.what == "soak":
        hours, seed, table = float(a.rest[0]), int(a.rest[1]), pathlib.Path(a.rest[2])
        d = pathlib.Path(tempfile.mkdtemp(prefix="soak-", dir=OUT / "tmp"))
        r = run(binary, f"monkey:{seed}:{a.steps}", a.valgrind, {"MONKEY_SOAK": "/work/home/table", "MONKEY_COMPARE": "50"}, timeout=int(hours * 3600), home=d)
        if (d / "table").exists():
            shutil.copy(d / "table", table)
        shutil.rmtree(d, ignore_errors=True)
        note_run("soak-" + kind, binary, seed, a.steps, r, signature(r))
        print(r.err[-4000:], f"exit {r.code}, {r.seconds:.0f} s, signature: {signature(r)}")
        return r.code


if __name__ == "__main__":
    sys.exit(main())
