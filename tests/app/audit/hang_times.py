"""354: how long the window stands still while every box hangs, for each thing one does with a letter.  RUN=../audit/hang_times.py tests/app/withdraw.sh"""

import sys
sys.dont_write_bytecode = True
import os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import kit, world
from kit import *
from world import *
import t1_start  # signs both accounts in

class Hangs(threading.Thread):
    """Every box of the program is stopped, also those it starts while this holds. They are the program's own: found by whose child they are"""
    def __init__(self, app):
        super().__init__(daemon=True)
        self.of, self.over, self.held = app.p.pid, threading.Event(), set()
    def boxes(self):
        found = []
        for p in os.listdir("/proc"):
            try:
                if p.isdigit() and open(f"/proc/{p}/cmdline").read().startswith("fosta-box\0") and int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1]) == self.of: found.append(int(p))
            except (OSError, IndexError): pass
        return found
    def once(self):
        for p in self.boxes():
            if p not in self.held:
                try: os.kill(p, signal.SIGSTOP); self.held.add(p)
                except ProcessLookupError: pass
    def run(self):
        while not self.over.is_set(): self.once(); time.sleep(.002)
    def __enter__(self):
        self.once(); self.start(); time.sleep(.3); return self
    def __exit__(self, *_):
        self.over.set(); self.join()
        for p in self.held:
            try: os.kill(p, signal.SIGCONT)
            except ProcessLookupError: pass
@test("354")
def every_step():
    a = app[0]
    body = "<style>p{color:#123}</style>" + "".join(f"<p>Line {i} of a letter with <b>words</b> and <a href='https://x.example/{i}'>a link</a></p>" for i in range(300))
    for i in range(6): deliver("ana", f"Hang {i}", text=body, headers={"Content-Type": "text/html; charset=utf-8"})
    becomes(lambda: a.email("Hang 5"), "letters", 20); a.do("cmd go-inbox", "wait 500")
    steps = (("open", 'click "Outside, Hang {}"'), ("reply", "cmd reply"), ("esc", "key esc"), ("forward", "cmd forward"), ("esc2", "key esc"), ("theme", "theme light"), ("theme2", "theme dark"), ("print", "cmd print"), ("esc3", "key esc"))
    def round_(i):
        t = {}
        for name, c in steps:
            t0 = time.time(); a.tell(c.format(i)); t[name] = (time.time() - t0) * 1000; a.tell("wait 250")
        for _ in range(4): a.tell("key esc")
        return t
    calm = [round_(i) for i in (0, 1, 2)]
    with Hangs(a): late = [round_(i) for i in (3, 4, 5)]; a.shot("hang-times")
    for name, _ in steps: note(f"{name}: answers {min(c[name] for c in calm):.0f} to {max(c[name] for c in calm):.0f} ms, hangs {min(l[name] for l in late):.0f} to {max(l[name] for l in late):.0f} ms")
    worst = max(max(l[n] for l in late) - min(c[n] for c in calm) for n, _ in steps)
    check(worst < 450, "never longer than half a second", worst)
code = kit.run(["two_accounts", "every_step"])
world.end()
sys.exit(code)
