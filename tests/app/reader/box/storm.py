#!/usr/bin/env python3
# Every box dies at once, from the picture storm.png of a script until its picture calm.png; for a script named hang_* they
# only stop, and go on when it is calm; for late_* they stop, and die when the script makes its picture kill.png. storm.py program script [eml...]
import glob, os, signal, subprocess, sys, time
program, script, *mail = sys.argv[1:]
hang, late = (os.path.basename(script).startswith(w) for w in ("hang_", "late_"))
for f in ("storm.png", "kill.png", "calm.png"):
    if os.path.exists(f): os.remove(f)
p = subprocess.Popen([program, "--demo", "--headless", script, *mail])
hit = set()
def each(sig):
    for t in glob.glob(f"/proc/{p.pid}/task/*/children"):
        try: kids = open(t).read().split()
        except OSError: continue
        for k in kids:
            try: os.kill(int(k), sig); hit.add(k)
            except OSError: pass
stormy = False
while p.poll() is None:
    now = os.path.exists("storm.png") and not os.path.exists("calm.png")
    if now: each(signal.SIGSTOP if hang or (late and not os.path.exists("kill.png")) else signal.SIGKILL)
    elif stormy and hang: each(signal.SIGCONT)
    stormy = now
    time.sleep(.001 if now else .01)
print("hit", len(hit))
sys.exit(p.returncode or (0 if hit else 3))
