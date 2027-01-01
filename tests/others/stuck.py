"""After t6_trouble.sudden_end at James: what is stuck there, and what does Fosta say? stuck.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
import kit, world
from kit import *
from world import *
import t1_start, t6_trouble
tests[:] = [t for t in tests if t[0].__name__ in ("two_accounts", "sudden_end")]
@test()
def and_then():
    a = world.app[0]; words = lambda: [(x["state"], x["error"]) for x in a.model("none")["accounts"]]
    note(f"unsent {a.pending()}, accounts {words()}"); a.do("cmd go-inbox", "wait 300"); a.shot("stuck")
    I, V = ana.box(role="inbox")["id"], ana.box(role="archive")["id"]
    for e in ana.emails()[:12]:
        for what, u in (("a star", {"keywords/$flagged": True}), ("no star", {"keywords/$flagged": None}), ("to the archive", {"mailboxIds": {V: True}}), ("to the inbox", {"mailboxIds": {I: True}})):
            t = time.time()
            try: r = ana.ask("Email/set", update={e["id"]: u}).get("notUpdated")
            except Exception as x: r = repr(x)[:60]
            if r or time.time() - t > 3: note(f"{e['subject']} in {sorted(e['mailboxIds'])}: {what}: {time.time() - t:.1f} s {r}")
    note(f"now unsent {a.pending()}"); a.do('do send "beka@example.org::Behind it" ana@example.org', 'do send "Behind it, from ana" beka@example.org'); time.sleep(70)
    note(f"beka's letter {ana.where('Behind it')}, ana's letter {beka.where('Behind it, from ana')}, unsent {a.pending()}, {words()}, outbox {a.model('none')['outbox']}"); a.do("cmd go-sent", "wait 400"); a.shot("stuck-later")
code = kit.run([]); world.end(); sys.exit(code)
