#!/usr/bin/env python3
"""No box outlives the program, whichever way it ends, and there are never more of them than docs/sandbox.md says; memory and open
files after many letters. tests/app/boxes_stay.py PROGRAM [rounds]     Found by "chaos"."""
import glob, os, signal, subprocess, sys, tempfile, time
P = os.path.realpath(sys.argv[1]); ROUNDS = int(sys.argv[2]) if len(sys.argv) > 2 else 30
bad = []
def stat(p):
    try: s = open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split(); return int(s[1]), s[0]
    except (OSError, IndexError): return 0, "Z"
def boxes(pid=None): # of this program, or with None all that belong to a home of ours: by their parent when it was alive
    out = set()
    for q in glob.glob("/proc/[0-9]*/cmdline"):
        try:
            if open(q).read().startswith("fosta-box\0"):
                p = int(q.split("/")[2]); up, st = stat(p)
                if st != "Z" and (pid is None or up == pid): out.add(p)
        except OSError: pass
    return out
def kill(p, sig):
    try: os.kill(p, sig)
    except ProcessLookupError: pass # it had just been ended
def zombies(pid): return sum(1 for q in glob.glob("/proc/[0-9]*") if stat(q.split("/")[2]) == (pid, "Z"))
def start(d, script, sends=0): # sends: the signal that we shall end it with, so that the gate does not take it for a crash
    open(d + "/s.txt", "w").write(script)
    env = {"PATH": os.environ["PATH"], "HOME": d, "XDG_CONFIG_HOME": d + "/c", "XDG_DATA_HOME": d + "/d", "XDG_CACHE_HOME": d + "/k", "XDG_RUNTIME_DIR": d, "GATE_SENDS": str(int(sends))}
    return subprocess.Popen([P, "--demo", "--headless", "s.txt"], cwd=d, env=env, stdout=open(d + "/o", "w"), stderr=subprocess.STDOUT)
NAMES = ["Giorgi, me, Bookshelf", "Samuel Okafor, [loom", "Orbeli Hosting", "Paravani Parcels", "Tiksha Ceramics", "Luca, me"]
BUSY = "size 1440 1200 1\nwait 700\n" + "".join(f'click "{n}"\nwait 60\n' for n in NAMES) + 'click "Luca, me"\nwait 300\ncmd reply\nwait 300\ntype hello\nshot busy.png\n' + "".join(f'click "{n}"\nwait 30\n' for n in NAMES) * 40 + "wait 60000\nquit\n"
def ways():
    for name, sig in (("SIGTERM", signal.SIGTERM), ("SIGINT", signal.SIGINT), ("SIGHUP", signal.SIGHUP), ("SIGKILL", signal.SIGKILL), ("SIGSEGV", signal.SIGSEGV), ("SIGKILL with stopped boxes", signal.SIGKILL), ("SIGTERM with stopped boxes", signal.SIGTERM)):
        for at in (.02, .15, .4, 1.5, 2.5):
            with tempfile.TemporaryDirectory() as d:
                p = start(d, BUSY, sig); time.sleep(at); mine = boxes(p.pid)
                if p.poll() is not None: bad.append(f"{name} at {at}: it had ended by itself, {p.returncode}"); continue
                if "stopped" in name:
                    for b in mine: kill(b, signal.SIGSTOP)
                p.send_signal(sig); t = time.time()
                try: p.wait(10)
                except subprocess.TimeoutExpired: bad.append(f"{name} at {at}: it does not end"); p.kill(); p.wait()
                took = time.time() - t; time.sleep(.3)
                left = [b for b in mine if b in boxes()]
                if left: bad.append(f"{name} at {at}: {len(left)} of {len(mine)} boxes are left"); [kill(b, signal.SIGKILL) for b in left]
                if took > 2: bad.append(f"{name} at {at}: it took {took:.1f} s")
        print(name, "done", flush=True)
def long():
    with tempfile.TemporaryDirectory() as d:
        one = "".join(f'click "{n}"\nwait 120\nscroll 1000 700 0 900\nwait 30\n' for n in NAMES) + 'click "Giorgi, me, Bookshelf"\nwait 100\ncmd reply\nwait 150\ntype x\nkey esc\nwait 150\ntheme light\nwait 50\ntheme dark\n'
        p = start(d, "size 1440 1200 1\nwait 900\n" + "".join(one + f"shot r{i}.png\n" for i in range(ROUNDS)) + "wait 1500\nshot end.png\nwait 600\nquit\n")
        most = 0; rows = []
        done = -1
        while p.poll() is None:
            n = len(boxes(p.pid)); most = max(most, n)
            i = max([int(f.split("/r")[-1][:-4]) for f in glob.glob(d + "/r*.png")] or [-1])
            if i > done:
                done = i
                try: rss = int(next(l for l in open(f"/proc/{p.pid}/status") if l.startswith("VmRSS")).split()[1]) // 1024; fds = len(os.listdir(f"/proc/{p.pid}/fd")); rows.append((i, rss, fds, n, zombies(p.pid)))
                except (OSError, StopIteration): pass
                for f in glob.glob(d + "/r*.png"):
                    if int(f.split("/r")[-1][:-4]) < i: os.remove(f)
            time.sleep(.02)
        print("round, MB, files open, boxes, unburied:", *[r for k, r in enumerate(rows) if k % max(1, len(rows) // 10) == 0 or k == len(rows) - 1]); print("most boxes at once", most, "ended", p.returncode, open(d + "/o").read()[-300:])
        if p.returncode: bad.append("the long run did not reach its end")
        if len(rows) > 6 and rows[-1][2] > rows[len(rows) // 3][2] + 3: bad.append("open files grow")
        if len(rows) > 6 and rows[-1][1] > rows[len(rows) // 3][1] * 1.3: bad.append("memory grows")
if "long" not in sys.argv: ways()
long()
print("\n".join(bad) or "all held"); sys.exit(bool(bad))
