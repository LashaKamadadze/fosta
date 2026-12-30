"""What a person sees and can do while the box does not answer: the boxes of a program that is started here are stopped
(SIGSTOP), and one goes on reading, leafing, answering and typing.
    frozen_box.py DRIVER FOLDER       DRIVER: tests/tools/frozen.sh prints one; pictures go to FOLDER"""
import os, signal, subprocess, sys, threading, time

driver, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)


class App:
    def __init__(self):
        env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS")}
        self.p = subprocess.Popen([driver, "--demo", "--headless", "-", "--size", "1280x800"], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)
        self.stopping = False
        threading.Thread(target=self.keep, daemon=True).start()
        self.do("wait 1200")

    def boxes(self):
        got = []
        for t in os.listdir(f"/proc/{self.p.pid}/task"):
            try: got += [int(x) for x in open(f"/proc/{self.p.pid}/task/{t}/children").read().split()]
            except OSError: pass
        def is_box(p):
            try: return open(f"/proc/{p}/cmdline").read().startswith("fosta-box")
            except OSError: return False
        return [p for p in got if is_box(p)]

    def signal(self, s):
        for p in self.boxes():
            try: os.kill(p, s)
            except OSError: pass

    def keep(self):
        while self.p.poll() is None:
            if self.stopping: self.signal(signal.SIGSTOP)
            time.sleep(.003)

    def stop(self): self.stopping = True; time.sleep(.1)
    def go(self): self.stopping = False; time.sleep(.02); self.signal(signal.SIGCONT)

    def tell(self, line):
        t = time.time()
        self.p.stdin.write(line + "\n"); self.p.stdin.flush()
        said = self.p.stdout.readline().strip()
        while said and not said.startswith(("ok", "bad")): said = self.p.stdout.readline().strip()
        return said, (time.time() - t) * 1000

    def do(self, *lines):
        for l in lines:
            said, ms = self.tell(l)
            flag = "" if said.startswith("ok") else "   <<< " + said
            if ms > 250 and not l.startswith("wait") or flag: print(f"    {l}: {ms:.0f} ms{flag}", flush=True)

    def shot(self, name): self.do(f"shot {out}/{name}.png")
    def end(self): self.go(); self.p.kill(); self.p.wait()


def reading():
    a = App()
    a.stop()
    t = time.time()
    a.do('click "Nino, me, The ხ problem"')
    for ms in (60, 300, 1000, 3000):
        while (time.time() - t) * 1000 < ms: a.do("wait 20")
        a.shot(f"read-{ms:05d}")
    a.do("key j", "wait 400", "check letter The labels", "key j", "wait 300", "key e", "wait 300", "check undo Archived", "key ctrl+z", "wait 200")
    a.shot("read-leafed")
    while time.time() - t < 14: a.do("wait 100")
    a.shot("read-given-up")
    a.go()
    a.do("wait 1500"); a.shot("read-goes-again")
    a.do("key k", "wait 1000"); a.shot("read-next")
    a.end()


def answering():
    a = App()
    a.do('click "Amélie, me, The labels, round three"', "wait 1000")
    a.stop()
    a.do("key r", "wait 100"); a.shot("answer-00100")
    a.do("type Hello Amelie", "wait 200"); a.shot("answer-typed")
    a.do("wait 3000"); a.shot("answer-03000")
    a.do("type  and goodbye", "wait 100")
    a.go()
    a.do("wait 1500"); a.shot("answer-goes-again")
    a.do("type .", "key ctrl+a", "wait 100"); a.shot("answer-all")
    a.end()


def pasting():
    a = App()
    page = f"{out}/page.html"
    open(page, "w").write("<h2>A list</h2><ul><li><b>one</b></li><li>two</li></ul><p>and <a href='https://a.example'>a link</a></p>")
    a.do("cmd compose", "wait 400", 'click "Letter" text', "type Before. ")
    a.stop()
    a.do(f"clip text/html {page}", "key ctrl+v", "wait 100"); a.shot("paste-00100")
    a.do("type After", "wait 200"); a.shot("paste-typed")
    a.go()
    a.do("wait 1500"); a.shot("paste-goes-again")
    a.end()


for f in (reading, answering, pasting):
    print(f.__name__, flush=True)
    f()
