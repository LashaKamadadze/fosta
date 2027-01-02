"""The steps of the gate; run.sh starts it. Each step gives rows: name, ok or not, seconds, what went wrong."""
import concurrent.futures as cf, contextvars, fcntl, glob, hashlib, json, os, re, shutil, signal, subprocess, sys, tempfile, threading, time

ROOT = os.path.realpath(os.path.join(os.path.dirname(__file__), "../.."))
G = f"{ROOT}/build/gate"
T = f"{G}/tree"  # the copy that is built and tested
TOOLS = f"{G}/tools"
HERE = f"{ROOT}/tests/gate"
JOBS, PAR = int(os.environ.get("JOBS", 4)), int(os.environ.get("PAR", 3))
sys.path.insert(0, HERE)
rows, LOG = [], None
DONE = {}  # --go-on: what the run that broke off has found green already
OK, BAD, SKIP = "ok", "FAILED", "skipped"
ALONE = "ALONE"  # red among the others, and then green when it had the machine for itself: neither red nor green, somebody has to look
AGAIN = {}  # how each check was run, for that
OF = contextvars.ContextVar("of", default="")  # the step of the list that this thread works for: several go side by side
ONE = threading.Lock()  # for what they share: the rows, clock.so
ROOM = threading.BoundedSemaphore(int(os.environ.get("ROOM", 24)))  # commands at a time, whatever steps they belong to; the live tests, which mostly wait, have DESK


BESIDE = {"strace": "strace", "openssl": "openssl", "poppler": "pdftotext", "curl": "curl", "jq": "jq", "python": "python3", "gnupg": "gpg", "rsop": "rsop"}  # packages of tools.nix that the tests call, and a program of each


# ── Running things ───────────────────────────────────────────────
def environment(home):
    """Nothing of the user's: no home, no desktop, no session bus, always the same place, language and fonts"""
    keep = {k: v for k, v in os.environ.items() if k in ("PATH", "TERM", "USER", "LOCALE_ARCHIVE", "NIX_PATH", "NIX_SSL_CERT_FILE", "SSL_CERT_FILE") or k.startswith(("NIX_CC", "NIX_CFLAGS", "NIX_LDFLAGS", "NIX_HARDENING", "NIX_BINTOOLS"))}
    for line in open(f"{G}/sys.env"):
        k, v = line.rstrip("\n").split("=", 1)
        keep[k] = v
    more = [f"{TOOLS}/{t}/bin" for t in BESIDE] + [os.path.dirname(keep.pop("SYS_DBUS"))]
    os.makedirs(f"{home}/run", mode=0o700, exist_ok=True)
    keep |= {"PATH": keep["PATH"] + ":" + ":".join(more), "HOME": home, "XDG_RUNTIME_DIR": f"{home}/run", "TZ": "Asia/Tbilisi", "TZDIR": f"{TOOLS}/tzdata/share/zoneinfo", "LANG": "C.UTF-8",
             "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent/bus", "FONTCONFIG_FILE": f"{TOOLS}/fonts.conf", "PYTHONDONTWRITEBYTECODE": "1",
             "NIX_CACHE_HOME": os.path.expanduser("~/.cache/nix"), "NIX_CONFIG": "warn-dirty = false",
             "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1", "ASAN_OPTIONS": "detect_leaks=1", "FOSTA_DEBUG": "1",  # a crash may leave a dump, so that coredumpctl can say where it was
             "REVIEW_STRICT": "1",  # what the tests called review_ find is red, and not only printed
             "GATE_BOX": "1",  # tests/test_box.c: every layer has to be there, and nobody else's around us
             "FOSTA_PATIENCE": "6"}  # seconds a script waits for what it expects, also on a busy machine
    return keep


def run(cmd, log, limit=300, cwd=T, env=None):
    """Runs one command, when there is room"""
    if OF.get() in ("", *CROWD):
        return run_now(cmd, log, limit, cwd, env)
    with ROOM:
        return run_now(cmd, log, limit, cwd, env)


def run_now(cmd, log, limit, cwd, env):
    """In a home of its own; ends all it started; (code, seconds). 124: too slow"""
    home = tempfile.mkdtemp(prefix="fosta-gate-", dir="/tmp")
    t0 = time.time()
    os.makedirs(os.path.dirname(log), exist_ok=True)
    os.makedirs(f"{home}/.cache")
    os.symlink(os.path.expanduser("~/.cache/fosta-dev"), f"{home}/.cache/fosta-dev")  # the compiler's surroundings: some scripts ask for them by this name
    try:
        with open(log, "wb") as out:
            try:
                p = subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, cwd=cwd, env=environment(home) | (env or {}) | {"GATE_LOG": log}, start_new_session=True, shell=isinstance(cmd, str))
            except OSError as e:  # not there, or nobody may start it: red, and the others go on
                out.write(f"FAILED to start: {e}\n".encode())
                return 126, 0.0
            STARTED.add(p.pid)
            try:
                code = p.wait(limit)
            except subprocess.TimeoutExpired:
                code = 124
                out.write(f"\ngate: not done after {limit} s\n".encode())
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            p.wait()
            STARTED.discard(p.pid)
        return code, time.time() - t0
    finally:
        shutil.rmtree(home, ignore_errors=True)


STARTED = set()


def end_all(*_):
    """Told to stop: nothing goes on without us, writing into the logs of the next run"""
    for pid in list(STARTED):
        try:
            os.killpg(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    os._exit(143)


def text(log):
    return open(log, errors="replace").read()


TELLS = re.compile(r"error:|runtime error|ERROR: |FAILED|Assertion|assert|expected|not |undefined reference|differs|\d+: ", re.I)


def reason(log):
    """The line of a log that says most"""
    lines = [s.strip() for s in text(log).splitlines() if s.strip()]
    for pattern in (r"runtime error|ERROR: \w+Sanitizer|error:|undefined reference|Assertion|\*\*\* |not done after|uninitialised|Invalid (?:read|write|free)|definitely lost", r"^FAILED|FAIL|expected|: .* is .*not ", r"rror"):
        for s in lines:
            if re.search(pattern, s) and not re.match(r"make.*Error", s):
                return s[:240]
    return lines[-1][:240] if lines else "no word"


def row(step, name, state, seconds=0.0, why="", log=""):
    r = {"check": f"{step}:{name}" if name else step, "state": state, "s": round(seconds, 1), "why": why, "log": log}
    with ONE:
        rows.append(r)
        with open(f"{LOG}/progress.jsonl", "a") as f:  # what is known when the machine goes down in the middle, and whose row it was
            f.write(json.dumps(r | ({"of": OF.get()} if OF.get() else {})) + "\n")
        print(f"{state:8} {r['check']:42} {seconds:6.1f} s  {why if state != OK else ''}"[:220], flush=True)
    return state == OK


def check(step, name, cmd, limit=300, good=None, tries=1, **more):
    if f"{step}:{name}" in DONE:
        return row(step, name, OK, DONE[f"{step}:{name}"]["s"])
    log = f"{LOG}/{step}/{re.sub(r'[^A-Za-z0-9_.-]', '_', name) or step}.log"
    AGAIN[f"{step}:{name}" if name else step] = (cmd, limit, good, more)
    code, s = run(cmd, log, limit, **more)
    ok, why = judged(code, log, good)
    return row(step, name, OK if ok else BAD, s, why, log)


def judged(code, log, good=None):
    ok = code == 0 and not re.search(r"runtime error:|AddressSanitizer|LeakSanitizer", text(log)) and (not good or good(text(log)))
    return ok, "" if ok else (reason(log) if code >= 0 else f"killed by {signal.Signals(-code).name}: " + reason(log))


def once_more_alone():
    """At the end, when nothing runs beside it: each red check a second time. What it said both times stays in the record"""
    red = [r for r in rows if r["state"] == BAD and r["check"] in AGAIN and not r["why"].startswith("does not build")]
    if red:
        print(f"\n{len(red)} red, each once more and alone:", flush=True)
    for r in red:
        cmd, limit, good, more = AGAIN[r["check"]]
        log = r["log"][:-4] + ".alone.log"
        code, s = run(cmd, log, limit, **more)
        ok, why = judged(code, log, good)
        r |= {"state": ALONE if ok else BAD, "alone": "green" if ok else "red", "alone_s": round(s, 1), "alone_log": log}
        r["why"] = ("among the others: " + r["why"] + "; alone: green") if ok else (r["why"] + ("; alone the same" if why == r["why"] else "; alone: " + why))
        print(f"{r['state']:8} {r['check']:42} {s:6.1f} s  {'green now, and red before' if ok else why}"[:220], flush=True)


def pool(jobs, n=PAR):
    with cf.ThreadPoolExecutor(n) as ex:
        for f in [ex.submit(contextvars.copy_context().run, *j) for j in jobs]:
            f.result()


# ── What fell over, whether or not the test noticed ──────────────
FELL = {4: "SIGILL", 5: "SIGTRAP", 6: "SIGABRT", 7: "SIGBUS", 8: "SIGFPE", 11: "SIGSEGV", 31: "SIGSYS"}
ON_PURPOSE = re.compile(r"^(?:unit[a-z-]*|release|alone):box$")  # test_box.c makes its boxes do what is forbidden, and lets one fall
SAID = set()  # the crashes that have their row already
BOXES = {}  # processes named fosta-box that belong to a program of ours: they tell nobody their path


def watch_boxes():
    def look():
        while True:
            for d in os.scandir("/proc"):
                if d.name.isdigit() and int(d.name) not in BOXES:
                    try:
                        name, rest = open(f"/proc/{d.name}/stat").read().split(" (", 1)[1].rsplit(") ", 1)
                        if name == "fosta-box":
                            at = rest.split()[1]
                            BOXES[int(d.name)] = os.readlink(f"/proc/{at}/exe").startswith(T + "/") and dict(x.split("=", 1) for x in open(f"/proc/{at}/environ").read().split("\0") if "=" in x).get("GATE_LOG", "?")
                    except (OSError, ValueError, IndexError):
                        pass
            time.sleep(.3)
    threading.Thread(target=look, daemon=True).start()


def fallen(step, since):
    """One red row for each program of the gate that crashed, or was ended by the kernel for a call that is forbidden, since then"""
    def journal(*more):
        p = subprocess.run(["journalctl", "-q", "-a", "-o", "json", "--no-pager", f"--since=@{int(since)}", *more], capture_output=True, text=True, errors="replace")
        if p.returncode:
            raise OSError(p.stderr.strip()[:150])
        return [json.loads(line) for line in p.stdout.splitlines()]

    def words(v):
        return bytes(v).decode(errors="replace") if isinstance(v, list) else v or ""

    time.sleep(1.5)  # until the journal has it
    seen, found = set(), []
    try:
        for d in journal("MESSAGE_ID=fc2e22bc6ee647b6b90729ab34a250b1"):
            sig, exe, env = int(d.get("COREDUMP_SIGNAL", 0)), words(d.get("COREDUMP_EXE")), words(d.get("COREDUMP_ENVIRON"))
            log = re.search(r"^GATE_LOG=(.*)$", env, re.M)
            seen.add(int(d["COREDUMP_PID"]))
            sent = sig != 6 and int(d.get("COREDUMP_CODE", 1)) <= 0 or re.search(rf"^GATE_SENDS={sig}$", env, re.M)  # by another process: a test that ends the program so (an older systemd does not say it)
            if sig in FELL and not sent and (log or exe.startswith(T + "/")):
                def line_of(m):  # the journal knows no names of ours
                    p = subprocess.run(["addr2line", "-f", "-s", "-e", m[1], m[2]], capture_output=True, text=True)
                    return " ".join(p.stdout.split()) or m[0]
                where = "; ".join(re.sub(r"n/a \((\S+) \+ (0x[0-9a-f]+)\)", line_of, m.strip()) for m in re.findall(r"^ *#\d+ +\S+ (.*)$", words(d.get("MESSAGE")), re.M)[:6])
                found.append((log and log[1], f"{FELL[sig]} in {words(d.get('COREDUMP_CMDLINE')) or exe}  {where}"))
        for d in journal("-k"):
            line = words(d.get("MESSAGE"))
            m = re.search(r'type=1326 .* pid=(\d+) comm="([^"]*)" exe="([^"]*)" sig=31 .* syscall=(\d+)', line)
            if m and m[3].startswith(T + "/"):
                found.append((BOXES.get(int(m[1])) or (f"{LOG}/unit/box.log" if m[3].endswith("/tests/box") else None), f"SIGSYS in {m[2]} ({m[3]}): system call {m[4]}"))
            m = re.search(r"^(?:traps: )?(fosta-box)\[(\d+)\](.*)", line)  # not dumpable, so only the kernel tells
            if m and int(m[2]) not in seen and " in box[" not in m[3] and BOXES.get(int(m[2]), "?"):
                found.append((BOXES.get(int(m[2])), f"{m[1]}{m[3]}"))
    except (OSError, ValueError) as e:
        return row(step, "nothing crashed", SKIP, 0, f"the journal cannot be read: {e}")
    names = {r[k]: r["check"] for r in rows for k in ("log", "alone_log") if r.get(k)}
    bad = 0
    for log, what in found:
        if (log, what) in SAID:  # by a step that ran beside this one
            continue
        SAID.add((log, what))
        name = names.get(log) or (f"{step}:{os.path.basename(log)[:-4]}" if log and log != "?" else "")
        if not ON_PURPOSE.search(name):
            bad += 1
            row(step, f"crash {bad}", BAD, 0, f"in {name or 'a check that is not known'}: {what}", log if log and log != "?" else "")
    if not bad:
        row(step, "nothing crashed", OK)


# ── The copy ─────────────────────────────────────────────────────
def newest():
    t = 0
    for d in ("src", "tests", "packaging"):
        for at, dirs, files in os.walk(f"{ROOT}/{d}"):
            dirs[:] = [x for x in dirs if x not in ("__pycache__", "gate")]
            t = max([t] + [os.stat(f"{at}/{f}").st_mtime for f in files if os.path.exists(f"{at}/{f}")])
    return t


# All of the tree but what is made or private: a file that somebody adds to the root (LICENSE, NOTICE) comes along by itself
NOT_COPIED = ["/build", "/.*", "/result*", "/vgcore.*", "/tests/gate/golden", "/docs", "__pycache__"]


def snapshot():
    """By content, with the time of now: a file saved while the last run compiled must count as newer than its object"""
    os.makedirs(T, exist_ok=True)
    for _ in range(20):
        before = newest()
        subprocess.run(["rsync", "-rlpc", "--delete", "--delete-excluded", *[f"--exclude={x}" for x in NOT_COPIED], "--filter=P /build", "./", T + "/"], cwd=ROOT, check=True)
        if newest() == before:
            break
        time.sleep(3)


def digest(at=None, parts=("src", "packaging", "Makefile", "LICENSE", "NOTICE")):
    """One number for the sources: names and contents, in order. The same for the tree and for the copy, or they differ"""
    at, h = at or T, hashlib.sha256()
    files = sorted(os.path.relpath(f"{d}/{f}", at) for p in parts for d, _, fs in ([(at, 0, [p])] if os.path.isfile(f"{at}/{p}") else os.walk(f"{at}/{p}")) for f in fs if "__pycache__" not in d)
    for f in files:
        h.update(f.encode() + b"\0" + hashlib.sha256(open(f"{at}/{f}", "rb").read()).digest())
    return h.hexdigest()


def essence(exe):
    """One number for what a program is: its code and its data, without the places on the disk that the debug information names"""
    h = hashlib.sha256()
    for part in (".text", ".rodata", ".data", ".data.rel.ro", ".init_array", ".fini_array"):
        with tempfile.NamedTemporaryFile() as f:
            subprocess.run(["objcopy", "-O", "binary", f"--only-section={part}", "--set-section-flags", f"{part}=alloc", exe, f.name], check=True)
            h.update(part.encode() + open(f.name, "rb").read())
    return h.hexdigest()


def stamp():
    return {"sources": digest(), "tests": digest(parts=("tests",))} | {f"program {k}": essence(program(k)) for k in KINDS if os.path.exists(program(k))}


# ── Build ────────────────────────────────────────────────────────
# The program is linked from the objects the unit tests use, so that nothing is compiled twice
KINDS = {"gcc": ("gcc", "build/gcc/obj", ""), "release": ("gcc", "build/release/obj", "RELEASE=1"), "san": ("gcc", "build/gcc/san", "SAN=1"), "clang": ("clang", "build/clang/obj", "")}


def program(kind="gcc"):
    return f"{T}/{KINDS[kind][1]}/fosta"


def build(kind, step="build"):
    cc, b, san = KINDS[kind]
    warned = f"{G}/warned-{kind}"  # these files gave warnings last time: they must be heard again
    if os.path.exists(warned):
        for f in open(warned).read().split():
            for o in (f"{T}/{b}/{f}",):
                if os.path.exists(o):
                    os.remove(o)
        os.remove(warned)
    path = {"PATH": f"{TOOLS}/clang/bin:" + os.environ["PATH"]} if kind == "clang" else {}
    log = f"{LOG}/build/{kind}.log"
    make = f"make -s -k -j{JOBS} B={b} {san} "
    strict = "" if san == "SAN=1" else " -Werror"  # the checks that the sanitizers put in make gcc warn of what cannot happen
    code, s = run(make + f"CC='{cc}{strict}' {b}/fosta", log, 1800, env=path)
    if code == 0:
        return row(step, kind, OK, s, log=log)
    bad = sorted(set(re.findall(r"\*\*\* \[Makefile:\d+: " + re.escape(b) + r"/(\S+\.o)\]", text(log))))
    code2, s2 = run(make + f"CC='{cc}' {b}/fosta", log + "2", 1800, env=path)
    open(warned, "w").write("\n".join(bad))
    if code2 != 0 and os.path.exists(program(kind)):
        os.remove(program(kind))  # an old program must not pass for this one
    first = re.search(r"^.*(?:error|undefined reference).*$", text(log + "2") if code2 else text(log), re.M)
    return row(step, kind, BAD, s + s2, ("does not build: " if code2 else "warnings: ") + (first.group(0).strip()[:200] if first else reason(log)), log)


def step_build():
    step_tools()
    build_it()


def build_it():
    """Somebody is always in the middle of a change: one that does not compile gets ten minutes to be finished"""
    start = time.time()
    while True:
        n = len(rows)
        if build("gcc") or not rows[-1]["why"].startswith("does not build") or time.time() - start > 600 or "--same-tree" in sys.argv:
            return
        del rows[n:]
        print("         it may be half a change: again in two minutes", flush=True)
        time.sleep(120)
        snapshot()


def step_build_clang():
    if build("clang", "build"):
        check("build", "clang runs", [program("clang"), "--demo", "--headless", "tests/app/keyboard.txt"], 180)


def step_build_san():
    build("san", "build")


def step_release():
    """What is shipped must be what is tested: the flags of `make release`, for the program, the unit tests and the scripts"""
    if not re.search(r"^release\b.*:", open(f"{T}/Makefile").read(), re.M):
        return row("release", "", SKIP, 0, "the Makefile has no such target yet")
    if build("release", "release"):
        step_unit("release", "unit-release")
        step_app("release", "app-release")


# ── What the source may not hold ─────────────────────────────────
HEADERS = set("""alloca arpa/inet assert ctype dirent dlfcn errno fcntl fenv float ftw iconv immintrin inttypes langinfo libgen limits malloc linux/audit linux/capability linux/filter linux/input-event-codes
linux/memfd linux/netlink linux/rtnetlink linux/seccomp locale math net/if netdb netinet/in netinet/tcp poll pthread pwd sched signal spawn stdarg stdatomic stdbool stddef stdint stdio stdlib
string strings sys/epoll sys/eventfd sys/file sys/inotify sys/ioctl sys/mman sys/mount sys/prctl sys/random sys/resource sys/signalfd sys/socket sys/stat sys/syscall sys/time sys/timerfd
sys/types sys/uio sys/un sys/wait time unistd wchar wctype arm_neon arm_acle sys/auxv""".split())


def allowed(name):
    """name.txt: pattern, two or more blanks or a tab, the reason"""
    out = []
    for line in open(f"{T}/tests/gate/{name}"):
        if line.strip() and not line.startswith("#"):
            p = re.split(r"\t+|  +", line.rstrip("\n"), maxsplit=1)
            if len(p) < 2:
                sys.exit(f"{name}: no reason given for {line}")
            out.append(re.compile(p[0]))
    return out


def step_tools():
    """What a test would only miss in the middle, or pass by"""
    less = [f"{p} ({t})" for t, p in BESIDE.items() if not os.access(f"{TOOLS}/{t}/bin/{p}", os.X_OK)]
    set_ = dict(line.rstrip("\n").split("=", 1) for line in open(f"{G}/sys.env"))
    less += [k for k in ("SYS_PYTHON", "SYS_KEYRING", "SYS_SECRET_TOOL", "SYS_SWTPM", "SYS_KEEPASSXC", "SYS_DBUS", "STALWART") if not os.access(set_.get(k, ""), os.X_OK)]
    row("build", "every tool is there", BAD if less else OK, 0, "missing: " + ", ".join(less) if less else "")


def step_source():
    sources = [f for f in glob.glob(f"{T}/src/**/*", recursive=True) if os.path.isfile(f)]
    log = f"{LOG}/source.log"
    os.makedirs(LOG, exist_ok=True)
    found = {"includes": [], "own code": [], "addresses": [], "leftovers": [], "version": []}
    said = {f: re.search(w, text(f"{T}/{f}")) for f, w in (("src/base/base.h", r'APP_VERSION "([^"]*)"'), ("nix/package.nix", r'\n  version = "([^"]*)"'), ("packaging/ge.fosta.Mail.metainfo.xml", r'<releases>\s*<release version="([^"]*)"'))}
    said = {f: m[1] if m else "none" for f, m in said.items()}
    if len(set(said.values())) > 1 or not re.fullmatch(r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)", said["src/base/base.h"]):
        found["version"] = [f"{f}: {v}" for f, v in said.items()]
    hosts, own = allowed("addresses.txt"), allowed("tables.txt")
    for f in sources:
        rel = f[len(T) + 1:]
        if not re.search(r"\.[ch]$", f):
            found["own code"].append(f"{rel}: not a C file")
            continue
        s = open(f, errors="replace").read()
        for i, line in enumerate(s.splitlines(), 1):
            m = re.match(r'\s*#\s*(?:include|embed)\s*([<"])([^>"]+)', line)
            if m and m[1] == "<" and m[2].removesuffix(".h") not in HEADERS:
                found["includes"].append(f"{rel}:{i}: <{m[2]}> is not on the list of libc's headers in gate.py")
            if m and (rel, m[2]) == ("src/app/prefs.c", "../../LICENSE"):
                continue  # the page About shows the licence as it lies in the root
            if m and m[1] == '"' and not (os.path.exists(f"{T}/src/{m[2]}") or os.path.exists(os.path.join(os.path.dirname(f), m[2]))):
                found["includes"].append(f"{rel}:{i}: \"{m[2]}\" is not in src/")
            if re.search(r"(?i)generated (by|from|with)|do not edit|written by \S+\.py|made by \S+\.py|SPDX-|all rights reserved|permission is hereby granted|licensed under|copyright \(c\)|adapted from|\bported from", line) and not any(p.search(rel) for p in own):
                found["own code"].append(f"{rel}:{i}: {line.strip()[:140]}")
            if re.search(r"\b(TODO|FIXME|XXX|HACK)\b", line) and "XXXXXX" not in line:
                found["leftovers"].append(f"{rel}:{i}: {line.strip()[:140]}")
            if re.search(r"\bdl(open|sym)\s*\(|\bsystem\s*\(|\bpopen\s*\(", line) and not line.strip().startswith("//"):
                found["own code"].append(f"{rel}:{i}: loads or runs something else: {line.strip()[:120]}")
            bare = re.sub(r"""("(?:[^"\\]|\\.)*")|//.*""", lambda m: m[1] or "", line)  # without the comment
            for m in re.finditer(r'(?:https?|wss?|ldaps?|imaps?|smtps?|ftp)://([A-Za-z0-9.-]+\.[A-Za-z]{2,}|\d+(?:\.\d+){3})|"((?:\d{1,3}\.){3}\d{1,3})"|"((?:[a-z0-9-]+\.)+(?:com|org|net|io|dev|ge|de|cloud|google))"', bare):
                host = m[1] or m[2] or m[3]
                if re.search(r"\.example$|(^|\.)example\.(org|com|net)$", host):
                    continue
                if not any(p.fullmatch(f"{rel} {host}") for p in hosts):
                    found["addresses"].append(f"{rel}:{i}: {host}: {line.strip()[:110]}")
    with open(log, "w") as out:
        for what, list_ in found.items():
            out.write(f"── {what}\n" + "\n".join(list_) + "\n")
    for what, list_ in found.items():
        row("source", what, BAD if list_ else OK, 0, f"{len(list_)}: {list_[0]}" if list_ else "", log)


def step_binary():
    """Only libc, and names that do not clash"""
    p = program()
    if not os.path.exists(p):
        return row("binary", "", SKIP, 0, "there is no program")
    out = subprocess.run(["ldd", p], capture_output=True, text=True).stdout
    foreign = [s.strip() for s in out.splitlines() if not re.search(r"linux-vdso|ld-linux|/lib(c|m|pthread)\.so", s)]
    row("binary", "libc only", BAD if foreign else OK, 0, " ".join(foreign))
    check("binary", "names clash", ["tests/tools/clash.sh", "build/gcc/obj"])


# ── Tests ────────────────────────────────────────────────────────
def step_unit(kind="gcc", step="unit", only=None):
    cc, b, san = KINDS[kind]
    top = os.path.dirname(b)
    names = sorted(os.path.basename(f)[5:-2] for f in glob.glob(f"{T}/tests/test_*.c"))
    path = {"PATH": f"{TOOLS}/clang/bin:" + os.environ["PATH"]} if kind == "clang" else {}
    # test-objects with warnings allowed: they are the business of the step before
    run(f"make -s -k -j{JOBS} B={top} {san} CC={cc} test-objects", f"{LOG}/{step}/objects.log", 1800, env=path)

    def one(t):
        exe = f"{b}/tests/{t}"
        log = f"{LOG}/{step}/{t}.build.log"
        warned = f"{G}/warned-{kind}-test-{t}"
        if os.path.exists(warned):
            os.remove(warned)
            if os.path.exists(f"{T}/{exe}"):
                os.remove(f"{T}/{exe}")
        make = f"make -s B={top} {san} T={t} {exe} CC="
        code, s = run(make + (f"'{cc} -Werror'" if not san.startswith("SAN") else cc), log, 600, env=path)
        if code:
            why = reason(log)
            code, _ = run(make + cc, log + "2", 600, env=path)
            if code:
                return row(step, t, BAD, s, "does not build: " + reason(log + "2"), log + "2")
            open(warned, "w")
            row(step, f"{t}.c", BAD, s, "warnings: " + why, log)
        check(step, t, [exe], 3000)  # jmap takes about 8 minutes with four of its parts at once, nearly all of it real pauses; the gate lets eight run side by side

    pool([(one, t) for t in names if not only or t in only], min(PAR, 2) if san.startswith("SAN") else PAR)


def step_unit_san():
    step_unit("san", "unit-san")


def step_unit_clang():
    step_unit("clang", "unit-clang")


def clock(made={}):
    """clock.so; None when it does not build. Once in a run: others may have it loaded already"""
    so = f"{G}/clock.so"
    with CLOCK:
        if "ok" not in made:
            made["ok"] = not make_clock(so)
    return so if made["ok"] else None


CLOCK = threading.Lock()


def make_clock(so):
    return run(["gcc", "-std=gnu23", "-shared", "-fPIC", "-O2", "-Wall", "-Werror", "-o", so, f"{T}/tests/gate/clock.c"], f"{LOG}/clock.log")[0]


def one_day():
    """For the scripts of the demo it is always Friday, 25 December 2026, half past ten: its letters lie around the hour, and some scripts name days of the week"""
    return str(int(time.mktime((2026, 12, 25, 10, 30, 0, 0, 0, -1)) - time.time()))


def rests(said):
    """What the command `cpu` prints: a window where nothing happens draws nothing. A little is allowed: a clock that goes on, a caret"""
    return all(int(n) <= 2 + 2 * float(ms) / 1000 for ms, n in re.findall(r"^\s*cpu \S+ ms in (\S+) ms, (\d+) frames", said, re.M))


def needs_more(script):
    """A server or a compositor: then it belongs to the full gate (step_desk)"""
    return re.search(r"stalwart|sway|withdraw\.sh|proxy_real\.sh", open(script).read(), re.I)


def cameras(kind, step):
    """The program twice more, with film.c and with monkey.c in the place of script.c"""
    film, monkey = (f"{T}/{KINDS[kind][1]}/{n}" for n in ("film", "monkey"))
    objects = [f"{T}/{KINDS[kind][1]}/{os.path.relpath(f, f'{T}/src')[:-2]}.o" for f in glob.glob(f"{T}/src/*/*.c") if not f.endswith("/script.c")]
    flags = ["-fsanitize=address,undefined"] if kind == "san" else []
    wrap = "-Wl," + ",".join(f"--wrap={n}" for n in ("now_s", "loop_step", "win_present", "ui_begin"))
    check(step, "feel/film.c", ["gcc", "-std=gnu23", "-O2", "-g", "-Isrc", *flags, "-o", film, "tests/app/feel/film.c", *objects, wrap, "-lm", "-lpthread"], 300)
    kept = [o for o in objects if not o.endswith("/wl/headless.o")]
    wrap = "-Wl," + ",".join(f"--wrap={n}" for n in re.search(r"^for f in (.*?); do wrap", open(f"{T}/tests/tools/monkey.sh").read(), re.M)[1].split())
    check(step, "crash/monkey.c", ["gcc", "-std=gnu23", "-O2", "-g", "-Isrc", *flags, "-rdynamic", "-o", monkey, "tests/tools/monkey.c", "tests/tools/monkey_win.c", *kept, wrap, "-lm", "-lpthread"], 300)


def app_jobs(kind, shots):
    """Name, command, directory, limit in seconds and place for pictures of every script that needs neither a server nor a
    compositor; and the surroundings of all of them"""
    p, jobs, slow = program(kind), [], 3 if kind == "san" else 1
    film, monkey = (f"{T}/{KINDS[kind][1]}/{n}" for n in ("film", "monkey"))
    os.makedirs(shots, exist_ok=True)
    for f in sorted(glob.glob(f"{T}/tests/app/*.txt") + glob.glob(f"{T}/tests/app/*/*.txt")):
        rel = os.path.relpath(f, f"{T}/tests/app")
        folder = os.path.dirname(rel)
        if os.path.exists(f"{T}/tests/app/{folder}.sh"):
            continue  # compose, reader, seal: their own .sh prepares what they need
        if folder == "feel":  # in slow motion, by the camera that film.c makes of the same objects
            jobs.append((rel[:-4], [film, "--demo", "--headless", f], shots, 250 * slow, shots))
            continue
        if os.path.exists(f"{T}/tests/app/{folder}/run.sh"):  # audit: files, arguments and promises about what was sent; each with a place of its own
            jobs.append((rel[:-4], [f"{T}/tests/app/{folder}/run.sh", p, f], T, 200 * slow, f"{shots}/{rel[:-4]}"))
            continue
        script = open(f).read()
        if folder == "crash":  # found by the monkey, in its words, and in the directory that it is shut in
            f = f"{shots}/{rel.replace('/', '-')}"
            open(f, "w").write(script.replace("/work/", shots + "/"))
            jobs.append((rel[:-4], [monkey, "--demo", "--headless", f], shots, 180 * slow, shots))
            continue
        zone = re.search(r"^# zone (\S+)", script, re.M)  # it is about another zone than the gate's
        jobs.append((rel[:-4], (["env", f"TZ={zone[1]}"] if zone else []) + [p, "--demo", "--headless", f], shots, 180 * slow, shots))
    for f in sorted(glob.glob(f"{T}/tests/app/*.sh")):
        name = os.path.basename(f)[:-3]
        if name == "photos_outside":  # it asks the unit test about photos, not the program; built apart, for the steps with the unit tests may be at theirs just now
            cc, b, san = KINDS[kind]
            top = f"{os.path.dirname(b)}/outside-{kind}"
            exe = f"{top}/{'san' if san == 'SAN=1' else 'obj'}/tests/photo"
            jobs.append((name, ["bash", "-c", f"make -s -j{JOBS} B={top} {san} T=photo CC={cc} {exe} && exec {f} {exe}"], T, 400 * slow, shots))
        elif name != "run" and not needs_more(f):
            jobs.append((name, [f, p], T, 400 * slow, shots))
    so = clock() or sys.exit("tests/gate/clock.c does not build")
    return jobs, {"LIMIT": str(180 * slow), "FOSTA_PATIENCE": str(10 * slow), "LD_PRELOAD": so, "GATE_SHIFT": one_day(), "LANG": "en_US.UTF-8", "ASAN_OPTIONS": "detect_leaks=1:verify_asan_link_order=0"}


def step_app(kind="gcc", step="app", only=None):
    """Every script in tests/app: those that need a server or a compositor belong to the full gate (step_desk)"""
    if not os.path.exists(program(kind)):
        return row(step, "", SKIP, 0, "there is no program")
    if not only or any(n.startswith(("feel/", "crash/")) for n in only):
        cameras(kind, step)
    jobs, more = app_jobs(kind, f"{LOG}/{step}/shots")
    pool([(lambda n, c, d, l, at: check(step, n, c, l, rests, cwd=d, env=more | {"SHOTS": at}), *j) for j in jobs if not only or j[0] in only], min(PAR, 2) if kind == "san" else PAR)


def step_app_san():
    step_app("san", "app-san")


def servers(step):
    """Which Stalwart the live tests meet: 0.15 from nixpkgs, and 1.x where there is one (STALWART1=PROGRAM, or build/gate/stalwart1); server.sh sets each up by its version"""
    one = os.environ.get("STALWART1") or f"{G}/stalwart1"
    if os.access(one, os.X_OK) and "STALWART_IS" in open(f"{T}/tests/stalwart/server.sh").read():
        return [("", {}), (" 1.x", {"STALWART": os.path.realpath(one)})]
    row(step, "1.x", SKIP, 0, "no Stalwart 1.x here: STALWART1=PROGRAM, or put it at build/gate/stalwart1; or server.sh knows only 0.15")
    return [("", {})]


def lasted(step):
    """Seconds that each check took the last time, from the runs that are still there"""
    v = {}
    for f in sorted(glob.glob(f"{G}/runs/*/progress.jsonl")):
        for line in open(f):
            if line.startswith('{"check": "' + step + ":") and line.endswith("}\n"):
                r = json.loads(line)
                v[r["check"][len(step) + 1:]] = r["s"]
    return v


def code(f):
    """A script without its comments and without the words at its head: what it only talks about is not started by it"""
    t = re.sub(r'\A(?:#[^\n]*\n)*"""(.*?)"""', "", open(f, errors="replace").read(), flags=re.S) if f.endswith(".py") else open(f).read()
    return re.sub(r"^\s*#[^\n]*", "", t, flags=re.M)


def run_by(f):
    """For a test of the live program: the script that starts it with RUN=, as the head of the test says, and that RUN"""
    head = open(f).read(3000)
    how, by = re.search(r"\bRUN=([\w./]+\.py)\b", head), re.search(r"tests/app/(?:withdraw|closing)\.sh", head)
    return how and by and (by[0], how[1])


def desk_jobs():
    """Name, command, limit, surroundings, whether it meets a server; every test under tests/app that wants a server or a compositor"""
    p, driver, jobs = program(), f"{T}/build/live-app/plain/driver", []
    named = "".join(code(f) for f in glob.glob(f"{T}/tests/app/*.sh"))
    for f in sorted(glob.glob(f"{T}/tests/app/*.sh")):
        name = os.path.basename(f)[:-3]
        if needs_more(f):
            jobs.append((name, [f] + ([p] if name in ("desktop", "proxy", "sign_in", "spoken", "welcome") else []), 2400, {}, bool(re.search(r"stalwart|withdraw\.sh|proxy_real\.sh", open(f).read(), re.I))))
    # Those that only a RUN= starts, one by one: what no other script names
    for f in sorted(glob.glob(f"{T}/tests/app/live/*.py") + glob.glob(f"{T}/tests/app/audit/*.py") + glob.glob(f"{T}/tests/app/*.py")):
        how = run_by(f)
        if how and f"{os.path.basename(f)}" not in named and os.path.relpath(f, f"{T}/tests/app") not in not_run():
            name = os.path.basename(f)[:-3]
            jobs.append((name, [how[0]], {"boxes": 7200}.get(name, 3600), {"RUN": how[1]}, True))  # boxes: more than twenty tests, each in five ways
    for name in ("progress", "shared"):
        jobs.append((name, [f"tests/app/audit/{name}.sh"], 1200, {}, True))
    jobs.append(("files", ["bash", "-c", 'mkdir -p "$SHOTS" && exec tests/app/audit/files.sh "$1" "$SHOTS"', "files", p], 1200, {}, False))
    jobs.append(("remind", ["bash", "-c", 'mkdir -p "$SHOTS" && exec tests/app/audit/remind.sh "$1" "$SHOTS"', "remind", p], 1200, {}, False))
    jobs.append(("boxes_stay", [f"{TOOLS}/python/bin/python3", "-B", "tests/app/boxes_stay.py", p], 1200, {}, False))
    jobs.append(("letters", ["tests/app/letters/net.sh"], 1800, {}, True))
    jobs.append(("proof", ["tests/app/letters/proof.sh"], 1200, {}, None))  # with the newest server alone: it is the one that asks the world by itself
    return [(n, c, l, e | {"PROGRAM": driver}, s) for n, c, l, e, s in jobs]


def not_run():
    """Files under tests/app that the gate leaves alone, each with its reason: tests/gate/not_run.txt"""
    return dict(line.rstrip("\n").split(None, 1) for line in open(f"{T}/tests/gate/not_run.txt") if line.strip() and not line.startswith("#"))


def nobody_starts(jobs):
    """Tests under tests/app that no job starts, nor anything that a job starts"""
    files = {os.path.relpath(f, f"{T}/tests/app"): code(f) for e in ("py", "sh") for f in glob.glob(f"{T}/tests/app/**/*.{e}", recursive=True)}
    words = " ".join(" ".join(map(str, c)) + " " + e.get("RUN", "") for _, c, _, e, _ in jobs)
    begun = {f for f in files if os.path.basename(f) in words or ("/" not in f and f.endswith(".sh"))} | {f"{d}/run.sh" for d in ("audit",)} | {"audit/platform.sh"}
    todo = list(begun)
    while todo:
        text_ = files.get(todo.pop(), "")
        for f in set(files) - begun:
            name = os.path.basename(f)
            if re.search(r"(?<![\w])" + re.escape(name) + r"\b", text_) or re.search(r"^\s*(?:import|from)\b[^\n]*\b" + re.escape(name[:-3]) + r"\b", text_, re.M):
                begun.add(f)
                todo.append(f)
    return sorted(set(files) - begun - set(not_run()))


def step_desk(only=None):
    """With a private compositor, and with a real server in a network that has only loopback"""
    p = program()
    if not os.path.exists(p):
        return row("desk", "", SKIP, 0, "there is no program")
    jobs = desk_jobs()
    if not only:
        left = nobody_starts(jobs)
        row("desk", "every test is started", BAD if left else OK, 0, "nobody starts " + ", ".join(left) + ": a RUN= line in its head, or a reason in tests/gate/not_run.txt" if left else "")
    run(["tests/app/audit/platform.sh", p, "make"], f"{LOG}/desk/hands.log", 900)
    real = {"FOSTA": p, "HANDS": f"{T}/build/auditp/wl/wl_input"}  # closing.sh: the program itself, and the hands that were just made
    # What several of them want is made once, before they begin side by side
    run(f"make -s -j{JOBS} -f tests/app/live.mk B=build/live-app/plain X=-O2", f"{LOG}/desk/objects.log", 900)
    run(f"{TOOLS}/python/bin/python3 -B tests/letters/letters.py make", f"{LOG}/desk/letters-made.log", 900)
    all_, before, parts = [], lasted("desk"), split()
    both = servers("desk")
    for more, server in both:
        for name, cmd, limit, env, meets in jobs:
            if (meets or (meets is None and server is both[-1][1]) or (meets is False and not more)) and (not only or name + more in only):
                at = f"{LOG}/desk/shots/{name}{more.replace(' ', '-')}"
                os.makedirs(at, exist_ok=True)
                env = {"FOSTA_PATIENCE": "2"} | real | server | env | {"SHOTS": at} | ({} if name in CHIP else {"HIDE_CHIP": "1"})
                if name in parts and f"desk:{name + more}" not in DONE:
                    whole = Whole(name + more, cmd, limit, env, parts[name])
                    all_ += [(name + more, cmd, limit, env, whole, i) for i in range(len(parts[name][0]))]
                else:
                    all_.append((name + more, cmd, limit, env, None, 0))
    if not only or "platform" in only:
        all_.append(("platform", ["tests/app/audit/platform.sh", p], 1200, {"MADE": "1"}, None, 0))
    # Each has a network, a home and pictures of its own, and mostly waits. The longest first, so that none is left over at the end
    all_.sort(key=lambda j: -before.get(j[0], 600) / (1 if not j[4] else max(1, len(j[4].parts) // 2)))
    pool([(lambda n, c, l, e, whole, i: whole.part(i) if whole else check("desk", n, c, l, env=e), *j) for j in all_], int(os.environ.get("DESK", 4)))


CHIP = ("chip", "closing", "server", "desktop")  # these seal their passwords with the chip of this machine; for the others there is none (isolated.sh)


def split():
    """Of the long tests the parts that run side by side, each with a server of its own (split.txt), and the cases of the whole"""
    out = {}
    for line in open(f"{T}/tests/gate/split.txt"):
        if not line.strip() or line.startswith("#"):
            continue
        name, *cases = line.split()
        f = next(f for d in ("live", "audit") for f in [f"{T}/tests/app/{d}/{name}.py"] if os.path.exists(f))
        there = [c for c in re.findall(r"^@(?:test|ways|mine)\b[^\n]*\n(?:@\w[^\n]*\n)*def (\w+)", open(f).read(), re.M)]
        parts, named = [], set()
        for c in cases:  # one,two: these in one part;  one/3: this in three, each every third time round;  one=word: asked for by another word than its name
            c, _, n = c.partition("/")
            both = [x.partition("=") for x in c.split(",")]
            named |= {x for x, _, _ in both}
            for k in range(int(n or 1)):
                parts.append(([w or x for x, _, w in both], f"{k + 1}/{n}" if n else "", {x for x, _, _ in both}))
        rest = [c for c in there[1 if there and there[0] in BEGIN else 0:] if c not in named]  # what is new, too
        if rest:
            parts.append((rest, "", set(rest)))
        out[name] = (parts, set(rest) | named)
    return out


BEGIN = ("two_computers", "two_desks", "two_with_mailboxes", "two_accounts", "begins")  # signs in; each part does it for itself


class Whole:
    """A test in parts: one row, green when every part is, and when every case has been seen to begin in as many of them as it should"""
    def __init__(self, name, cmd, limit, env, how):
        self.name, self.cmd, self.limit, self.env, (self.parts, self.cases) = name, cmd, limit, env, how
        self.got, self.lock = {}, threading.Lock()
        AGAIN[f"desk:{name}"] = (cmd, limit * 2, None, {"env": env})

    def part(self, i):
        words, turn, _ = self.parts[i]
        log = f"{LOG}/desk/{re.sub(r'[^A-Za-z0-9_.-]', '_', self.name)}"
        code, s = run(self.cmd + words, f"{log}.{i + 1}.part.log", self.limit, env=self.env | ({"PART": turn} if turn else {}))
        with self.lock:
            self.got[i] = (code, s)
            if len(self.got) < len(self.parts):
                return
        logs = [f"{log}.{k + 1}.part.log" for k in range(len(self.parts))]
        with open(log + ".log", "w") as out:
            for (w, t, _), l in zip(self.parts, logs):
                out.write(f"──── {' '.join(w)} {t}\n{text(l)}\n")
        bad = [k for k in range(len(logs)) if not judged(self.got[k][0], logs[k])[0]]
        why = judged(self.got[bad[0]][0], logs[bad[0]])[1] if bad else ""
        for k, l in enumerate(logs):  # nothing may be passed by because it was split
            begun = set(re.findall(r"^(\w+)  ", text(l), re.M))
            turn, took = self.parts[k][1], re.findall(r"^    PART (\S+): \d+ of \d+", text(l), re.M)
            if not bad and (self.parts[k][2] - begun or (turn and set(took) != {turn})):
                why = f"part {k + 1} has not run {' '.join(sorted(self.parts[k][2] - begun)) or 'its share ' + turn}"
        seen = {c for _, _, cs in self.parts for c in cs}
        why = why or (f"no part has {' '.join(sorted(self.cases - seen))}" if self.cases - seen else "")
        row("desk", self.name, BAD if why else OK, max(s for _, s in self.got.values()), why, log + ".log")


def step_stalwart(only=None):
    # Several share their objects: made one after the other, before they begin side by side
    for test, kind, flags in [(t, "plain", "-O2") for t in ("live", "model", "twins", "killed", "sends")] + [("live", "san", "-O1 -fsanitize=address,undefined -fno-omit-frame-pointer")]:
        run(["make", "-s", f"-j{JOBS}", "-f", "tests/stalwart/live.mk", f"T={test}", f"O=build/live/{kind}", f"X={flags}"], f"{LOG}/stalwart/objects-{test}-{kind}.log", 900)
    jobs = []
    for more, server in servers("stalwart"):
        for name, run_, limit, san in (("engine", "quick", 1200, {}), ("model", "model", 1200, {}), ("twins", "twins", 1200, {}), ("killed", "killed", 1800, {}), ("sends", "sends", 1800, {}),
                                       ("engine san", "quick", 1800, {"SAN": "1"}), ("20 000 letters", "big", 1800, {})):
            if not only or name + more in only:
                jobs.append(("stalwart", name + more, ["tests/stalwart/run.sh", run_], limit, san | server))
    pool([(lambda s, n, c, l, e: check(s, n, c, l, env=e), *j) for j in jobs], 8)


# ── Hostile input ────────────────────────────────────────────────
def step_fuzz(only=None):
    """Every fuzzer builds, and from the examples in tests/fuzz it reaches as many places of the program as before (least.txt); then it looks for new ones for some seconds"""
    least = {n: int(v) for n, v in (line.split()[:2] for line in open(f"{T}/tests/fuzz/least.txt") if line.strip() and not line.startswith("#"))}
    there = {n.lower(): k for k in ("letter", "net") for n in re.findall(r"defined\(?\s*FUZZ_(\w+)|ifdef FUZZ_(\w+)", open(f"{T}/tests/{k}/fuzz.c").read()) for n in n if n} | {"pgp": "letter"}
    for n in sorted(set(least) - set(there)):
        row("fuzz", n, BAD, 0, "least.txt names it, no fuzz.c has it")
    env = {"B": f"{T}/build/fuzzing", "PATH": f"{TOOLS}/clang/bin:" + os.environ["PATH"], "LEN": "60000", "EACH": "120"}

    def one(name, kind):
        log, script = f"{LOG}/fuzz/{name}.log", ["sh", f"tests/{kind}/fuzz.sh", name]
        code, s = run([*script, "0"], log, 1800, env=env)
        if code:
            return row("fuzz", name, BAD, s, "does not build: " + reason(log), log)
        seed, found = f"{LOG}/fuzz/{name}.examples", f"{LOG}/fuzz/{name}.found"
        os.makedirs(seed); os.makedirs(found)
        if name not in least or subprocess.run(["tar", "-xJf", f"{T}/tests/fuzz/{name}.txz", "-C", seed]).returncode:
            return row("fuzz", name, BAD, s, "no examples to begin with: tests/fuzz/keep.sh " + name, log)
        code, s = run([*script, os.environ.get("FUZZ_SECONDS", "10")], log, 900 + int(os.environ.get("FUZZ_SECONDS", "10")), env=env | {"DIR": found, "CORPUS": seed})
        shutil.rmtree(seed); shutil.rmtree(found)
        m = re.search(r"INITED\s+cov: (\d+)", text(log))
        reached = int(m[1]) if m else 0
        if code:
            return row("fuzz", name, BAD, s, "broken by an input (build/fuzzing/fuzz/crash_*): " + reason(log), log)
        few = reached < least[name] * .9
        row("fuzz", name, BAD if few else OK, s, f"its examples reach {reached} places, it was {least[name]}" if few else "", log)

    jobs = [(n, k) for n, k in sorted(there.items()) if not only or n in only]
    pool([(one, *j) for j in jobs], min(PAR, 2))


def step_crypto():
    """All of Project Wycheproof, and random cases with the answers of OpenSSL; then letters locked and signed to and fro with other programs"""
    check("crypto", "Wycheproof and OpenSSL", ["sh", "tests/crypto/check.sh"], 1800, good=lambda t: len(re.findall(r"^\d{5,} vectors, 0 wrong$", t, re.M)) == 2, env={"B": f"{T}/build/crypto-check"})
    # Large suites that need the network or half an hour are run by hand: tests/net/bogo.py, tests/pgp/interop-suite.py
    for name, script, n in (("OpenPGP with GnuPG, Sequoia and rPGP", "interop", 194), ("SMIME with OpenSSL, GnuPG, NSS and Bouncy Castle", "interop-smime", 513)): # the scripts have these numbers too
        check("crypto", name, ["bash", f"tests/pgp/{script}.sh", f"{T}/build/{script}"], 1800, good=lambda t, n=n: f"\n{n} good, 0 bad\n" in "\n" + t)


# ── The whole program in a world of ours ─────────────────────────
def step_sim():
    """tests/sim: is it the same twice, does it know itself, and then as many fresh seeds as fit into SIM_SECONDS, but SIM_SEEDS at least.
    The first one is the day, so that every day tries others and a red one can be repeated: tests/gate/run.sh in build/sim/sim/sim SEED"""
    sim, first = "build/sim/sim/sim", int(os.environ.get("SIM_FROM") or time.strftime("%Y%m%d000000"))
    if not check("sim", "build", ["make", "-s", f"-j{JOBS}", "-f", "tests/sim/sim.mk"], 1800):
        return
    check("sim", "the same twice", [sim, "again", str(first), "20"], 600, good=lambda t: "20 of 20 seeds gave the same log twice" in t)
    check("sim", "itself", [sim, "self"], 300, good=lambda t: re.search(r"^self: \d+ good, 0 bad$", t, re.M))
    check("sim", "seeds that found something", [sim, "list", "6"], 600, good=lambda t: "all of them went well" in t)
    print(f"         the seed of the day: {first}", flush=True)
    seconds, least = os.environ.get("SIM_SECONDS", "180"), os.environ.get("SIM_SEEDS", "5000")
    for what in ("SIM_ENCRYPT", "SIM_FILES", "SIM_MOVES", "SIM_BUSY", "SIM_CHOICES"):  # runs that are led to where open words could stay on the server, to files, and to letters that go into another account: the ordinary ones come there rarely, or never
        check("sim", "fresh seeds, " + what, [sim, "for", "40", str(first), "6", "1000"], 1300, good=lambda t: re.search(r"^[1-9]\d* seeds in ", t, re.M), env={what: "1"})
    check("sim", "fresh seeds", [sim, "for", seconds, str(first), "6", least], int(seconds) + int(least), good=lambda t: re.search(r"^[1-9]\d* seeds in ", t, re.M))


# ── What the program does to the machine ─────────────────────────
def step_traces():
    """A session with the demo: where it writes, whom it calls, what it starts"""
    p = program()
    if not os.path.exists(p):
        return row("traces", "", SKIP, 0, "there is no program")
    log = f"{LOG}/traces/strace.log"
    os.makedirs(os.path.dirname(log), exist_ok=True)
    code, s = run(["strace", "-f", "-qq", "-s", "300", "-o", log, "-e", "trace=openat,open,creat,mkdir,mkdirat,unlink,unlinkat,rename,renameat,renameat2,link,linkat,symlink,symlinkat,chmod,fchmodat,truncate,connect,bind,sendto,execve",
                   p, "--demo", "--headless", "tests/gate/tour.txt"], f"{LOG}/traces/run.log", 300)
    row("traces", "the tour runs", OK if code == 0 else BAD, s, "" if code == 0 else reason(f"{LOG}/traces/run.log"), log)
    ours = re.compile(r"^(/tmp/fosta-|/dev/(null|shm/)|/proc/self/)")
    wrong, net, started = [], [], []
    cut = {}  # a call of one thread that another one's stands in the middle of: put together again, to know how it ended
    for line in open(log, errors="replace"):
        who = line.split(" ", 1)[0]
        if line.rstrip().endswith("<unfinished ...>"):
            if "???(" not in line:  # a thread that was gone, with the program, before strace could look what it wanted
                cut[who] = line.rstrip().removesuffix("<unfinished ...>")
            continue
        m = re.match(r"\d+\s+<\.\.\. \w+ resumed>(.*)", line)
        if m:
            line = cut.pop(who, "") + m[1]
        m = re.match(r"\d+\s+(\w+)\((.*)", line)
        if not m:
            continue
        call, rest = m[1], m[2]
        paths = re.findall(r'"([^"]*)"', rest)
        if re.search(r" = -1 E(EXIST|NOENT|ACCES|PERM|ROFS)", rest) and call != "connect":
            continue  # nothing happened
        if call in ("openat", "open") and not re.search(r"O_WRONLY|O_RDWR|O_CREAT|O_TRUNC", rest):
            continue
        if call == "connect" or call == "sendto" or call == "bind":
            if "AF_INET" in rest and not re.search(r'inet_addr\("127\.|"::1"', rest):
                net.append(line.strip())
        elif call == "execve":
            if '"/proc/self/exe", ["fosta-box", "--box"' not in line and "resumed>" not in line:  # its own boxes (docs/sandbox.md)
                started.append(line.strip())
        elif any(q.startswith("/") and not ours.match(q) for q in paths):
            wrong.append(line.strip())
    for line in cut.values():  # never came back: how it would have ended nobody knows, so it is shown
        if not re.search(r"\b(openat|open)\(", line) or re.search(r"O_WRONLY|O_RDWR|O_CREAT|O_TRUNC", line):
            wrong.append(line.strip())
    row("traces", "writes only in its own directories", BAD if wrong else OK, 0, wrong[0][:180] if wrong else "", log)
    row("traces", "calls nobody", BAD if net else OK, 0, net[0][:180] if net else "", log)
    row("traces", "starts nothing", BAD if len(started) > 1 else OK, 0, started[1][:180] if len(started) > 1 else "", log)
    made = set(re.findall(r'mkdir(?:at)?\((?:AT_FDCWD, )?"(/tmp/fosta-headless-[A-Za-z0-9]+)"', text(log)))
    row("traces", "leaves nothing behind", BAD if any(os.path.exists(d) for d in made) else OK, 0, "still there: " + " ".join(d for d in made if os.path.exists(d)), log)


def step_valgrind():
    p = program()
    if not os.path.exists(p):
        return row("valgrind", "", SKIP, 0, "there is no program")
    so = f"{G}/unlocked.so"
    if run(["gcc", "-std=gnu23", "-shared", "-fPIC", "-O2", "-Wall", "-Werror", "-o", so, f"{T}/tests/gate/unlocked.c"], f"{LOG}/valgrind/unlocked.log")[0]:
        return row("valgrind", "tour", BAD, 0, "tests/gate/unlocked.c does not build", f"{LOG}/valgrind/unlocked.log")
    check("valgrind", "tour", ["env", f"LD_PRELOAD={so}", f"BOX_PROGRAM={os.path.realpath(p)}", "valgrind", "-q", "--error-exitcode=9", "--leak-check=full", "--errors-for-leak-kinds=definite", "--num-callers=16", p, "--demo", "--headless", "tests/gate/tour.txt", "--size", "900x700"], 1800)


# ── Reading without running ──────────────────────────────────────
def static(tool, cmd, parse, files, slow=1200):
    """One file at a time; what was read before and has not changed (with its headers) is not read again"""
    keep = f"{G}/static/{tool}"
    os.makedirs(keep, exist_ok=True)
    silenced = []
    for line in open(f"{T}/tests/gate/silenced.txt"):
        if line.strip() and not line.startswith("#"):
            part = line.rstrip("\n").split("\t")
            if len(part) != 3:
                sys.exit(f"silenced.txt: rule, place and reason, with tabs between them: {line}")
            silenced.append((re.compile(part[0]), re.compile(part[1])))
    config = hashlib.sha256((" ".join(cmd("X")) + tool).encode()).hexdigest()
    t0, found = time.time(), []

    def one(f):
        text_ = subprocess.run(["gcc", "-std=gnu23", "-E", "-P", "-Isrc", f], cwd=T, capture_output=True).stdout
        key = hashlib.sha256(text_ + open(f"{T}/{f}", "rb").read() + config.encode()).hexdigest()
        at = f"{keep}/{f.replace('/', '_')}.{key[:16]}"
        if not os.path.exists(at):
            for old in glob.glob(f"{keep}/{f.replace('/', '_')}.*"):
                os.remove(old)
            code, _ = run(cmd(f), at + ".new", slow)
            if code == 124:
                open(at + ".new", "a").write(f"\n{f}:1:1: warning: {tool} was not done after {slow} s [gate-too-slow]\n")
            os.replace(at + ".new", at)
        found.extend(parse(text(at)))

    pool([(one, f) for f in files], PAR)
    left, quiet = [], 0
    for place, rule, said in sorted(set(found)):
        if any(r.fullmatch(rule) and w.search(f"{place}: {said}") for r, w in silenced):
            quiet += 1
        else:
            left.append(f"{place}: {said} [{rule}]")
    log = f"{LOG}/static/{tool}.log"
    os.makedirs(os.path.dirname(log), exist_ok=True)
    open(log, "w").write("\n".join(left) + f"\n{len(left)} findings, {quiet} silenced\n")
    row("static", tool, BAD if left else OK, time.time() - t0, f"{len(left)}: {left[0]}" if left else "", log)


def warnings(s):
    s = s.replace(T + "/", "")  # clang-tidy names the file itself by its whole path, only its headers as they were included
    return [(f"{m[1]}:{m[2]}", m[4], m[3]) for m in re.finditer(r"^(src/[^:\s]+):(\d+):\d+: (?:warning|error|style|performance|portability): (.*?) \[(?:CWE-\d+\] \[)?([^\]]+)\]$", s, re.M)]


def step_static():
    files = sorted(os.path.relpath(f, T) for f in glob.glob(f"{T}/src/*/*.c"))
    flags = "-std=gnu23 -Isrc".split()
    static("clang-tidy", lambda f: [f"{TOOLS}/clang-tools/bin/clang-tidy", "--quiet", "--checks=-*," + ",".join(TIDY), f, "--"] + flags, warnings, files)
    static("cppcheck", lambda f: [f"{TOOLS}/cppcheck/bin/cppcheck", "-q", "--std=c23", "--enable=warning,portability", "--inline-suppr", "--check-level=normal", "-Isrc", "--template={file}:{line}:{column}: warning: {message} [{id}]", f], warnings, files)
    static("gcc -fanalyzer", lambda f: ["gcc", "-O1", "-fanalyzer", "-fdiagnostics-plain-output", "-c", "-o", "/dev/null", f] + flags, warnings, files, 900)


TIDY = ["bugprone-*", "clang-analyzer-*", "cert-err34-c", "cert-flp30-c", "misc-redundant-expression", "performance-no-int-to-ptr", "-bugprone-easily-swappable-parameters", "-bugprone-narrowing-conversions",
        "-bugprone-implicit-widening-of-multiplication-result", "-bugprone-assignment-in-if-condition", "-bugprone-reserved-identifier", "-bugprone-macro-parentheses", "-bugprone-multi-level-implicit-pointer-conversion",
        "-bugprone-switch-missing-default-case", "-bugprone-unsafe-functions", "-bugprone-branch-clone", "-bugprone-signal-handler", "-clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling", "-clang-analyzer-security.insecureAPI.strcpy"]


# ── The package ──────────────────────────────────────────────────
LEFT = []  # directories in /tmp


def step_package():
    at = tempfile.mkdtemp(prefix="fosta-package-", dir="/tmp")
    LEFT.append(at)  # goes away after the red ones have had their second try: that needs it too
    subprocess.run(["rsync", "-rlp", "--exclude=__pycache__", "--exclude=/build", "./", at + "/"], cwd=T, check=True)
    real = {"HOME": os.path.expanduser("~")}
    inst = f'make -s -j{JOBS} -C' + ' "$1" install DESTDIR="$1/dest" PREFIX=/usr && cd "$1/dest/usr" && ID=$(basename share/applications/*.desktop .desktop) && ./bin/fosta --version && grep -q "=/usr/bin/fosta" share/dbus-1/services/$ID.service && ls share/man/man1/fosta.1 share/licenses/fosta/{LICENSE,NOTICE} share/metainfo/$ID.metainfo.xml && [ $(ls share/icons/hicolor/*/apps/* | wc -l) = 10 ] && ! grep -rl "$1" .; r=$?; rm -rf "$1/dest" "$1/build"; exit $r'
    check("package", "make install", ["bash", "-c", inst, "install", at], 2400)
    check("package", "nix build", ["nix", "build", "--no-link", "--print-out-paths", "-L", "--cores", str(JOBS), "-j1", f"path:{at}"], 3000, env=real)
    check("package", "nix flake check", ["nix", "flake", "check", "-L", "--cores", str(JOBS), "-j1", f"path:{at}"], 3600, env=real)


# ── Pictures ─────────────────────────────────────────────────────
def step_golden(looks=(("dark", 1),), only=None):
    import golden
    p = program()
    if not os.path.exists(p):
        return row("golden", "", SKIP, 0, "there is no program")
    golden.compare(sys.modules[__name__], p, looks, only)


def step_golden_all(only=None):
    step_golden((("dark", 1), ("light", 1), ("dark", 2), ("light", 2)), only)


QUICK = [("build", step_build), ("source", step_source), ("binary", step_binary), ("unit", step_unit), ("app", step_app), ("traces", step_traces), ("golden", step_golden)]
FULL = [("build", step_build), ("source", step_source), ("binary", step_binary), ("unit", step_unit), ("app", step_app), ("traces", step_traces), ("golden", step_golden_all),
        ("build-san", step_build_san), ("unit-san", step_unit_san), ("app-san", step_app_san), ("release", step_release), ("build-clang", step_build_clang), ("unit-clang", step_unit_clang),
        ("valgrind", step_valgrind), ("static", step_static), ("crypto", step_crypto), ("fuzz", step_fuzz), ("sim", step_sim), ("stalwart", step_stalwart), ("desk", step_desk), ("package", step_package)]


# What goes side by side in a full run. First what the others need; then what keeps the processor busy; and the live tests by themselves: they
# mostly wait, and a machine that is busy would make them late
TOGETHER = [["build"], ["source", "binary", "build-san", "build-clang", "sim"],  # sim: six processors for minutes, so not beside what measures time
            ["package", "unit", "app", "traces", "golden", "unit-san", "app-san", "release", "unit-clang", "valgrind", "static", "crypto", "fuzz"], ["stalwart", "desk"]]
CROWD = ("stalwart", "desk")  # these do not count for ROOM

# ── The book: what is red, since when, whose ─────────────────────
def area(name):
    for line in open(f"{HERE}/areas.txt"):
        if line.strip() and not line.startswith("#"):
            p, who = line.split()
            if re.search(p, name):
                return who
    return "?"


def book(kind, start, seconds):
    at = f"{G}/state.json"
    state = json.load(open(at)) if os.path.exists(at) else {"red": {}, "runs": [], "greens": 0}
    when = time.strftime("%d %b %H:%M", time.localtime(start))
    bad = {r["check"]: r for r in rows if r["state"] == BAD}
    new = [c for c in bad if c not in state["red"]]
    healed = [r["check"] for r in rows if r["state"] == OK and r["check"] in state["red"]]
    gone = [c for c in state["red"] if kind == "full" and c not in {r["check"] for r in rows}]
    for c in healed + gone:
        del state["red"][c]
    for c, r in bad.items():
        state["red"].setdefault(c, {"since": when})
        state["red"][c]["why"] = r["why"]
    skipped = [r["check"] for r in rows if r["state"] == SKIP]
    state["alone"] = {r["check"]: r["why"] for r in rows if r["state"] == ALONE}
    tested = json.load(open(f"{LOG}/tested.json"))
    state["runs"].append({"when": when, "kind": kind, "minutes": round(seconds / 60, 1), "ok": sum(r["state"] == OK for r in rows), "bad": len(bad), "skipped": skipped, "new": new, "healed": healed,
                          "alone": sorted(state["alone"]), "sources": tested["sources"], "tests": tested["tests"], "program": tested.get("program gcc", "")})
    state["runs"] = state["runs"][-40:]
    if kind == "full":
        state["greens"] = 0 if bad or skipped or state["alone"] else state["greens"] + 1
    json.dump(state, open(at + ".new", "w"), indent=1)
    os.replace(at + ".new", at)
    return state, new, healed


def write_page(state):
    esc = lambda s: s.replace("|", "\\|").replace("<", "&lt;")
    out = ["# The gate", "",
           "`tests/gate/run.sh quick` and `full` (what they do: the head of that file); logs in build/gate/last, pictures that differ in",
           "build/gate/sheets/index.html. Written by the gate, do not edit. Three full runs in a row without red are the goal: "
           f"{state['greens']} so far.", "", "## Red now", ""]
    if state["red"]:
        out += ["| Check | Since | Part | What it says |", "|---|---|---|---|"]
        for c, r in sorted(state["red"].items(), key=lambda x: x[0]):
            out.append(f"| {c} | {r['since']} | {area(c + ' ' + r['why'])} | {esc(r['why'][:170])} |")
    else:
        out.append("Nothing.")
    if state.get("alone"):
        out += ["", "## Red among the others, green alone", "", "Neither red nor green: somebody has to look why.", "", "| Check | Whose | What it said |", "|---|---|---|"]
        out += [f"| {c} | {area(c + ' ' + w)} | {esc(w[:230])} |" for c, w in sorted(state["alone"].items())]
    out += ["", "## The last runs", "", "| When | Which | Minutes | Green | Red | Green only alone | Newly red | Healed | Sources |", "|---|---|---|---|---|---|---|---|---|"]
    short = lambda list_: ", ".join(list_[:8]) + (f" and {len(list_) - 8} more" if len(list_) > 8 else "") or "-"
    for r in reversed(state["runs"][-16:]):
        out.append(f"| {r['when']} | {r['kind']} | {r['minutes']} | {r['ok']} | {r['bad']}{' (' + str(len(r['skipped'])) + ' skipped)' if r['skipped'] else ''} | {len(r.get('alone', []))} | {short(r['new'])} | {short(r['healed'])} | {r.get('sources', '-')[:16]} |")
    open(f"{G}/page.md", "w").write("\n".join(out) + "\n")


THERE = ("unit", "unit-san", "app", "app-san", "desk", "stalwart", "fuzz")  # whose checks are found by looking for files: one that is gone would go unnoticed


def gone(step):
    if step not in THERE:
        return
    have = {r["check"] for r in rows}
    skipped = f"{step}:1.x" in {r["check"] for r in rows if r["state"] == SKIP}
    for name in open(f"{HERE}/there.txt").read().split("\n"):
        if name.startswith(step + ":") and name not in have and not (skipped and name.endswith(" 1.x")):
            row(step, name[len(step) + 1:], BAD, 0, "is gone. If that is meant, take it out of tests/gate/there.txt")


def note_new():
    """What has come is written down by a recorded run, so that it is missed when it goes"""
    old = [n for n in open(f"{HERE}/there.txt").read().split("\n") if n]
    new = {r["check"] for r in rows if r["check"].split(":")[0] in THERE and ":" in r["check"] and r["state"] == OK} - set(old)
    if new:
        open(f"{HERE}/there.txt", "w").write("\n".join(sorted(set(old) | new)) + "\n")


def main():
    global LOG
    signal.signal(signal.SIGTERM, end_all)
    signal.signal(signal.SIGINT, end_all)
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    record, go_on = "--record" in sys.argv, "--go-on" in sys.argv
    stay = go_on or "--same-tree" in sys.argv
    if not args or args[0] == "list":
        print("quick:", " ".join(n for n, _ in QUICK), "\nfull: ", " ".join(n for n, _ in FULL))
        return 0 if args else 2
    if args[0] == "same":  # is this program what was tested? is this tree?
        was = json.load(open(f"{G}/last/tested.json"))
        now, mine = digest(ROOT), args[1] if len(args) > 1 else f"{ROOT}/build/fosta"
        print(f"the sources of the tree {'ARE' if now == was['sources'] else 'are NOT'} those of the last run: {now[:16]}, tested: {was['sources'][:16]}")
        same = [k for k, v in was.items() if k.startswith("program ") and v == essence(mine)]
        print(f"{mine} {'IS what was tested (' + ', '.join(same) + ')' if same else 'is NOT what was tested'}: {essence(mine)[:16]}")
        return 0 if same and now == was["sources"] else 1
    if args[0] == "in":  # any command in the gate's surroundings, to see what it saw
        home = tempfile.mkdtemp(prefix="fosta-gate-", dir="/tmp")
        try:
            return subprocess.run(sys.argv[2:], cwd=T, env=environment(home)).returncode
        finally:
            shutil.rmtree(home, ignore_errors=True)
    lock = open(f"{G}/lock", "w")
    fcntl.flock(lock, fcntl.LOCK_EX)
    if args[0] in ("mutants", "flaky"):
        import flaky, mutate
        return {"mutants": mutate, "flaky": flaky}[args[0]].main(args[1:])
    finished = set()
    if go_on:  # the same copy, the same logs; a step that came to its end is not run again, nor a green check of the others
        LOG = os.path.realpath(f"{G}/last")
        old = [json.loads(line) for line in open(f"{LOG}/progress.jsonl") if line.endswith("}\n")]
        os.replace(f"{LOG}/progress.jsonl", f"{LOG}/progress.before")
        finished = {r["step"] for r in old if "step" in r}
        DONE.update({r["check"]: r for r in old if r.get("state") == OK})
    else:
        LOG = f"{G}/runs/{time.strftime('%m%d-%H%M%S')}"
        os.makedirs(LOG)
    if os.path.lexists(f"{G}/last"):
        os.remove(f"{G}/last")
    os.symlink(LOG, f"{G}/last")
    for old in sorted(glob.glob(f"{G}/runs/*"))[:-12]:
        shutil.rmtree(old, ignore_errors=True)
    start = time.time()
    if not stay:
        if args[0] == "full":  # nothing of an earlier run gets into this one: every variant from nothing
            shutil.rmtree(f"{T}/build", ignore_errors=True)
        snapshot()
    everything = dict(FULL) | dict(QUICK) | {"golden-all": step_golden_all}
    parts = set()  # steps of which only some checks are asked for
    if args[0] in ("quick", "full"):
        steps = [(f, ()) for _, f in (QUICK if args[0] == "quick" else FULL)]
        step_names = [n for n, _ in (QUICK if args[0] == "quick" else FULL)]
    else:
        steps, wanted, step_names = [], {}, []
        for a in args:
            s, _, one = a.partition(":")
            if s not in everything:
                sys.exit(f"no step {s}; tests/gate/run.sh list")
            wanted.setdefault(s, []).extend([one] if one else [])
        for s, list_ in wanted.items():
            f = everything[s]
            if list_:
                parts.add(s)
            if list_ and s in ("unit", "app", "golden", "golden-all", "desk", "stalwart", "fuzz"):
                f = lambda f=f, l=list_: f(only=l)
            elif list_ and s == "unit-san":
                f = lambda l=list_: step_unit("san", "unit-san", l)
            elif list_ and s == "app-san":
                f = lambda l=list_: step_app("san", "app-san", l)
            elif list_ and s == "unit-clang":
                f = lambda l=list_: step_unit("clang", "unit-clang", l)
            steps.append((f, ()))
            step_names.append(s)
    watch_boxes()
    begun = {"sources": digest(), "tests": digest(parts=("tests",))}
    print(f"sources {begun['sources'][:16]}, tests {begun['tests'][:16]}", flush=True)
    todo = dict(zip(step_names, steps))
    groups = [[n for n in g if n in todo] for g in TOGETHER] if args[0] == "full" else [[n] for n in step_names]
    if sorted(n for g in groups for n in g) != sorted(step_names):
        sys.exit("a step of the list is not in TOGETHER, or twice")

    def step(n):
        OF.set(n)
        f, a = todo[n]
        f(*a)

    for group in groups:
        began, left = time.time(), [n for n in group if n not in finished]
        for n in group:
            for r in [r for r in (old if n in finished else []) if r.get("of") == n]:
                OF.set(n)
                row(*r["check"].partition(":")[::2], r["state"], r["s"], r["why"], r["log"])
        pool([(step, n) for n in left], max(1, len(left)))
        if "build" in left:  # it may have waited for a change to be finished, and copied again
            begun = {"sources": digest(), "tests": digest(parts=("tests",))}
        for n in left:  # now that every row of the group has its name
            OF.set(n)
            if n in ("unit", "app", "traces", "golden", "golden-all", "unit-san", "app-san", "release", "unit-clang", "stalwart", "desk", "package"):
                fallen(n, began)
            if n not in parts:
                gone(n)
        with ONE, open(f"{LOG}/progress.jsonl", "a") as out:  # these are through
            out.writelines(json.dumps({"step": n}) + "\n" for n in group)
        print(f"         {' '.join(group)}: {(time.time() - began) / 60:.1f} minutes", flush=True)
    OF.set("")
    began = time.time()
    once_more_alone()
    for d in LEFT:
        shutil.rmtree(d, ignore_errors=True)
    if any("alone" in r for r in rows):
        fallen("alone", began)
    tested = stamp()
    json.dump(tested, open(f"{LOG}/tested.json", "w"), indent=1)
    if (tested["sources"], tested["tests"]) != (begun["sources"], begun["tests"]):
        row("source", "the copy stayed as it was", BAD, 0, "something wrote into the sources or the tests while they were tested")
    took = time.time() - start
    json.dump(rows, open(f"{LOG}/rows.json", "w"), indent=1)
    bad = [r for r in rows if r["state"] == BAD]
    alone = [r for r in rows if r["state"] == ALONE]
    print(f"\n{sum(r['state'] == OK for r in rows)} green, {len(bad)} red, {len(alone)} red and then green alone, {sum(r['state'] == SKIP for r in rows)} skipped, {took / 60:.1f} minutes")
    for r in bad + alone:
        print(f"  {r['check']}: {r['why']}")
    print(f"tested: sources {tested['sources'][:16]}, tests {tested['tests'][:16]}, program {tested.get('program gcc', '-')[:16]}  (tests/gate/run.sh same PROGRAM)")
    if record:
        note_new()
        state, new, healed = book(args[0] if args[0] in ("quick", "full") else "part", start, took)
        write_page(state)
        print("NEW RED:", " ".join(new) or "-", "\nHEALED:", " ".join(healed) or "-", "\nfull and green in a row:", state["greens"])
    return 1 if bad or alone else 0


if __name__ == "__main__":
    sys.exit(main())
