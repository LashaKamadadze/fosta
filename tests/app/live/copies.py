"""A letter that lies in several mailboxes, on two computers, each with a line of its own: whatever is done in one mailbox, it stays in those that
nobody touched, on the server. Found by "chaos" for 314.
  RUN=copies.py tests/app/withdraw.sh [part of a test's name ... | copies:SEED:ROUNDS:STEPS]"""
import sys
ARGS, sys.argv[1:] = sys.argv[1:], []
sys.dont_write_bytecode = True
import desks, kit, random
from kit import *
from desks import ana

HOLD = 13  # seconds in which a deletion can be taken back, and one more
A = B = None
NAMES = {"trash": None, "junk": None}
def where(s): return ana.where(s)
def server_has(s, want, seconds=20): return until(lambda: where(s) == sorted(want), seconds)
def path(box): return f"ana@example.org/{NAMES.get(box) or box}"
def fresh(s):
    deliver("ana", s, f"The words of {s}.\n")
    return check(until(lambda: A.a.email(s) and B.a.email(s), 80), f"{s} is on both computers") or stuck()
def stuck():
    for d in (A, B): note(f"{d.name}: {json.dumps(d.a.model('none')['accounts'][0])[:300]}, pending {d.a.pending()}, line {d.line.how}, {len(d.line.pairs)} connections\n" + "\n".join("        " + l[:200] for l in d.a.tail(6000).splitlines()[-25:]))
    return False
def put(s, *boxes):
    """Made so on the server, as a third computer would, and seen by both"""
    ids = {b["role"] or b["name"]: b["id"] for b in ana.boxes()}
    ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ids[b]: True for b in boxes}}})
    return check(until(lambda: all(d.a.email(s) and d.a.email(s)["where"] == sorted(boxes) for d in (A, B)), 80), f"{s} lies in {', '.join(boxes)} for both", [d.a.email(s) and d.a.email(s)["where"] for d in (A, B)]) or stuck()
def go(d, box, s=None):
    label = {"inbox": "Inbox", "trash": "Trash", "junk": "Spam", "archive": "Archive"}.get(box, box)
    d.tell("key esc"); d.do(f'click "{label}" treeitem', "wait 250")
    return d.tell(f'click "Outside, {s}"')[0] and d.tell("wait 300")[0] if s else True
def sure(d): # the question, when there is one: the button in the bar has the same name
    if d.tell('expect "Delete this letter for good?"')[0]: d.do('click "Delete" button')
def for_good(d): d.do("cmd delete-forever", "wait 200"); sure(d)
def empty(d, box): d.do(f'do box-empty "{path(box)}"')
def cut(d): d.line.set("cut"); until(lambda: d.a.model("none")["accounts"][0]["state"] != 0, 40)
def back(d): d.line.set("on"); until(lambda: d.a.model("none")["accounts"][0]["state"] == 0, 40); d.a.quiet(40); time.sleep(1)

@test()
def two_with_mailboxes():
    global A, B
    A, B = desks.Desk("left"), desks.Desk("right")
    for n in ("House", "Receipts", "Third"): A.do(f'do box-new "ana@example.org::{n}"')
    fresh("First"); A.do('do archive "First"'); until(lambda: ana.box(role="archive"), 20)
    for r in NAMES: NAMES[r] = ana.box(role=r)["name"]
    becomes(lambda: all(n in [b["name"] for b in B.a.model("none")["boxes"]] for n in ("House", "Receipts", "Third")), "both know the mailboxes", 30)

@test("314")
def rescued_on_the_other_one():
    """Destroyed on the left by what the left one knew; taken out of the trash or the spam on the right meanwhile"""
    n = 0
    for box in ("junk", "trash"):
        for how in ("emptied without a line", "emptied, rescued within the time for undoing", "for good without a line", "for good, rescued within the time"):
            for rescue in ("copy", "move"):
                n += 1; s = f"Rescue {n}"
                if not (fresh(s) and put(s, box)): continue
                if "without a line" in how: cut(A)
                if how.startswith("emptied"): empty(A, box)
                else: go(A, box, s); for_good(A)
                time.sleep(1.5)
                B.do(f'do {rescue} "{s}" ana@example.org/House'); until(lambda: "House" in (where(s) or []), 15)
                time.sleep(HOLD); back(A); time.sleep(2)
                w = where(s)
                check(w and "House" in w, f"{box}: {how}, {rescue} on the right: it is in House", w)

@test("314")
def rescued_in_other_ways():
    """Not copied or moved but snoozed, archived, answered from All mail, put into two, by a rule, or rescued at the last moment, right when the order goes; many at once; with the
    program ended or killed while the order waits; and rescued by another program that knows nothing of us"""
    ids = {b["role"] or b["name"]: b["id"] for b in ana.boxes()}
    def third(s, *boxes): ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ids[b]: True for b in boxes}}})
    ways = {"snoozed": lambda s: B.do(f'do snooze "{s}" 3600'), "archived": lambda s: B.do(f'do archive "{s}"'),
            "into House and Receipts": lambda s: B.do(f'do move "{s}" ana@example.org/House', f'do copy "{s}" ana@example.org/Receipts'),
            "not spam": lambda s: B.do(f'do move "{s}" {path("inbox") if "inbox" in NAMES else "ana@example.org/" + ana.box(role="inbox")["name"]}'),
            "by another program": lambda s: third(s, "House"), "by another program, still in the trash": lambda s: third(s, "House", "trash")}
    for n, (way, do) in enumerate(ways.items()):
        s = f"Way {n}"
        if not (fresh(s) and put(s, "trash")): continue
        empty(A, "trash"); time.sleep(2); do(s); time.sleep(1); had = where(s); time.sleep(HOLD + 2); A.a.quiet(30); time.sleep(1); w = where(s)
        check(w and set(had) - {"trash"} <= set(w), f"{way}: it stays", (had, w))
    # At the very moment at which the order goes out
    for n, at in enumerate((11.6, 11.8, 11.9, 11.95, 12, 12.02, 12.05, 12.1)):
        s = f"Moment {n}"
        if not (fresh(s) and put(s, "trash")): continue
        empty(A, "trash"); t = time.time(); time.sleep(max(0, at - .02 - (time.time() - t)))
        try: third(s, "House"); saved = True
        except Exception: saved = where(s) is not None
        saved = saved and where(s) is not None; time.sleep(3); A.a.quiet(20); w = where(s)
        note(f"rescued {at} s after: {'the server took it' if saved else 'too late'}, then {w}"); check(not saved or w == ["House"], f"rescued {at} s after: what the server took stays", w)
    # Forty at once, half of them rescued; and the program ends or dies meanwhile
    for how in ("runs on", "ended", "killed"):
        many = [f"Many {how} {i}" for i in range(40)]
        made = ana.ask("Email/set", create={f"c{i}": {"mailboxIds": {ids["trash"]: True}, "keywords": {"$seen": True}, "from": [{"email": "outside@example.net"}], "subject": s, "bodyValues": {"t": {"value": s}}, "textBody": [{"partId": "t", "type": "text/plain"}]} for i, s in enumerate(many)})
        jid = {s: made["created"][f"c{i}"]["id"] for i, s in enumerate(many)}
        until(lambda: len([e for e in A.a.emails() if e["subject"] in jid]) == 40, 40); empty(A, "trash"); time.sleep(3)
        ana.ask("Email/set", update={jid[s]: {"mailboxIds": {ids["House"]: True}} for s in many[::2]})
        if how == "ended": A.quit(); time.sleep(1); A.start()
        if how == "killed": time.sleep(8); A.kill(); A.start()
        time.sleep(HOLD + 3); A.a.quiet(40); time.sleep(2)
        left = {e["id"] for e in ana.ask("Email/get", ids=list(jid.values()), properties=["id"])["list"]}
        check(all(jid[s] in left for s in many[::2]), f"{how}: all twenty that were rescued are there", sum(jid[s] in left for s in many[::2]))
        note(f"{how}: of the twenty others {sum(jid[s] in left for s in many[1::2])} are left")
        if left: ana.ask("Email/set", destroy=list(left)); time.sleep(2)

@test("314")
def a_mailbox_is_deleted():
    """A whole mailbox is deleted on the left, while on the right letters are put into it, moved out of it, and copied; and a mailbox is made inside of it"""
    for n, how in enumerate(("within the time for undoing", "without a line")):
        box = f"Doomed{n}"; A.do(f'do box-new "ana@example.org::{box}"'); until(lambda: ana.box(box) and box in [b["name"] for b in B.a.model("none")["boxes"]], 60)
        names = {k: f"Box {n} {k}" for k in ("was in", "is copied", "goes out", "comes in", "comes in later")}
        for k, s in names.items(): fresh(s); put(s, "inbox" if k.startswith("comes") else box)
        if n: cut(A)
        A.do(f'do box-delete "ana@example.org/{box}"'); time.sleep(2)
        B.do(f'do copy "{names["is copied"]}" ana@example.org/House', f'do move "{names["goes out"]}" ana@example.org/House', f'do move "{names["comes in"]}" ana@example.org/{box}'); time.sleep(5)
        B.do(f'do move "{names["comes in later"]}" ana@example.org/{box}'); time.sleep(HOLD - 3 if not n else 3)
        back(A); time.sleep(6); B.a.quiet(30); time.sleep(3)
        w = {k: where(s) for k, s in names.items()}; note(f"{how}: {w}, the mailbox {'is there' if ana.box(box) else 'has gone'}, left says {A.a.model('none')['accounts'][0]['error']!r}")
        check(all(w.values()), f"{how}: no letter is gone altogether", w)
        check(w["is copied"] and "House" in w["is copied"] and w["goes out"] and "House" in w["goes out"], f"{how}: what lies in House stays there", w)

@test("314")
def both_take_it_out():
    """In two mailboxes; the left one takes it out of the first without a line, the right one out of the second. Each was told that it is still in the other"""
    for n, (left, right) in enumerate((("cmd delete", "cmd delete"), ("good", "cmd delete"), ("cmd delete", "good"))):
        s = f"Between {n}"
        if not (fresh(s) and put(s, "House", "Receipts")): continue
        cut(A); go(A, "House", s); for_good(A) if left == "good" else A.do(left)
        go(B, "Receipts", s); for_good(B) if right == "good" else B.do(right)
        time.sleep(HOLD); back(A); time.sleep(3)
        w = where(s); note(f"{left}, {right}: {w}, left says {A.a.email(s) and A.a.email(s)['where']}, right {B.a.email(s) and B.a.email(s)['where']}, error {A.a.model('none')['accounts'][0]['error']!r}")
        check(w, f"{left} and {right}: it is not gone altogether", w)

@test("314")
def a_conversation_is_deleted():
    """Two letters of theirs and an answer of ours; the last of theirs lies in House as well. Delete in a mailbox takes only what lies there, and only out of there; in the
    views across mailboxes it takes the whole conversation. Undo brings each back to where it was"""
    views = ("inbox", "House", "sent", "All mail", "search", "Starred", "label")
    if not A.tell('do label-new "Tag"')[0]: note("no label")
    for n, view in enumerate(views):
        k = f"Talk{n}"; one = deliver("ana", k, "The first one.\n", headers={"Message-ID": f"<t{n}a{os.getpid()}@example.net>"})
        until(lambda: A.a.email(k), 25)
        ids = {b["role"] or b["name"]: b["id"] for b in ana.boxes()}
        first = f"t{n}a{os.getpid()}@example.net"; ours, third = f"t{n}b{os.getpid()}@example.org", f"t{n}c{os.getpid()}@example.net"
        def make(mid, frm, to, boxes, refs, text, kw):
            r = ana.ask("Email/set", create={"x": {"mailboxIds": {ids[b]: True for b in boxes}, "keywords": {x: True for x in kw}, "from": [{"email": frm}], "to": [{"email": to}], "subject": "Re: " + k, "messageId": [mid], "inReplyTo": [refs[-1]],
                "references": refs, "bodyValues": {"t": {"value": text}}, "textBody": [{"partId": "t", "type": "text/plain"}]}}); return r["created"]["x"]["id"]
        i2 = make(ours, "ana@example.org", "outside@example.net", ["sent"], [first], "Ours.", ["$seen"])
        i3 = make(third, "outside@example.net", "ana@example.org", ["inbox", "House"], [first, ours], "The third one.", [])
        i1 = ana.email(k)["id"]; every = [i1, i2, i3]
        if not check(until(lambda: len([e for e in A.a.emails() if e["jid"] in every]) == 3, 25), f"{view}: the three are here"): continue
        if view == "Starred": A.do(f'do star "{k}"')
        if view == "label": A.do(f'do label "{k}" Tag')
        names = {b["id"]: b["role"] or b["name"] for b in ana.boxes()}
        def lies(): r = {e["id"]: sorted(names[b] for b in e["mailboxIds"]) for e in ana.ask("Email/get", ids=every, properties=["id", "mailboxIds"])["list"]}; return [r.get(i) for i in every]
        time.sleep(1); before = lies()
        A.tell("key esc"); A.tell("key esc")
        if view == "search": A.do("key /", "wait 200", "key ctrl+a", f"type {k}", "key enter", "wait 600")
        elif view == "label": A.do('click "Tag" treeitem', "wait 400")
        else: A.do({"inbox": "cmd go-inbox", "sent": "cmd go-sent", "All mail": "cmd go-all", "Starred": "cmd go-starred"}.get(view, f'click "{view}" treeitem'), "wait 400")
        row = next((x for x in ("Outside, me, ", "Outside, ", "outside@example.net, me, ", "outside@example.net, ", "To outside@example.net, ") if A.tell(f'click "{x}{k}" listitem')[0] or A.tell(f'click "{x}Re: {k}" listitem')[0]), None)
        if not check(row, f"{view}: its row is there"): A.a.shot(f"copies-talk-{n}"); continue
        A.do("wait 400"); A.a.shot(f"copies-talk-{n}a"); A.do("cmd delete", "wait 300"); A.a.shot(f"copies-talk-{n}b"); sure(A); time.sleep(3); after = lies()
        note(f"{view}: {before} -> {after}")
        want = {"inbox": [["trash"], ["sent"], ["House"]], "House": [["inbox"], ["sent"], ["inbox"]], "sent": [["inbox"], ["trash"], ["House", "inbox"]]}.get(view, [["trash"]] * 3)
        check(after == want, f"{view}: goes where it should", (after, want))
        A.do("cmd undo"); time.sleep(3); check(lies() == before, f"{view}: undone, all is as it was", (lies(), before))
        time.sleep(1); ana.ask("Email/set", destroy=every); until(lambda: not [e for e in A.a.emails() if e["jid"] in every], 15); A.tell("key esc"); A.tell("key esc")

@test("push")
def heard_after_a_broken_line():
    """The line was away for a while and is back, the program says that it is connected: how long until it hears of a new letter"""
    late = []
    for i, away in enumerate((2, 8, 20, 45, 8, 8, 20)):
        A.line.set("cut"); time.sleep(away); A.line.set("on"); t = time.time()
        ok = until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 90); up = time.time() - t; time.sleep(1)
        s = f"Late {i}"; t = time.time(); deliver("ana", s); got = until(lambda: A.a.email(s), 120)
        late.append((away, round(up, 1), round(time.time() - t, 1) if got else ">120")); note(f"away {away} s: connected after {up:.1f} s, a letter is heard after {late[-1][2]} s")
    check(all(type(x[2]) is float and x[2] < 15 for x in late), "a new letter is heard within 15 s", late)

# ── At random ───────────────────────────────────────────────────
ALL = ("inbox", "House", "Receipts", "Third", "archive", "trash", "junk")
def session(seed, steps, two):
    """Four letters, things done in one mailbox after the other as a person does them, now and then without a line. The tally: a mailbox into which
    a letter was put, and in which nobody has done anything to it since, still has it"""
    r, log, kept = random.Random(seed), [], {}  # kept: letter: the mailboxes that nobody touched since
    names = [f"R{seed}n{i}" for i in range(4)]
    for s in names:
        if not fresh(s): return False
        kept[s] = {"inbox"}
        if r.random() < .8:
            some = r.sample([b for b in ALL if b not in ("trash", "junk")], r.choice((1, 2, 2, 3)))
            put(s, *some); kept[s] = set(some)
        if r.random() < .3: put(s, "trash"); kept[s] = {"trash"}
    HERE = {"archive": {"inbox", "junk"}}
    undo = {A: None, B: None}  # what was so before this one's last deed
    def touch(d, s, boxes): undo[d] = {k: set(v) for k, v in kept.items()}; kept[s] -= set(boxes)
    def step(i):
        d = r.choice((A, B)) if two else A
        s = r.choice(names); e = d.a.email(s)
        what = r.choices(("copy", "delete", "good", "move", "archive", "empty", "junk", "everywhere", "undo", "line", "wait", "snooze", "label"), (22, 14, 7, 10, 7, 6, 4, 3, 10, 9 if two else 3, 8, 3, 3))[0]
        if what == "line": how = r.choice(("on", "on", "cut")); d.line.set(how); log.append(f"{i} {d.name}'s line {how}"); return
        if what == "wait": t = r.choice((.5, 2, HOLD)); time.sleep(t); log.append(f"{i} {t} s"); return
        if what == "undo":
            if undo[d] is None: return
            d.tell("key esc"); d.do("cmd undo"); log.append(f"{i} {d.name} undoes"); 
            for k in kept: kept[k] &= undo[d][k] & set((d.a.email(k) or {"where": []})["where"])  # it may be an older deed that is undone: what is shown afterwards counts
            undo[d] = None; return
        if what == "empty":
            box = r.choice(("trash", "junk")); inside = [k for k in names if d.a.email(k) and box in d.a.email(k)["where"]]
            undo[d] = {k: set(v) for k, v in kept.items()}
            for k in names: kept[k] -= {box}
            empty(d, box); log.append(f"{i} {d.name} empties {box} with {inside}"); return
        if not e or not e["where"]: return
        here = r.choice(e["where"])
        if what == "copy":
            to = r.choice([b for b in ("House", "Receipts", "Third", "inbox", "trash", "junk")])
            if to in e["where"]: return
            touch(d, s, ("trash", "junk") if to not in ("trash", "junk") else ()); d.do(f'do copy "{s}" {path(to) if to in NAMES else "ana@example.org/" + (ana.box(role=to) or {"name": to})["name"]}'); time.sleep(.3)
            if to in (d.a.email(s) or {"where": []})["where"]: kept[s].add(to) if to not in ("trash", "junk") else None
            log.append(f"{i} {d.name} copies {s} {e['where']} to {to}"); return
        if what in ("everywhere", "junk", "label", "snooze"):
            if what == "label": log.append(f"{i} {d.name} stars {s}"); d.do(f'do star "{s}"'); return
            touch(d, s, ALL if what != "snooze" else ("inbox", "archive", "trash", "junk"))
            d.do({"everywhere": f'do trash "{s}"', "junk": f'do junk "{s}" on', "snooze": f'do snooze "{s}" 5'}[what]); log.append(f"{i} {d.name}: {what} {s} {e['where']}"); return
        if not go(d, here, s): log.append(f"{i} {d.name}: {s} is not in {here}, though {e['where']}"); return
        touch(d, s, {here} | (HERE["archive"] if what == "archive" else set()))
        if what == "delete": d.tell("cmd delete"); d.tell("wait 200"); sure(d) if here == "trash" else None
        elif what == "good": for_good(d)
        elif what == "archive": d.tell("cmd archive")
        else:
            to = r.choice([b for b in ("House", "Receipts", "Third") if b != here]); d.tell("cmd move"); d.tell("wait 250"); d.tell(f"type {to}"); d.tell("wait 150"); d.tell("key enter"); d.tell("wait 200")
            if to in (d.a.email(s) or {"where": []})["where"]: kept[s].add(to)
            what += f" to {to}"
        d.tell("wait 200"); log.append(f"{i} {d.name} in {here}: {what} {s} {e['where']}, now {(d.a.email(s) or {'where': None})['where']}")
    for i in range(steps):
        n = len(log); step(i)
        if len(log) > n: log[-1:] = [log[-1] + "   | " + "; ".join(f"{k[-2:]} L{(A.a.email(k) or {'where': None})['where']} R{(B.a.email(k) or {'where': None})['where']} S{where(k)} kept{sorted(kept[k])}" for k in names)] if log else []
    for d in (A, B): back(d)
    time.sleep(HOLD + 1)
    for d in (A, B): d.a.quiet(30)
    time.sleep(2)
    # With two computers the order in which things reach the server is not the order in which they were done: there only what is gone altogether counts
    lost = {s: (sorted(kept[s] - set(where(s) or [])), where(s)) for s in names if kept[s] - set(where(s) or []) and not (two and where(s))}
    ok = check(not lost, f"seed {seed}: every letter lies where nobody touched it", (lost, [x for x in log if any(s in x for s in lost) or "line" in x or "empt" in x or "undo" in x]))
    agree = until(lambda: all((d.a.email(s) or {"where": None})["where"] == where(s) for d in (A, B) for s in names), 15)
    ok &= check(agree, f"seed {seed}: both computers say what the server says", {s: (where(s), [(d.a.email(s) or {"where": None})["where"] for d in (A, B)]) for s in names})
    if not ok:
        with open(f"{os.environ['SHOTS']}/copies-{seed}.log", "w") as f: f.write("\n".join(log) + "\n" + str({k: (where(k), sorted(kept[k])) for k in names}) + "\n")
    print(f"    seed {seed}: {'good' if ok else 'BAD'} {[where(s) for s in names]}", flush=True)
    ids = [e["id"] for e in ana.emails()]
    if ids: ana.ask("Email/set", destroy=ids)
    until(lambda: not A.a.emails() and not B.a.emails(), 20)
    return ok

if __name__ == "__main__":
    names = ARGS
    if names and names[0].startswith(("copies:", "alone:")): # alone: only the left one acts
        how, seed, rounds, steps = names[0].split(":")
        @test("random")
        def at_random():
            bad = 0
            for i in range(int(rounds)):
                try: bad += not session(int(seed) + i, int(steps), how == "copies")
                except (EOFError, BrokenPipeError, TimeoutError, ConnectionError) as e: bad += 1; check(False, f"seed {int(seed) + i}: the program ended: {str(e)[-900:]}"); [d.start() for d in (A, B) if not d.alive()]
            note(f"{rounds} rounds of {steps} steps, {bad} bad")
        names = ["at_random"]
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__" and (t[0].__name__ == "two_with_mailboxes" or not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (A, B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
