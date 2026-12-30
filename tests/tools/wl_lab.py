"""What the tests with real compositors share: programs whose output is waited for, private environments, pictures."""
import os, queue, re, shutil, signal, subprocess, sys, tempfile, threading, time, zlib, struct

build = os.path.abspath(sys.argv[1])  # holds wl_demo and wl_input
here = os.path.dirname(os.path.abspath(__file__))
work = tempfile.mkdtemp(prefix="fosta-wl-")
failures = []
wrap = os.environ.get("WRAP", "").split()  # for example valgrind with its options


programs = []


class Program:
    """A child whose output lines can be waited for."""

    def __init__(self, args, env, name):
        self.name, self.lines, self.q = name, [], queue.Queue()
        programs.append(self)
        self.p = subprocess.Popen(args, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1, start_new_session=True)
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.p.stdout:
            self.lines.append(line.rstrip("\n"))
            self.q.put(line.rstrip("\n"))
        self.q.put(None)

    def send(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()

    def drain(self):
        got = []
        while not self.q.empty():
            line = self.q.get()
            if line is None:
                self.q.put(None)
                break
            got.append(line)
        return got

    def wait(self, pattern, seconds=60 if wrap else 8):
        end = time.time() + seconds
        seen = []
        while time.time() < end:
            try:
                line = self.q.get(timeout=max(end - time.time(), 0.01))
            except queue.Empty:
                break
            if line is None:
                self.q.put(None)
                break
            seen.append(line)
            if re.search(pattern, line):
                return line
        fail(f"{self.name}: no /{pattern}/ in {seen[-12:]}, before: {self.lines[-len(seen) - 6:len(self.lines) - len(seen)]}")
        return ""

    def ever(self, pattern, seconds=8):
        """Like wait, but the line may have come already."""
        end = time.time() + seconds
        while time.time() < end:
            if any(re.search(pattern, l) for l in list(self.lines)):
                return
            time.sleep(0.05)
        fail(f"{self.name}: never /{pattern}/, last: {self.lines[-8:]}")

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(5)
            except subprocess.TimeoutExpired:
                self.p.kill()
        try:
            os.killpg(self.p.pid, signal.SIGTERM)  # what a wrapper started and left behind
        except ProcessLookupError:
            pass
        return self.p.wait()


def fail(why):
    failures.append(why)
    print("  FAILED", why, flush=True)


def check(ok, why):
    if not ok:
        fail(why)


def base_env(name):
    env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "SWAYSOCK", "HYPRLAND_INSTANCE_SIGNATURE", "XDG_ACTIVATION_TOKEN", "DBUS_SESSION_BUS_ADDRESS")}
    run = os.path.join(work, name)
    os.makedirs(run, mode=0o700, exist_ok=True)
    env.update(XDG_RUNTIME_DIR=run, HOME=run, XDG_CONFIG_HOME=run, XDG_CACHE_HOME=run, XDG_DATA_HOME=run,
               WLR_BACKENDS="headless", WLR_LIBINPUT_NO_DEVICES="1", WLR_RENDERER="pixman", LIBSEAT_BACKEND="noop",
               ASAN_OPTIONS="abort_on_error=0:exitcode=99", UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1")
    return env


def wait_socket(env, seconds=15):
    end = time.time() + seconds
    while time.time() < end:
        for f in os.listdir(env["XDG_RUNTIME_DIR"]):
            if re.fullmatch(r"wayland-\d+", f):
                env["WAYLAND_DISPLAY"] = f
                return True
        time.sleep(0.05)
    fail("the compositor did not start")
    return False


def read_png(path):
    data = open(path, "rb").read()
    w, h, depth, kind = struct.unpack(">IIBB", data[16:26])
    at, idat = 8, b""
    while at < len(data):
        n, tag = struct.unpack(">I4s", data[at:at + 8])
        if tag == b"IDAT":
            idat += data[at + 8:at + 8 + n]
        at += 12 + n
    raw, bpp = zlib.decompress(idat), {2: 3, 6: 4}[kind]
    rows, prev = [], bytearray(w * bpp)
    for y in range(h):
        f, row = raw[y * (w * bpp + 1)], bytearray(raw[y * (w * bpp + 1) + 1:(y + 1) * (w * bpp + 1)])
        for i in range(len(row)):
            a = row[i - bpp] if i >= bpp else 0
            b, c = prev[i], prev[i - bpp] if i >= bpp else 0
            if f == 1: row[i] = (row[i] + a) & 255
            elif f == 2: row[i] = (row[i] + b) & 255
            elif f == 3: row[i] = (row[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(row)
        prev = row
    return w, h, lambda x, y: tuple(rows[y][x * bpp:x * bpp + 3])


def cpu(pid):
    f = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()
    return int(f[11]) + int(f[12])


def finish(demo):
    demo.send("quit")
    demo.wait(r"^bye$")
    time.sleep(0.2)
    code = demo.stop()
    if wrap:
        print("\n".join(l for l in demo.lines if l.startswith("==")))
    check(code == 0, f"demo ended with {code}: {demo.lines[-25:]}")


def run_all(tests):
    """tests: name and function, chosen by the arguments after the build directory."""
    chosen = sys.argv[2:] or list(tests)
    signal.signal(signal.SIGTERM, lambda *a: sys.exit("stopped"))  # so that the programs end with us
    try:
        for name in chosen:
            print(f"{name}:", flush=True)
            tests[name]()
    finally:
        for p in programs:
            p.stop()
        if failures or os.environ.get("KEEP"):
            print("pictures in", work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    print("FAILED: %d" % len(failures) if failures else "all good")
    sys.exit(bool(failures))
