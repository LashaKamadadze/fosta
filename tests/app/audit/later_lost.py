"""A letter for later lies on the server, and the store of the account, which is only a memory of that server, loses its last records as after a power cut, or is gone as a
whole. Then the letter is taken back: nobody gets it at its time. Changed and sent again it arrives, once (591).
  RUN=../audit/later_lost.py tests/app/withdraw.sh"""
import os, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting
from kit import *
from desks import ana, beka
from posting import outbox, of, reset, there, write
HOLD = 170  # seconds: up to two minutes the program keeps it itself
def held(): # by their numbers: 0.15 names none of them when it is asked for all, nor for those that are pending
    ids = ana.ask("EmailSubmission/query")["ids"]
    return [x["id"] for x in ana.ask("EmailSubmission/get", ids=ids, properties=["id", "undoStatus"])["list"] if x["undoStatus"] == "pending"] if ids else []
def data(d): return next(p for p, _, n in os.walk(d.a.home) if p.endswith("/fosta") and "local.log" in n)
def stores(d): return {f: os.path.getsize(os.path.join(data(d), f)) for f in os.listdir(data(d)) if f.startswith("mail-") and f.endswith(".log")}

@test()
def the_store_is_lost():
    d = posting.A; reset()
    for way in ("cut back", "deleted"):
        s, w = f"Later {way}", f"later{way.replace(' ', '')}"
        d.quit(); before = stores(d); d.start(); time.sleep(1)
        write(d, s, w); d.do(f"later {HOLD}", "wait 500"); due = time.time() + HOLD
        if not check(until(lambda: len(held()) == 1, 15), f"{way}: the server holds it", (held(), outbox(d))): return
        d.a.quiet(10); time.sleep(.5); d.kill()
        for f in stores(d):
            path = os.path.join(data(d), f)
            if way == "deleted": os.unlink(path)
            else: os.truncate(path, before.get(f, 0))
        d.start(); until(lambda: d.a.model("none")["accounts"][0]["state"] == 0, 20); time.sleep(1)
        check(len(held()) == 1 and of(d, s), f"{way}: it is still held, and stands in the outbox", (held(), outbox(d)))
        ok, why = d.tell(f"take-back {s}")
        check(ok, f"{way}: it can be taken back", why)
        check(until(lambda: not held(), 15), f"{way}: and the server does not hold it any more", held())
        check(due > time.time() + 2, f"{way}: all of that before its time", due - time.time())
        time.sleep(max(0, due + 8 - time.time()))
        check(there(w) == 0, f"{way}: nobody gets it", there(w))
        check(any(w in x["text"] for x in d.writing()), f"{way}: it is open", d.writing())
        d.front(" andmore"); d.do("key ctrl+enter")
        becomes(lambda: there("andmore") == 1, f"{way}: changed and sent again it arrives", 25)
        time.sleep(4); check(there(w) == 1, f"{way}: once", there(w))
        for e in beka.emails(s): beka.ask("Email/set", destroy=[e["id"]])

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
