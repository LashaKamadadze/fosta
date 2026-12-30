"""333, 341, 342, 344: the server refuses, and the program is killed at any moment around it. Afterwards: what the server has is what is shown,
nothing is done once more at a later start, nothing waits for ever, and the refusal is told, but not at every start. The right is taken away while
the line is slow, so that the program cannot know it yet: what it knows to be forbidden it does not even ask (340, 380).
  RUN=../audit/refused_killed.py tests/app/withdraw.sh [rounds]"""
import os, random, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
ROUNDS = int(sys.argv[1]) if len(sys.argv) > 1 else 14
sys.argv[1:] = []
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
ALL = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems")}
SAYS = "The server does not allow this."
@test("333", "341", "342", "344")
def killed_around_a_refusal():
    r = random.Random(5); d = desks.Desk("rk")
    look = beka.ask("Mailbox/set", create={"l": {"name": "Look", "shareWith": {ana.id: ALL}}})["created"]["l"]["id"]
    def rights(k): beka.ask("Mailbox/set", update={look: {f"shareWith/{ana.id}": k}})
    for s in ("One", "Two"):
        deliver("beka", s); until(lambda: beka.email(s)); beka.ask("Email/set", update={beka.email(s)["id"]: {"mailboxIds": {look: True}}})
    becomes(lambda: d.a.email("Two"), "the letters of the other one are there", 70); deliver("ana", "Mine"); becomes(lambda: d.a.email("Mine"), "and one of my own", 15)
    SAID = lambda: any(x["error"] == SAYS for x in d.a.model("none")["accounts"])
    told, silent, twice, wrong, waits, tried = 0, 0, 0, [], 0, 0
    mine = False
    for i in range(ROUNDS):
        rights(ALL); d.do("cmd refresh"); time.sleep(3.5); d.quiet()
        d.line.set(.4); rights({"mayReadItems": True})
        for s in ("One", "Two")[:1 + i % 2]: d.do(f'do star "{s}"')
        tried += "star" in str(d.a.email("One")["flags"])  # it was done here: the program believed that it may
        if i % 3 == 0: d.do('do star "One" off')  # and off again at once: a later start must not put it on
        mine = not mine; d.do('do star "Mine"' + ("" if mine else " off"))  # one that is allowed goes with it
        after = r.choice((0, .01, .05, .2, .4, .6, .8, 1, 1.3, 1.7)); time.sleep(after)
        before = SAID()  # the window says it with its next picture
        d.kill(); d.line.set("on"); d.start(wait=False); a = d.a
        until(lambda: a.model("none")["accounts"] and a.model("none")["accounts"][0]["state"] == 0, 15)
        first = bool(until(lambda: a.tell(f'expect "{SAYS}"')[0], 3)); until(lambda: a.pending() == 0, 12); time.sleep(.6)
        first = first or a.tell(f'expect "{SAYS}"')[0]
        waits += a.pending() != 0
        shown = {s: "star" in (a.email(s) or {"flags": []})["flags"] for s in ("One", "Two", "Mine")}
        there = {s: "$flagged" in (beka if s != "Mine" else ana).keywords(s) for s in ("One", "Two", "Mine")}
        if shown != there or there != {"One": False, "Two": False, "Mine": mine}: wrong.append((i, shown, there, mine))
        d.quit(); d.start(wait=False); a = d.a  # the next start: silent
        until(lambda: a.model("none")["accounts"] and a.model("none")["accounts"][0]["state"] == 0, 15); time.sleep(1.2)
        again = a.tell(f'expect "{SAYS}"')[0]
        note(f"round {i}: killed after {after} s, known before {before}, told after {first}, again {again}")
        told += first or bool(before); silent += not first and not before; twice += bool(again)
    note(f"{ROUNDS} rounds: told {told}, not told after the kill {silent} (it may have been before), told again at the start after that {twice}")
    check(tried == ROUNDS, "each time the program believed that it may, and did it here first", tried); check(not wrong, "here as on the server, and what is allowed is done", wrong)
    check(not waits, "nothing waits for ever", waits); check(not twice, "told once only", twice); check(silent <= 1, "told at all", (told, silent))
    d.quit()
sys.exit(kit.run([]))
