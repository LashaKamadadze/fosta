"""Start-up, memory and rest of the program as it ships, in a headless sway of its own with a D-Bus of its own.

    python3 perf_start.py FOSTA [runs]        needs sway and dbus-daemon in PATH; perf.sh sees to that

first ever: program and fonts thrown out of the page cache, and no font index; cold: the same with the index, as after a boot;
no index: files cached, but no index; warm: everything there.
Times go from before the process exists to the frame's commit, as the program logs it.
"""
import glob, os, re, shutil, subprocess, sys, tempfile, time

exe, runs = os.path.abspath(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 9
work = tempfile.mkdtemp(prefix="fosta-perf-")
env = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "LC_ALL", "TZ", "LOCALE_ARCHIVE")}
run = os.path.join(work, "run")
os.mkdir(run, 0o700)
env.update(XDG_RUNTIME_DIR=run, HOME=work, XDG_CONFIG_HOME=work + "/config", XDG_CACHE_HOME=work + "/cache", XDG_DATA_HOME=work + "/data", FOSTA_LOG="1",
           DBUS_SYSTEM_BUS_ADDRESS="unix:path=/nonexistent", WLR_BACKENDS="headless", WLR_LIBINPUT_NO_DEVICES="1", WLR_RENDERER="pixman", LIBSEAT_BACKEND="noop")
children = []


def forget(path):  # out of the page cache, as far as nobody else has it mapped
    try:
        fd = os.open(path, os.O_RDONLY)
        os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
        os.close(fd)
    except OSError:
        pass


def start():
    log = open(os.path.join(work, "log"), "w+")
    t = time.clock_gettime(time.CLOCK_MONOTONIC)
    p = subprocess.Popen([exe, "--demo"], env=env, stdout=log, stderr=subprocess.STDOUT)
    children.append(p)
    at = {}
    while time.clock_gettime(time.CLOCK_MONOTONIC) - t < 10:
        text = open(log.name).read()
        for line in text.splitlines():
            m = re.match(r"fosta (\d+\.\d+) (fonts|mail|ready to draw|first frame) after", line)
            if m: at.setdefault(m[2], (float(m[1]) - t) * 1e3)
        if "first frame" in at: return p, at
        if p.poll() is not None: break
        time.sleep(0.01)
    sys.exit("it did not start:\n" + open(log.name).read())


def stop(p):
    p.terminate()
    p.wait(10)


def smaps(p):
    kinds = {"heap and data": 0, "window buffers": 0, "of files": 0}
    total, name = {}, ""
    for line in open(f"/proc/{p.pid}/smaps"):
        if re.match(r"[0-9a-f]+-[0-9a-f]+ ", line):
            f = line.split(None, 5)
            name = f[5].strip() if len(f) > 5 else ""
        else:
            key, value = line.split(":")
            if value.strip().endswith("kB"): total[(name, key)] = total.get((name, key), 0) + int(value.split()[0])
    for (name, key), kb in total.items():
        window = name.startswith("/memfd:") or "/shm/" in name
        if key == "Rss" and window: kinds["window buffers"] += kb
        elif key == "Private_Dirty" and not window: kinds["heap and data"] += kb
        elif key == "Private_Clean" and not window: kinds["of files"] += kb
    return kinds


def switches(p):  # times that any thread went to sleep: each needs a wake-up
    n = cpu = 0
    for t in glob.glob(f"/proc/{p.pid}/task/*"):
        n += int(re.search(r"^voluntary_ctxt_switches:\s*(\d+)", open(t + "/status").read(), re.M)[1])
        f = open(t + "/stat").read().rsplit(")", 1)[1].split()
        cpu += int(f[11]) + int(f[12])
    return n, cpu


def med(v): return sorted(v)[len(v) // 2]


try:
    conf = os.path.join(work, "sway.conf")
    open(conf, "w").write("output * mode --custom 3072x1920@120Hz scale 2\ndefault_border none\nxwayland disable\n")
    bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], env=env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    children.append(bus)
    env["DBUS_SESSION_BUS_ADDRESS"] = bus.stdout.readline().strip()
    children.append(subprocess.Popen(["sway", "-c", conf], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    for _ in range(200):
        found = [f for f in os.listdir(run) if re.fullmatch(r"wayland-\d+", f)]
        if found: break
        time.sleep(0.05)
    else: sys.exit("sway did not start")
    env["WAYLAND_DISPLAY"] = found[0]
    time.sleep(1)
    files = subprocess.run(["fc-list", ":", "file"], capture_output=True, text=True).stdout.replace(": ", "").split("\n")
    print("time to the first frame, ms (window 1536x960 at scale 2)")
    print(f"{'':12}{'median':>8}{'best':>8}{'worst':>8}    of the median run: fonts, mail, ready, first frame")
    for kind in ("first ever", "no index", "cold", "warm"):
        got = []
        for i in range(runs + (kind == "warm")):
            if kind in ("first ever", "no index"): shutil.rmtree(work + "/cache", ignore_errors=True)
            if kind in ("first ever", "cold"):
                for f in set(files) | {exe}: forget(f)
            p, at = start()
            time.sleep(0.3)
            stop(p)
            if kind != "warm" or i: got.append(at)
            time.sleep(0.1)
        got.sort(key=lambda a: a["first frame"])
        mid = got[len(got) // 2]
        print(f"{kind:12}{mid['first frame']:8.0f}{got[0]['first frame']:8.0f}{got[-1]['first frame']:8.0f}    " + ", ".join(f"{mid.get(k, 0):.0f}" for k in ("fonts", "mail", "ready to draw", "first frame")))
    p, _ = start()
    time.sleep(3)
    early = smaps(p)
    time.sleep(65)  # the last spare buffer goes after a minute
    late = smaps(p)
    print("\nmemory, MB                     " + "".join(f"{k:>16}" for k in early))
    for when, k in (("3 s after the start", early), ("at rest", late)): print(f"{when:30} " + "".join(f"{v / 1024:16.1f}" for v in k.values()))
    a, t = switches(p), time.time()
    time.sleep(15)
    b = switches(p)
    print(f"\nat rest for {time.time() - t:.0f} s: {b[0] - a[0]} wake-ups, {(b[1] - a[1]) * 10} ms of processor time, {len(os.listdir(f'/proc/{p.pid}/task'))} threads")
    stop(p)
finally:
    for c in reversed(children):
        if c.poll() is None: c.terminate()
    for c in children:
        try: c.wait(5)
        except subprocess.TimeoutExpired: c.kill()
    shutil.rmtree(work, ignore_errors=True)
