"""342: one change of which a part is refused, the program killed before anybody was told: told by the next run, once. The right is taken away
while the program cannot know it yet (a slow line): what it knows to be forbidden it does not even ask.  RUN=../audit/bulk_refused.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
SAYS = "The server does not allow this."
ALL = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems")}
@test("342")
def a_part_is_refused():
    d = desks.Desk("bulk")
    ids = beka.ask("Mailbox/set", create={k: {"name": k, "shareWith": {ana.id: ALL}} for k in ("Team", "Look")})["created"]
    for s, box in (("Free", "Team"), ("Shut", "Look")):
        deliver("beka", s); until(lambda: beka.email(s)); beka.ask("Email/set", update={beka.email(s)["id"]: {"mailboxIds": {ids[box]["id"]: True}}})
    becomes(lambda: d.a.email("Shut") and d.a.email("Free"), "both are here", 70)
    def rights(r): beka.ask("Mailbox/set", update={ids["Look"]["id"]: {f"shareWith/{ana.id}": r}})
    def starred(): return {s: "$flagged" in beka.keywords(s) for s in ("Free", "Shut")}
    def back(): until(lambda: d.a.model("none")["accounts"][0]["state"] == 0, 15)
    lost = again = 0; refused = []
    for i, pause in enumerate((.0, .2, .5, .8, 1.1, 1.4, 1.8)):  # the answer comes after about a second
        rights(ALL); beka.ask("Email/set", update={beka.email(s)["id"]: {"keywords/$flagged": None} for s in ("Free", "Shut")}); d.do("cmd refresh"); d.quiet()
        becomes(lambda: not any("star" in d.a.email(s)["flags"] or "flagged" in d.a.email(s)["flags"] for s in ("Free", "Shut")), "both without a star", 30)
        d.line.set(.5); rights({"mayReadItems": True}); d.do("cmd go-all", "wait 250", "cmd select-all", "wait 100"); d.a.p.stdin.write(b"cmd star\n")
        time.sleep(pause); known = pause > 1 and d.tell(f'expect "{SAYS}"')[0]; d.kill(); d.line.set("on"); d.start(wait=False); back()
        told = bool(until(lambda: d.tell(f'expect "{SAYS}"')[0], 5)); until(lambda: d.a.pending() == 0, 10); now = starred(); refused.append(not now["Shut"])
        note(f"{i}: killed after {pause} s, told before {known}, after {told}, on the server {now}"); lost += not (known or told) and now["Free"]
        d.quit(); d.start(); time.sleep(1); again += d.tell(f'expect "{SAYS}"')[0]
    check(all(refused), "the server refused its part each time", refused)
    check(not lost, "told, before it was killed or by the next run", lost); check(not again, "and once", again); d.quit()
sys.exit(kit.run([]))
