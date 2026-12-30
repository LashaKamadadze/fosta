"""411: the disk is full (a real small one), a letter leaves, the server's answer is lost, and the program ends: the next run must not send it again.
Every letter afterwards: once with beka, or not there and still in the outbox.   RUN=../audit/full_disk.py tests/app/withdraw.sh [rounds]
  FORGETS=noted: the server broke off in the middle: no record, the letter still among the drafts, with the note that it was tried ("1": without
  the note, which only an earlier program leaves).  TIGHT=1: the line breaks right at the submission, where 0.15.5 itself sends and forgets"""
import os, shutil, subprocess, sys, time
sys.dont_write_bytecode = True
ROUNDS = int(sys.argv[1]) if len(sys.argv) > 1 else 24
sys.argv[1:] = []; FORGETS = os.environ.get("FORGETS"); TIGHT = os.environ.get("TIGHT")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
def fill(d):
    with open(d + "/ballast", "ab", buffering=0) as f:
        for size in (65536, 4096, 512, 1):
            try:
                while True: f.write(b"x" * size)
            except OSError: pass
@test("411")
def no_room_and_no_answer():
    d = desks.Desk("full"); d.quit(); data = d.a.home + "/data"
    shutil.move(data, data + ".was"); os.mkdir(data); subprocess.run(["mount", "-t", "tmpfs", "-o", "size=4m", "none", data], check=True)
    for x in os.listdir(data + ".was"): shutil.copytree(f"{data}.was/{x}", f"{data}/{x}") if os.path.isdir(f"{data}.was/{x}") else shutil.copy2(f"{data}.was/{x}", data)
    d.start(); twice, lost, doubts, sent, seen, forgot = [], [], 0, 0, [], 0
    out = lambda: d.a.model("none")["outbox"]
    for i in range(ROUNDS):
        s = f"Fullness {i}"; d.line.set("cut"); time.sleep(.3)
        d.do(f'do send "{s}" beka@example.org'); time.sleep(.5)  # it waits, and that is on the disk
        fill(data); full = shutil.disk_usage(data).free
        d.line.set("on" if i % 17 == 16 and not TIGHT else (6 + i % 3, (0, .0003, .0006, .001, .0015, .002)[i // 3 % 6]) if TIGHT else (3 + i % 12, (0, .002, .01, .04)[i // 12 % 4])); time.sleep(.1); d.tell("cmd refresh")
        until(lambda: d.line.how == "cut", 12); time.sleep(.3)
        there = len([1 for e in beka.emails() if e["subject"] == s])
        if i % 3 == 1: d.quit()
        elif i % 3 == 2: d.line.set("on"); time.sleep(1.5); d.kill()  # it has asked again meanwhile, the disk still full
        else: d.kill()
        if FORGETS and there:  # as a server that broke off in the middle: no record of it, and the letter lies among the drafts still
            ids = ana.ask("EmailSubmission/query", limit=500)["ids"]; ids and ana.ask("EmailSubmission/set", destroy=ids)
            box = ana.box(role="drafts")["id"]
            for e in ana.emails(s): ana.ask("Email/set", update={e["id"]: {"mailboxIds": {box: True}, "keywords": {**e["keywords"], "$draft": True, **({"$fosta-tried": True} if FORGETS == "noted" else {})}}}); forgot += 1
        os.remove(data + "/ballast"); d.line.set("on"); d.start()
        until(lambda: not d.a.pending() or any("cannot tell" in o["error"] for o in out()), 40); time.sleep(1.5)
        n = len([1 for e in beka.emails() if e["subject"] == s]); o = next((x for x in out() if x["subject"] == s), None)
        doubt = bool(o and "cannot tell" in o["error"]); doubts += doubt; sent += n == 1
        seen.append((i, full, there, n, doubt))
        if n > 1: twice.append((i, n))
        if not n and not o: lost.append(i)
        if o: d.tell(f"take-back {s}"); time.sleep(.3); d.tell('click "Throw away" button'); d.tell("wait 200")
    note(f"(round, bytes free, with beka before the end, afterwards, in doubt): {seen}"); note(f"the server forgot {forgot}; {sent} of {ROUNDS} arrived, {doubts} in doubt")
    check(not twice, "none goes twice", twice); check(not lost, "none is nowhere", lost); check(any(x[2] for x in seen), "the case was met: gone before the end")
    copies = {}
    for e in ana.emails(): copies[e["subject"]] = copies.get(e["subject"], 0) + 1
    check(not [k for k, v in copies.items() if v > 1 and "Fullness" in (k or "")], "no second copy on ana's side", copies); tried = [e["subject"] for e in ana.emails() if "$fosta-tried" in e["keywords"]]
    note(f"still marked as tried on the server: {tried}"); d.quit()
sys.exit(kit.run([]))
