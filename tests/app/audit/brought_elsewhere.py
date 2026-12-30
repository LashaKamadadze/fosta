"""425, beside it: the import was a mistake on this computer: Undo, the trash emptied, and the same file is imported on the other computer, where it belongs. While Fosta goes on
running here it leaves those letters alone.   RUN=../audit/brought_elsewhere.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana
SIXTY = TOP + "/tests/app/files/sixty.mbox"
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_desks"]
def lie(): names = {b["id"]: b["role"] or b["name"] for b in ana.boxes()}; return [names[b] for e in ana.emails() if "Old letter" in e["subject"] for b in e["mailboxIds"]]
def count(): time.sleep(.4); w = lie(); return {x: w.count(x) for x in set(w)}
@test("425")
def imported_on_the_other():
    A, B = desks.A, desks.B
    A.do("cmd go-inbox", "wait 300", f"drop 420 700 {SIXTY}"); same(lambda: count(), {"inbox": 60}, "sixty have come", 60); time.sleep(6); A.a.quiet(); A.do("key ctrl+z"); same(count, {"trash": 60}, "taken back they lie in the trash", 40); A.a.quiet(); time.sleep(2)
    ids = [e["id"] for e in ana.emails() if "Old letter" in e["subject"]]; ana.ask("Email/set", destroy=ids); same(count, {}, "the trash is empty", 20); until(lambda: not [e for e in A.a.emails() if "Old letter" in e["subject"]] and not [e for e in B.a.emails() if "Old letter" in e["subject"]], 40); time.sleep(2)
    B.do("cmd go-inbox", "wait 300", f"drop 420 700 {SIXTY}"); until(lambda: len(lie()) >= 60, 60, .5); note(f"just after: {count()}"); time.sleep(20); A.a.shot("elsewhere-a"); B.a.shot("elsewhere-b"); note(f"20 s later: {count()}"); check(count() == {"inbox": 60}, "what the other computer has imported stays in the inbox", count())
@test("425")
def the_first_is_closed():
    """The same with Fosta closed on the first computer when the other one imports: so it is the first one that moved them"""
    A, B = desks.A, desks.B; ids = [e["id"] for e in ana.emails() if "Old letter" in e["subject"]]; ana.ask("Email/set", destroy=ids) if ids else None; same(count, {}, "nothing is left", 20); time.sleep(3)
    A.do("cmd go-inbox", "wait 300", f"drop 420 700 {SIXTY}"); same(count, {"inbox": 60}, "sixty have come", 60); time.sleep(6); A.do("key esc", "key ctrl+z"); same(count, {"trash": 60}, "taken back", 40); A.a.quiet(); time.sleep(2)
    ana.ask("Email/set", destroy=[e["id"] for e in ana.emails() if "Old letter" in e["subject"]]); same(count, {}, "the trash is empty", 20); time.sleep(3); A.quit()
    B.do("cmd go-inbox", "wait 300", f"drop 420 700 {SIXTY}"); until(lambda: len(lie()) >= 60, 60, .5); time.sleep(12); note(f"with the first one closed: {count()}"); check(count() == {"inbox": 60}, "with the first one closed they stay", count())
code = kit.run([])
for d in (desks.A, desks.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
