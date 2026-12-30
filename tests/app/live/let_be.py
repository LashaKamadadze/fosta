"""A letter of which nobody knows whether it arrived has arrived, says the person: it goes into Sent, and to nobody (313).
  RUN=let_be.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting
from kit import *
from desks import ana, beka, body
from posting import DOUBT, UNDO, of, outbox, reset, settled, there

def sent_there(subject): return [e for e in ana.emails(full=True) if e["subject"] == subject]
def doubtful(d, subject, word, tries=90):
    """As in posting.py, with a file: the line breaks while the server is at the submission"""
    with open(f"{DIR}/bill.bin", "wb") as f: f.write(os.urandom(40000))
    for i in range(tries):
        s, w = f"{subject} {i}", f"{word}n{i}x"
        posting.write(d, s, w); d.do(f'drop "Letter" text {DIR}/bill.bin'); d.quiet()
        d.do("key ctrl+enter"); t = time.time()
        time.sleep(max(0, UNDO - .25 - (time.time() - t))); d.line.set((1 + i % 5, (0, .001, .002, .004, .008, .015, .03)[i // 5 % 7]))
        time.sleep(1.6); d.line.set("cut"); time.sleep(.1); d.line.set("on"); settled(d, 40)
        o = of(d, s)
        if o and DOUBT in o["error"]: note(f"in doubt at try {i}, arrived: {there(w)}"); return s, w
        if o: d.tell(f"take-back {s}"); reset()
    check(False, f"a doubtful letter in {tries} tries"); return None, None
def verdict(s, w, before, when):
    e = sent_there(s)
    if not check(len(e) == 1, "one copy on the server", [(x["id"], x["keywords"]) for x in e]): return
    check(ana.where(s) == ["sent"] and sorted(e[0]["keywords"]) == ["$seen"], "it lies in Sent, and is no draft", (ana.where(s), e[0]["keywords"]))
    check(w in body(e[0]) and [f["size"] for f in e[0]["attachments"]] == [40000], "with its words and its file", (body(e[0])[:80], e[0]["attachments"]))
    check(there(w) == before, "nothing was sent", (before, there(w)))
    got = [x for x in beka.emails(full=True) if w in body(x)]
    if got: check(got[0]["messageId"] == e[0]["messageId"], "it has the name under which beka got it", (got[0]["messageId"], e[0]["messageId"]))
    at = calendar.timegm(time.strptime(e[0]["receivedAt"], "%Y-%m-%dT%H:%M:%SZ"))
    check(abs(at - when) < 60, "and the time at which it went", (at, when))
import calendar

@test("313")
def let_be():
    a = posting.A; reset()
    s, w = doubtful(a, "Arrived", "arrived")
    if not s: return
    when, before = time.time(), there(w)
    a.do(f"let-be {s}")
    check(not outbox(a), "it has left the outbox at once", outbox(a))
    becomes(lambda: len(sent_there(s)) == 1, "it is in Sent on the server", 20); a.quiet(); time.sleep(3)
    verdict(s, w, before, when)
    same(lambda: [(e["jid"][:4] == "out:", e["where"]) for e in a.a.emails(s)], [(False, ["sent"])], "here it is the server's one letter", 40)
    a.quit(); a.start(); time.sleep(5)
    check(not outbox(a) and there(w) == before and len(sent_there(s)) == 1, "a restart changes nothing", (outbox(a), there(w), len(sent_there(s))))

@test("313")
def let_be_without_a_line():
    a = posting.A; reset()
    s, w = doubtful(a, "Offline", "offline")
    if not s: return
    when, before = time.time(), there(w)
    a.quit(); a.start(); time.sleep(2)  # what it was written from is known by its mark alone
    a.line.set("cut"); until(lambda: a.a.model("none")["accounts"][0]["state"] != 0, 40)
    a.do(f"let-be {s}")
    here = lambda: [e["where"] for e in a.a.emails(s)]
    check(not outbox(a) and here() == [["sent"]], "it has left the outbox, and lies in Sent", (outbox(a), here()))
    time.sleep(1.5); a.kill(); a.start(False); time.sleep(3)
    check(not outbox(a) and here() == [["sent"]], "also after a sudden end, still without a line", (outbox(a), here()))
    a.do("cmd go-sent", "wait 500"); a.a.shot("let-be-offline")
    a.line.set("on")
    becomes(lambda: len(sent_there(s)) == 1, "it goes into Sent when there is a line", 60); a.quiet(40); time.sleep(3)
    verdict(s, w, before, when)
    same(here, [["sent"]], "here it is one letter", 40)

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
