"""A letter that was just let be, and that the server does not have yet, is moved, archived, starred, deleted and taken back like any other:
without a line, over a kill so many ms after the click, and while it is being filed (317).
  RUN=on_its_way.py tests/app/withdraw.sh [offline | online | undone | clicked] [ms ...]"""
import sys
sys.dont_write_bytecode = True
args, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting, let_be
from kit import *
from desks import ana, beka, body
from posting import outbox, reset
from let_be import doubtful, sent_there

TIMES = [int(x) for x in args if x.isdigit()] or [0, 5, 15, 50, 200, 1000]
KINDS = [x for x in args if not x.isdigit()] or ["offline", "undone", "clicked", "online"]
HOLD = 13  # seconds in which a deletion can be taken back, and one more
def at_beka(w): return sum(w in body(x) for x in beka.emails(full=True))
def here(d, s): return [(e["jid"][:1], e["where"], "star" in e["flags"]) for e in d.a.emails(s)]
def there(s): return [(ana.where(s), "$flagged" in x["keywords"]) for x in sent_there(s)]
def offline(d): d.line.set("cut"); until(lambda: d.a.model("none")["accounts"][0]["state"] != 0, 40)
def online(d): d.line.set("on"); until(lambda: d.a.model("none")["accounts"][0]["state"] == 0, 60); d.quiet(60); time.sleep(2)
def ready():
    d = posting.A
    if not any(b["name"] == "House" for b in ana.boxes()): d.do('do box-new "ana@example.org::House"'); becomes(lambda: ana.box("House"), "a mailbox is made", 20)
    reset(); return d
# what is done: the command, where it lies afterwards here, and on the server; None: nowhere
DEEDS = {"move": ('do move "{}" ana@example.org/House', ["House"], False), "archive": ('do archive "{}"', ["archive"], False), "delete": ('do trash "{}"', ["trash"], False),
         "star": ('do star "{}"', ["sent"], True), "good": (None, None, False)}
def deed(d, s, what, answer=True):
    lines = [f'do trash "{s}"', f'do trash "{s}"'] if what == "good" else [DEEDS[what][0].format(s)]
    if answer: d.do(*lines)
    else: d.a.p.stdin.write(("\n".join(lines) + "\n").encode()); d.a.p.stdin.flush()  # killed without waiting for the answer
def told(d, s, w, before, wants, what):
    """here and on the server it lies in one of these places, once; it went to nobody"""
    becomes(lambda: there(s) in wants, f"{what}: on the server it lies where it was put", 30)
    got = there(s)
    check(got in wants and at_beka(w) == before, f"{what}: once, and sent to nobody", (got, wants, at_beka(w), before))
    same(lambda: sorted(x[1] for x in here(d, s)), sorted(x[0] for x in got), f"{what}: here the same", 20)
    check(not d.a.model("none")["accounts"][0]["error"], f"{what}: no complaint", d.a.model("none")["accounts"][0]["error"])
    same(lambda: outbox(d), [], f"{what}: nothing is left in the outbox", 5)
def wanted(what): _, box, star = DEEDS[what]; return [(box, star)] if box else []

@test("317")
def offline_and_killed():
    """Without a line: let be, done, dead after so many ms; started without a line, and then with one"""
    d = ready()
    for i, ms in enumerate(TIMES):
        what = list(DEEDS)[i % 5]; name = f"{what} {ms}"
        s, w = doubtful(d, f"Way {name}", f"way{what}{ms}")
        if not s: return
        before = at_beka(w); offline(d)
        d.do(f"let-be {s}")
        check(here(d, s) == [("#", ["sent"], False)], f"{name}: it lies in Sent, on its way", here(d, s))
        deed(d, s, what, False); time.sleep(ms / 1000); d.kill(); d.start(False); time.sleep(3)
        now = here(d, s); done = [x[1:] for x in now] == wanted(what)
        # The click may have come too late. Deleting for good waits for second thoughts: with a sudden end it is not done, and it lies in the trash
        check(done or [x[1:] for x in now] in ([(["sent"], False)], [(["trash"], False)] if what == "good" else None), f"{name}: after the kill it is as it was, or done", now)
        note(f"{name}: {'done' if done else 'not done'}, {now}")
        if not done and what != "good": deed(d, s, what)
        online(d)
        told(d, s, w, before, [wanted(what)] if what != "good" else [[(["trash"], False)], [(["sent"], False)]], name)
        d.quit(); d.start(); d.quiet(40); time.sleep(1)
        check(there(s) in ([wanted(what)] if what != "good" else [[(["trash"], False)], [(["sent"], False)]]), f"{name}: a restart changes nothing", there(s))

@test("317")
def online_and_killed():
    """With a line, while it is being filed: dead after so many ms, in the middle of whatever is going on"""
    d = ready()
    for i, ms in enumerate(TIMES):
        what = ("move", "archive", "delete", "star")[i % 4]; name = f"with a line, {what} {ms}"
        s, w = doubtful(d, f"On {what} {ms}", f"on{what}{ms}")
        if not s: return
        before = at_beka(w)
        d.a.p.stdin.write(f"let-be {s}\n".encode()); deed(d, s, what, False)
        time.sleep(ms / 1000); d.kill(); d.start(); d.quiet(60); time.sleep(2)
        if outbox(d): d.do(f"let-be {s}"); d.quiet(40); time.sleep(1); note(f"{name}: dead before it was let be")
        got = there(s); note(f"{name}: {got}")
        check(got in (wanted(what), [(["sent"], False)]), f"{name}: once, as it was or done", got)
        if got != wanted(what): deed(d, s, what); d.quiet(30)
        told(d, s, w, before, [wanted(what)], name)

@test("317")
def undone():
    """The way back: before the server has it, after it has it, and over the moment in which it gets it"""
    d = ready()
    for when in ("before", "after"):
        s, w = doubtful(d, f"Back {when}", f"back{when}")
        if not s: return
        before = at_beka(w); offline(d); d.do(f"let-be {s}"); deed(d, s, "move"); deed(d, s, "star")
        if when == "after": online(d); told(d, s, w, before, [[(["House"], True)]], "put into House")
        d.do("cmd undo", "wait 100", "cmd undo", "wait 200")
        check([x[1:] for x in here(d, s)] == [(["sent"], False)], f"{when}: undone twice, it lies in Sent", here(d, s))
        if when == "before": online(d)
        else: d.quiet(20)
        told(d, s, w, before, [[(["sent"], False)]], f"undone {when}")
    # Deleted for good, and it reaches the server within the time for second thoughts
    s, w = doubtful(d, "Good", "good")
    if not s: return
    before = at_beka(w); offline(d); d.do(f"let-be {s}"); deed(d, s, "good"); check(not here(d, s), "deleted for good it is out of sight", here(d, s))
    d.line.set("on"); becomes(lambda: there(s), "the server gets it meanwhile", 30); time.sleep(1)
    check(not here(d, s), "it does not come back by itself", here(d, s))
    if time.time(): d.do("cmd undo", "wait 200")
    back = here(d, s); note(f"undone: {back}")
    if back: told(d, s, w, before, [[(["trash"], False)]], "taken back from there"); deed(d, s, "delete")
    time.sleep(HOLD); d.quiet(30); time.sleep(1)
    check(there(s) == [] and not here(d, s), "deleted for good once more, it is gone", (there(s), here(d, s)))

@test("317")
def clicked():
    """As a person does it: in the letter and in the list, without a line; with its words and its file afterwards"""
    d = ready(); s, w = doubtful(d, "By hand", "byhand")
    if not s: return
    before = at_beka(w); offline(d)
    d.do("cmd go-inbox", "wait 200", "cmd go-sent", "wait 500", f'click "To beka@example.org, {s}"', "wait 900", 'click "Let it be" button', "wait 500")
    d.a.shot("way-let-be"); check(not outbox(d), "it is let be", outbox(d))
    d.do("cmd archive", "wait 700"); d.a.shot("way-archived")
    check(not d.tell('expect "Not sent yet"')[0], "nothing says that it cannot be done")
    same(lambda: [x[1] for x in here(d, s)], [["archive"]], "E puts it into the archive", 5)
    d.do("key ctrl+z", "wait 500"); same(lambda: [x[1] for x in here(d, s)], [["sent"]], "Ctrl+Z puts it back", 5)
    d.do("cmd go-sent", "wait 400", f'click "To beka@example.org, {s}"', "wait 700", "cmd delete", "wait 600")
    same(lambda: [x[1] for x in here(d, s)], [["trash"]], "Delete puts it into the trash", 5)
    d.do(f'do move "{s}" ana@example.org/House', "wait 200", 'click "House" treeitem', "wait 500", f'click "To beka@example.org, {s}"', "wait 900"); d.a.shot("way-house-offline")
    online(d); told(d, s, w, before, [[(["House"], False)]], "by hand"); time.sleep(1); d.a.shot("way-house-online")
    e = sent_there(s)[0]; check([f["size"] for f in e["attachments"]] == [40000] and w in body(e), "with its words and its file", e["attachments"])
    m = d.a.email(s); why = d.tell('expect "Reply to beka@example.org"')
    check(m["jid"][:1] != "#" and m["body"] == 2 and why[0], "the letter that is open stays open, with the server's words", (m, why))

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__" and any(t[0].__name__.startswith(k) for k in KINDS)]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
