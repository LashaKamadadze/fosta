"""438 to 441, by somebody who did not write them: of two shared mailboxes one is taken back (its letters are gone everywhere, from the disk too, also when the
program is killed at that moment) and given again (they are back without a restart); what is done just then is told and undone; several letters with different
rights, in every order: the question and the message name the number that goes.   RUN=../audit/given_and_taken.py tests/app/withdraw.sh"""
import itertools, os, sys, time
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
ALL = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}
LOOK = {"mayReadItems": True}
def share(ids, name, r): beka.ask("Mailbox/set", update={ids[name]: {"shareWith": {ana.id: r}} if r else {"shareWith": {}}})
def put(ids, name, *subjects):
    for s in subjects: deliver("beka", s, text=f"Words of {s.replace(' ', '')}.\n"); until(lambda: beka.email(s), 20); beka.ask("Email/set", update={beka.email(s)["id"]: {"mailboxIds": {ids[name]: True}}})
def boxes(*names): return {n: beka.ask("Mailbox/set", create={"x": {"name": n}})["created"]["x"]["id"] for n in names}
def without_a_line(d, here):
    """What lies on the disk: the program started with no connection at all"""
    d.quit(); d.line.set("cut"); d.start(wait=False); time.sleep(2.5); got = here(); d.quit(); d.line.set("on"); d.start(); return got
@test("438", "439", "440")
def taken_and_given():
    ids = boxes("Every", "Keep", "Add"); d = desks.Desk("given"); [share(ids, n, ALL) for n in ids]
    put(ids, "Every", *(f"Gone {i}" for i in range(1, 7))); put(ids, "Keep", "Stays 1", "Stays 2"); deliver("ana", "Own 1")
    here = lambda: sorted(e["subject"] for e in d.a.emails() if e["subject"].startswith(("Gone", "Stays"))); every = [f"Gone {i}" for i in range(1, 7)]; keep = ["Stays 1", "Stays 2"]
    same(here, every + keep, "all are here", 70); d.do('click "Every" treeitem', "wait 300", 'click "Outside, Gone 1" listitem', "wait 900"); d.quiet(); time.sleep(1); was = without_a_line(d, here); check(was == every + keep, "(without a line all of them are shown, from the disk)", was)
    said = lambda: [x["error"] for x in d.a.model("none")["accounts"] if x["error"]]
    for how in ("runs on", "is killed", "is closed"):
        t = time.time(); share(ids, "Every", None)
        if how == "is closed": d.quit(); d.start()
        else: d.do("cmd refresh")
        if how == "is killed": time.sleep(.4); d.kill(); d.start()
        same(here, keep, f"{how}: taken back, its letters are gone, the others stay", 75); note(f"{how}: gone after {time.time() - t:.0f} s")
        for place in (("cmd go-all",), ('click "Today" treeitem',), ("key /", "type Gone", "key enter")): d.do("cmd go-inbox", "wait 100", *place, "wait 700"); check(not d.tell('expect "Outside, Gone 2" listitem')[0], f"{how}: not in {place[-2] if len(place) > 1 else place[0]}"); d.tell("key esc")
        d.a.shot("given-" + how.split()[-1]); left = without_a_line(d, here); check(left == keep, f"{how}: nor on the disk", left); same(here, keep, f"{how}: nor after a restart", 10)
        share(ids, "Every", ALL); d.do("cmd refresh"); same(here, every + keep, f"{how}: given again, all are back without a restart", 75)
        d.do('click "Every" treeitem', "wait 500"); check(d.tell('expect "Outside, Gone 2" listitem')[0], f"{how}: and in the list"); same(lambda: next(b["total"] for b in d.a.model("none")["boxes"] if b["name"] == "Every"), 6, f"{how}: and the number is right", 20)
    # Moved just after it was taken back
    for n in range(3):
        for go in range(5):
            share(ids, "Every", ALL); d.do("cmd refresh"); same(here, every + keep, "all are here again", 75); d.quiet(); time.sleep(1)
            d.do("key esc", 'click "Every" treeitem', "wait 400", "hold ctrl", 'click "Outside, Gone 4" listitem', 'click "Outside, Gone 5" listitem', "hold", "wait 200"); d.line.set(1); share(ids, "Every", None)
            d.tell("key v"); d.tell("wait 200"); d.tell("type Add"); d.tell("wait 200"); d.tell("key enter"); d.tell("wait 100"); there = [x.lower() for x in (d.a.email("Gone 4") or {}).get("where") or []]
            if there == ["add"]: break
            d.line.set("on"); d.tell("key esc"); d.tell("key esc"); time.sleep(3)
        check(there == ["add"], "it was done here first", there); d.line.set("on"); got = until(lambda: [x for x in said() if "no longer shared" in x or "does not allow" in x], 40); d.a.shot(f"given-moved-{n}")
        check(got, "that it was refused is said", said()); same(here, keep, "and what is no longer shared is not shown as moved", 60); check(beka.where("Gone 4") == ["Every"], "on the server they lie where they lay", beka.where("Gone 4"))
        d.tell('click "Close" button'); note(f"said: {got}")
    d.quit()
@test("441", "380")
def in_every_order():
    ids = boxes("Look", "All rights"); d = desks.Desk("order"); share(ids, "Look", LOOK); share(ids, "All rights", ALL)
    kinds = {"L": "Look", "E": "All rights"}; toasts = lambda: [x for x in (d.a.tell("names alert")[1], d.a.tell("names status")[1]) if x]
    for k, order in part((k, o) for k, o in enumerate(itertools.permutations("LEEM", 4)) if o not in list(itertools.permutations("LEEM", 4))[:k]):
        subs = []
        for j, c in enumerate(order):
            s = f"Order {k} {j} {c}"; subs.append(s)
            if c == "M": deliver("ana", s); until(lambda: ana.email(s), 20)
            else: put(ids, kinds[c], s)
            time.sleep(1.1)  # the order of the list is that of the time
        until(lambda: all(d.a.email(s) for s in subs), 70); d.do("key esc", "cmd go-all", "wait 500", "hold ctrl", *(f'click "Outside, {s}" listitem' for s in subs), "hold", "wait 200", "key delete", "wait 500"); d.a.shot(f"order-{k}-asks")
        q = [n for n in range(1, 5) if d.tell(f'expect "Delete {n} letter{"s" if n > 1 else ""} for good?"')[0]]; d.tell('click "Delete" button'); d.tell("wait 500"); d.a.shot(f"order-{k}-after"); d.quiet()
        mine = next(s for s in subs if s.endswith("M")); es = [s for s in subs if s.endswith("E")]; l = next(s for s in subs if s.endswith("L"))
        gone = until(lambda: ana.where(mine) == ["trash"] and not any(beka.email(s) for s in es), 45); note(f"{''.join(order)}: asked for {q}, own {ana.where(mine)}, all rights {[beka.where(s) for s in es]}, read only {beka.where(l)}")
        check(gone and beka.where(l) == ["Look"], f"{''.join(order)}: what may go goes, what may not stays", (ana.where(mine), [beka.where(s) for s in es], beka.where(l))); check(q == [2], f"{''.join(order)}: the question names the two that go for good", q)
    d.quit()
@test("442")
def in_two_mailboxes():
    """A letter that lies in a shared mailbox with every right, and in the owner's inbox, which is not shared: opening it says nothing; what the server refuses says why;
    deleted for good it leaves the shared one and stays with the owner"""
    ids = boxes("Both"); share(ids, "Both", ALL); d = desks.Desk("both"); inbox = beka.box(role="inbox")["id"]
    for s in ("Double 1", "Double 2"): put(ids, "Both", s); beka.ask("Email/set", update={beka.email(s)["id"]: {f"mailboxIds/{inbox}": True}})
    until(lambda: d.a.email("Double 2"), 70); said = lambda: [x["error"] for x in d.a.model("none")["accounts"] if x["error"]]; d.do("cmd refresh"); time.sleep(3)
    d.do('click "Both" treeitem', "wait 400", 'click "Outside, Double 1" listitem', "wait 3500"); d.quiet(); time.sleep(2); d.a.shot("both-open"); note(f"opened: said {said()}, read here {'seen' in d.a.email('Double 1')['flags']}, there {'$seen' in beka.keywords('Double 1')}")
    check(not said(), "only opening it brings no word of a refusal", said())
    d.do("key s", "wait 300"); d.quiet(); time.sleep(4); d.a.shot("both-star"); there, here = "$flagged" in beka.keywords("Double 1"), "star" in str(d.a.email("Double 1")["flags"]); note(f"a star: there {there}, here {here}, said {said()}"); check(here == there and (there or any("another mailbox" in x for x in said())), "a star: here as there, and a refusal says why", (here, there, said()))
    d.tell('click "Close" button'); d.do("wait 500", 'click "Outside, Double 2" listitem', "wait 600", "key delete", "wait 400"); d.a.shot("both-asks"); d.tell('click "Delete" button'); d.quiet()
    same(lambda: beka.where("Double 2"), ["inbox"], "deleted for good it leaves the shared mailbox, and the owner keeps his", 45); check(until(lambda: not d.a.email("Double 2"), 20), "and it is gone here", d.a.email("Double 2")); d.a.shot("both-end"); d.quit()
kit.tests[:] = [t for t in kit.tests if not names or any(n in t[0].__name__ for n in names)]
sys.exit(kit.run([]))
