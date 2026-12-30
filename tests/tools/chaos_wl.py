"""The program when its compositor dies, stands still, or takes its screen away.

  nix shell nixpkgs#sway -c tests/stalwart/isolated.sh python3 tests/tools/chaos_wl.py PROGRAM WL_INPUT [part of a name ...]

(WL_INPUT is build/wl/wl_input, made by tests/tools/wl_session.sh.) A sway without a
screen, a home, a runtime directory and no session bus of its own for each case.
"""
import json, os, pathlib, re, shutil, signal, subprocess, sys, tempfile, time
program, hands = map(os.path.abspath, sys.argv[1:3])
only = sys.argv[3:]
here = pathlib.Path(__file__).resolve().parent
KEYS = dict(zip("qwertyuiop", range(16, 26))) | dict(zip("asdfghjkl", range(30, 39))) | dict(zip("zxcvbnm", range(44, 51))) | {" ": 57, "\t": 15, "\n": 28, "\x1b": 1}
bad = 0


class World:
    def __init__(self, name, args=(), account=True):
        self.name = name
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix="fosta-chaos-wl-"))
        run = self.dir / "run"
        run.mkdir(mode=0o700)
        for d in ("config", "data/fosta", "cache"):
            (self.dir / d).mkdir(parents=True)
        self.env = {"PATH": os.environ["PATH"], "HOME": str(self.dir), "XDG_RUNTIME_DIR": str(run), "XDG_CONFIG_HOME": str(self.dir / "config"), "XDG_DATA_HOME": str(self.dir / "data"),
                    "XDG_CACHE_HOME": str(self.dir / "cache"), "WLR_BACKENDS": "headless", "WLR_LIBINPUT_NO_DEVICES": "1", "WLR_RENDERER": "pixman", "LIBSEAT_BACKEND": "noop", "FOSTA_LOG": "1",
                    "FOSTA_DEBUG": "1", "ASAN_OPTIONS": "exitcode=99", "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1:exitcode=99", "XDG_DATA_DIRS": "/run/current-system/sw/share"}
        if account:
            (self.dir / "data/fosta/accounts.json").write_text(json.dumps({"next": 2, "accounts": [{"id": 1, "email": "a@localhost.example", "name": "Ana", "url": "https://127.0.0.1:9/jmap", "user": "a"}]}))
        (self.dir / "sway.conf").write_text("output HEADLESS-1 mode 1200x900\nfocus_follows_mouse no\ndefault_border none\n")
        self.sway = subprocess.Popen(["sway", "-c", str(self.dir / "sway.conf")], env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        for _ in range(200):
            s = [f for f in os.listdir(run) if re.fullmatch(r"wayland-\d+", f)]
            i = [f for f in os.listdir(run) if f.startswith("sway-ipc")]
            if s and i:
                break
            time.sleep(.05)
        self.env.update(WAYLAND_DISPLAY=s[0], SWAYSOCK=str(run / i[0]))
        self.input = subprocess.Popen([hands, str(here / "../data/keymap/us_ge.xkb")], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.input.stdout.readline()
        self.log = open(self.dir / "log", "w+")
        self.app = subprocess.Popen([program, *args], env=self.env, stdout=self.log, stderr=self.log)
        time.sleep(2.5)

    def hit(self, sig):  # sway is started by a wrapper: all of them
        os.killpg(self.sway.pid, sig)

    def do(self, line):
        self.input.stdin.write(line + "\n")
        self.input.stdout.readline()

    def type(self, text, pause=.03):
        for c in text:
            self.do(f"tap {KEYS[c]}")
            time.sleep(pause)

    def msg(self, *a):
        return subprocess.run(["swaymsg", *a], env=self.env, capture_output=True, text=True, timeout=10).stdout

    def letters(self):
        d = self.dir / "data/fosta/letters"
        return [f.name for f in d.iterdir() if "." not in f.name] if d.exists() else []

    def cpu(self):
        f = open(f"/proc/{self.app.pid}/stat").read().rsplit(")", 1)[1].split()
        return (int(f[11]) + int(f[12])) / os.sysconf("SC_CLK_TCK")

    def end(self, want=(0,), seconds=10):
        """Waits for the program; says what is wrong with how it ended"""
        global bad
        t = time.time()
        try:
            code = self.app.wait(seconds)
        except subprocess.TimeoutExpired:
            self.app.kill()
            code = "hangs"
        self.log.flush()
        text = (self.dir / "log").read_text(errors="replace")
        wrong = code not in want or "Sanitizer" in text or "runtime error" in text
        bad += wrong
        print(f"{'FAILED ' if wrong else 'ok     '} {self.name}: exit {code} after {time.time() - t:.1f} s; {text.strip().splitlines()[-1] if text.strip() else ''}", flush=True)
        if wrong:
            print("        " + "\n        ".join(text.splitlines()[-40:]))
        return text

    def close(self):
        for p in (self.app, self.input):
            if p.poll() is None:
                p.kill()
                p.wait()
        try:
            self.hit(signal.SIGKILL)
        except ProcessLookupError:
            pass
        self.sway.wait()
        shutil.rmtree(self.dir, ignore_errors=True)


def expect(ok, what):
    global bad
    bad += not ok
    print(f"{'ok     ' if ok else 'FAILED '} {what}", flush=True)


def write_letter(w):
    w.type("c")
    time.sleep(.8)
    w.type("\t\tthis letter was not finished")


def dies_soon():
    w = World("compositor killed 0.3 s after typing")
    write_letter(w)
    time.sleep(.3)
    w.hit(signal.SIGKILL)
    w.end((1,))
    expect(len(w.letters()) == 1, f"the letter that was being written is on the disk: {w.letters()}")
    w.close()


def dies_late():
    w = World("compositor killed 9 s after typing")
    write_letter(w)
    time.sleep(9)
    w.hit(signal.SIGKILL)
    w.end((1,))
    expect(len(w.letters()) == 1, f"the letter that was being written is on the disk: {w.letters()}")
    w.close()


def dies_demo():
    for i in range(6):
        w = World(f"compositor killed while the demo is used, {i}", ["--demo"], account=False)
        w.type("jjo j", .05)
        if i % 2:
            w.type("c", .05)
        time.sleep(i * .02)
        w.hit(signal.SIGKILL)
        w.end((1,))
        w.close()


def ends_well():
    w = World("compositor ends as asked", ["--demo"], account=False)
    w.msg("exit")
    w.end((1,))
    w.close()


def stands_still():
    w = World("compositor stands still for 6 s", ["--demo"], account=False)
    w.hit(signal.SIGSTOP)
    c = w.cpu()
    time.sleep(6)
    used = w.cpu() - c
    w.hit(signal.SIGCONT)
    w.type("jjj")
    expect(used < .5, f"no work while the compositor stands still: {used:.2f} s")
    expect(w.app.poll() is None, "still there")
    w.app.send_signal(signal.SIGTERM)
    w.end((0,))
    w.close()


def suspended():
    w = World("the program stopped for 8 s under use", ["--demo"], account=False)
    os.kill(w.app.pid, signal.SIGSTOP)
    for _ in range(40):
        w.type("jk", .01)
        w.do("at 300 300 1200 900")
        time.sleep(.2)
    os.kill(w.app.pid, signal.SIGCONT)
    time.sleep(1.5)
    expect(w.app.poll() is None, "still there")
    c = w.cpu()
    time.sleep(3)
    expect(w.cpu() - c < .3, f"at rest after it: {w.cpu() - c:.2f} s of work in 3 s")
    w.app.send_signal(signal.SIGTERM)
    w.end((0,))
    w.close()


def screens():
    w = World("the screen goes, comes back and changes its scale", ["--demo"], account=False)
    w.msg("create_output")
    time.sleep(.5)
    for a in (("output", "HEADLESS-1", "disable"), ("output", "HEADLESS-1", "enable"), ("output", "HEADLESS-1", "scale", "2"), ("output", "HEADLESS-1", "scale", "1.35"),
              ("output", "HEADLESS-1", "mode", "300x200"), ("output", "HEADLESS-1", "mode", "7000x4000"), ("output", "HEADLESS-2", "disable"), ("output", "HEADLESS-1", "transform", "90"),
              ("output", "HEADLESS-1", "scale", "1"), ("output", "HEADLESS-1", "transform", "normal"), ("fullscreen", "toggle"), ("fullscreen", "toggle"), ("floating", "toggle"), ("resize", "set", "1", "1"),
              ("resize", "set", "3000", "50"), ("move", "scratchpad"), ("scratchpad", "show")):
        w.msg(*a)
        w.type("j", .02)
        time.sleep(.25)
    for _ in range(30):
        w.msg("output", "HEADLESS-1", "scale", "1.5")
        w.msg("output", "HEADLESS-1", "scale", "1")
    time.sleep(1)
    expect(w.app.poll() is None, "still there")
    w.app.send_signal(signal.SIGTERM)
    w.end((0,))
    w.close()


def alone():
    w = World("no compositor from the start", ["--demo"], account=False)
    w.app.terminate()
    w.app.wait()
    e = dict(w.env, WAYLAND_DISPLAY="wayland-77")
    p = subprocess.run([program, "--demo"], env=e, capture_output=True, text=True, timeout=20)
    expect(p.returncode == 1 and "compositor" in p.stderr, f"says that there is no compositor: exit {p.returncode}, {p.stderr.strip().splitlines()[-1:]}")
    w.close()


for f in (dies_soon, dies_late, dies_demo, ends_well, stands_still, suspended, screens, alone):
    if not only or any(o in f.__name__ for o in only):
        f()
print(f"{bad} failed")
sys.exit(1 if bad else 0)
