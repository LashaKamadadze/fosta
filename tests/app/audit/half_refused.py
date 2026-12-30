"""382, 383, 340: the owner takes the right away between the look and the deed (the line is slow, so the program does not know yet): both halves of Spam and
Snooze are refused together, and every number is the server's afterwards; Ctrl+Shift+R too.   RUN=../audit/half_refused.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
R = lambda *k: {x: True for x in k}
ALL = R("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")
@test("382", "383", "340")
def taken_away():
    d = desks.Desk("half"); note(str(d.a.model("none")["accounts"][0]["email"]))
    # ana's program looks into what beka shares: an inbox, a junk box and an archive, so that every deed is offered
    ids = {}
    for role, name in (("inbox", None), ("junk", None), ("trash", None), ("archive", "Archive")):
        b = beka.box(role=role) or (name and {"id": beka.ask("Mailbox/set", create={"x": {"name": name, "role": role}})["created"]["x"]["id"]})
        if b: ids[role] = b["id"]; beka.ask("Mailbox/set", update={b["id"]: {f"shareWith/{ana.id}": ALL}})
    for i in range(1, 9): deliver("beka", f"Half {i}")
    becomes(lambda: d.a.email("Half 8"), "what beka shares is here", 70)
    lent = lambda: next(b for b in d.a.model("none")["boxes"] if b["jid"] == ids["inbox"] and b["account"] == d.a.email("Half 8")["account"])
    numbers = lambda: (lent()["total"], lent()["unread"]); real = lambda: (lambda b: (b["totalEmails"], b["unreadEmails"]))(next(b for b in beka.boxes() if b["id"] == ids["inbox"]))
    owner = next(x["email"] for x in d.a.model("none")["accounts"] if x["id"] == lent()["account"]); same(numbers, real(), "the numbers to begin with", 30)
    def rights(r): beka.ask("Mailbox/set", update={i: {f"shareWith/{ana.id}": r} for i in ids.values()})
    for k, deed in enumerate(("spam", "snooze", "archive", "delete", "star", "mark-all-read")):
        rights(ALL); d.do("cmd refresh"); time.sleep(3); s = f"Half {k + 1}"; before = (sorted(beka.keywords(s)), beka.where(s)); d.do("key esc", f'do box-open "{owner}/{lent()["name"]}"', "wait 400", f'click "Outside, {s}" listitem', "wait 900"); d.quiet(); before = (sorted(beka.keywords(s)), beka.where(s)); n0 = real()
        d.line.set(1.2); rights(R("mayReadItems")); ok = d.tell(f"cmd {deed}")[0]; d.tell("wait 200"); d.tell("key enter") if deed == "snooze" else None; d.tell("wait 200"); d.a.shot(f"half-{deed}")
        time.sleep(6); d.line.set("on"); d.quiet(); time.sleep(2); said = [x["error"] for x in d.a.model("none")["accounts"] if x["error"]]
        now = (sorted(beka.keywords(s)), beka.where(s)); note(f"{deed} (pressed {ok}): on the server {before} -> {now}; numbers {numbers()} against {real()}; said {said}")
        check(now == before, f"{deed}: refused whole, not by half", (before, now)); same(numbers, real(), f"{deed}: the numbers are the server's", 20)
        same(lambda: (d.a.email(s) or {}).get("where") and [x.lower() for x in d.a.email(s)["where"]], [x.lower() for x in now[1]], f"{deed}: and the letter lies where it lies", 10); d.a.shot(f"half-{deed}-after")
    d.quit()
@test("382", "383")
def only_the_move_is_refused():
    """The keyword is allowed, the move is not: this is where half of it could stay. The letters are chosen, not opened, so they stay unread."""
    d = desks.Desk("halves"); ids = {}
    for role, name in (("inbox", None), ("junk", None), ("trash", None), ("archive", "Archive"), ("snoozed", "Snoozed")): # without the owner's Snoozed nothing of theirs can be snoozed (381)
        b = beka.box(role=role) or (name and {"id": beka.ask("Mailbox/set", create={"x": {"name": name, "role": role}})["created"]["x"]["id"]})
        if b: ids[role] = b["id"]; beka.ask("Mailbox/set", update={b["id"]: {f"shareWith/{ana.id}": ALL}})
    for i in range(1, 9): deliver("beka", f"Part {i}")
    becomes(lambda: d.a.email("Part 8"), "what beka shares is here", 70)
    lent = lambda: next(b for b in d.a.model("none")["boxes"] if b["jid"] == ids["inbox"] and b["account"] == d.a.email("Part 8")["account"])
    numbers = lambda: (lent()["total"], lent()["unread"]); real = lambda: (lambda b: (b["totalEmails"], b["unreadEmails"]))(next(b for b in beka.boxes() if b["id"] == ids["inbox"]))
    owner = next(x["email"] for x in d.a.model("none")["accounts"] if x["id"] == lent()["account"]); same(numbers, real(), "the numbers to begin with", 30)
    def rights(r): beka.ask("Mailbox/set", update={i: {f"shareWith/{ana.id}": r(n)} for n, i in ids.items()})
    for k, deed in enumerate(("spam", "snooze", "archive", "delete")):
        s = f"Part {k + 1}"
        for go in range(12): # until the program did it, not knowing yet that it may not
            rights(lambda n: ALL); d.do("cmd refresh"); time.sleep(4)
            d.do("key esc", f'do box-open "{owner}/{lent()["name"]}"', "wait 400", "hold ctrl", f'click "Outside, {s}" listitem', "hold", "wait 300"); d.quiet()
            before, n0 = (sorted(beka.keywords(s)), beka.where(s)), real()
            d.line.set(1.2); rights(lambda n: {x: y for x, y in ALL.items() if x != "mayRemoveItems"} if n == "inbox" else R("mayReadItems")); ok = d.tell(f"do snooze \"{s}\" 3600" if deed == "snooze" else f"cmd {deed}")[0]
            done = [x.lower() for x in (d.a.email(s) or {}).get("where") or []] != ["inbox"]
            if done: break
            d.line.set("on"); time.sleep(3)
        check(done, f"{deed}: it was done here first", d.a.email(s))
        time.sleep(6); d.line.set("on"); d.quiet(); time.sleep(2); said = [x["error"] for x in d.a.model("none")["accounts"] if x["error"]]
        now = (sorted(beka.keywords(s)), beka.where(s)); note(f"{deed} (pressed {ok}): on the server {before} -> {now}; numbers {numbers()} against {real()}; said {said}"); d.a.shot(f"part-{deed}")
        check("$seen" not in before[0], f"{deed}: the letter was unread", before); check(said, f"{deed}: it was refused", said)
        check(now == before, f"{deed}: refused whole, not by half", (before, now)); same(numbers, real(), f"{deed}: the numbers are the server's", 20)
    d.quit()
sys.exit(kit.run([]))
