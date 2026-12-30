"""Sending from the window while everything goes wrong: the connection breaks, also in the middle of an answer, the program is killed, Undo is
pressed, two letters go at once, one is for later, the draft lies on two computers. Then beka's inbox is counted: no letter twice, and none
that is nowhere. Found by "chaos" for 300 and 302.
  RUN=posting.py tests/app/withdraw.sh [part of a test's name ... | post:SEED:ROUNDS]"""
import sys
ARGS, sys.argv[1:] = sys.argv[1:], []
sys.dont_write_bytecode = True
import desks, kit, random
from kit import *
from desks import ana, beka, body, shown, words_there

DOUBT = "cannot tell whether it arrived"
UNDO = 3  # seconds, in the settings the kit writes
A = B = None
def there(word): return sum(word in body(e) for e in beka.emails(full=True))
def outbox(d): return d.a.model("none")["outbox"]
def of(d, subject): return next((o for o in outbox(d) if o["subject"] == subject), None)
def bar(d, subject): # how the bar must begin: with the number of the letters that are in doubt, or with the name of the only one
    n = len([o for o in outbox(d) if o["state"] == 2]); return f"{n} letters may not have arrived." if n > 1 else f"Your letter “{subject}"
def write(d, subject, word, to="beka@example.org"):
    d.do("cmd compose", "wait 250", f"type {to}", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {word}")
def reset():
    for d in (A, B):
        if not d: continue
        d.line.set("on")
        if not d.alive(): d.start()
        for _ in range(5):
            if not d.writing(): break
            d.tell("key esc"); d.tell('click "Throw away" button'); d.tell("wait 150")
def settled(d, seconds=60):
    """Nothing is on its way any more: what is in the outbox has failed, or is for later"""
    return until(lambda: d.a.model("none")["accounts"][0]["state"] == 0 and d.a.pending() == 0 and all(o["state"] == 2 for o in outbox(d)), seconds)
def verdict(d, subject, word):
    """Where the letter is: (times it arrived, in the outbox: its state and why, a draft with its words, or an open letter)"""
    o = of(d, subject)
    draft = any(word in body(e) and "$draft" in e["keywords"] for e in ana.emails(full=True)) or any(word in w["text"] for w in d.writing()) or any(word in e["preview"] for e in d.drafts())
    return there(word), o and (o["state"], o["error"]), draft

@test()
def two_computers():
    global A, B
    A, B = desks.Desk("left"), desks.Desk("right")
    write(A, "Plain", "plain1"); A.do("key ctrl+enter")
    becomes(lambda: there("plain1") == 1, "a letter goes from the window", 20)
    check(settled(A), "and the outbox is empty", outbox(A))

def doubtful(d, subject, word, tries=90):
    """Makes a letter of which nobody can tell: the line breaks while the server is at its submission, at one moment after the other"""
    for i in range(tries):
        s, w = f"{subject} {i}", f"{word}n{i}x"
        write(d, s, w); d.do("key ctrl+enter"); t = time.time()
        time.sleep(max(0, UNDO - .25 + time.time() - time.time() - (time.time() - t))); d.line.set((1 + i % 5, (0, .001, .002, .004, .008, .015, .03)[i // 5 % 7]))
        time.sleep(1.6); d.line.set("cut"); time.sleep(.1); d.line.set("on"); settled(d, 40)
        o = of(d, s)
        if o and DOUBT in o["error"]: note(f"in doubt at try {i}, arrived: {there(w)}"); return s, w
        if o: note(f"refused: {o}"); d.tell(f"take-back {s}"); reset()
        elif there(w) != 1: note(f"try {i}: arrived {there(w)}, {verdict(d, s, w)}"); check(False, "once, or in doubt", s)
    note(f"no doubtful letter in {tries} tries"); return None, None
def choose(d, subject, button):
    """From the letter itself in Sent, as a person does it"""
    d.do("cmd go-inbox", "wait 200", "cmd go-sent", "wait 500", f'click "To beka@example.org, {subject}"', "wait 900")
    return d.tell(f'click "{button}" button')[0]

@test("300")
def what_the_person_reads_and_each_choice():
    global B
    reset()
    s, w = doubtful(A, "Doubt", "doubtful")
    if not check(s, "a doubtful letter could be made"): return
    A.a.shot("post-doubt-start")
    A.do("cmd go-sent", "wait 500"); A.a.shot("post-doubt-list")
    A.do(f'click "To beka@example.org, {s}"', "wait 900"); A.a.shot("post-doubt-letter")
    before = there(w)
    # It is not sent by itself, over a restart and a while
    A.quit(); A.start(); time.sleep(8)
    check(there(w) == before and DOUBT in (of(A, s) or {"error": ""})["error"], "it stays in doubt over a restart, and is not sent by itself", (there(w), of(A, s)))
    # Take back: an open letter with its words, nothing goes
    check(choose(A, s, "Take back"), "Take back can be pressed"); time.sleep(1)
    check(any(w in x["text"] for x in A.writing()) and not of(A, s), "taken back: the letter is open with its words, the outbox is empty", (A.writing(), outbox(A)))
    A.a.shot("post-doubt-back"); time.sleep(5); check(there(w) == before, "and nothing went")
    A.tell("key esc"); A.tell("wait 1500"); A.quiet(); check(w in " ".join(body(e) for e in desks.drafts()) or any(w in d["preview"] for d in A.drafts()), "closed, it is a draft")
    reset()
    s, w = doubtful(A, "Again", "repeat")
    if not check(s, "a second one"): return
    before = there(w)
    check(choose(A, s, "Send again"), "Send again can be pressed"); A.a.shot("post-doubt-again"); settled(A); time.sleep(2)
    check(there(w) == before + 1, "it goes once more, as the person wants", (before, there(w)))
    check(not of(A, s), "and leaves the outbox", outbox(A))

@test("300")
def broken_while_the_server_is_at_it():
    """Forty letters, each with the line broken at another moment of its submission, some with a kill: none comes twice"""
    reset(); n = {}
    for i in range(40):
        s, w = f"Snap {i}", f"snap{i}x"
        write(A, s, w); A.do("key ctrl+enter"); t = time.time()
        time.sleep(max(0, UNDO - .25 - (time.time() - t))); A.line.set((1 + i % 4, (0, .001, .002, .004, .008)[i // 4 % 5]))
        time.sleep(.9)
        if i % 3 == 2: A.kill()
        A.line.set("cut"); time.sleep(.1); A.line.set("on")
        if not A.alive(): A.start()
        settled(A, 40); time.sleep(1); got, o, draft = verdict(A, s, w)
        key = f"arrived {got}, {'in doubt' if o and DOUBT in o[1] else ('state %d %s' % o) if o else 'draft' if draft else 'done'}"; n[key] = n.get(key, 0) + 1
        check(got <= 1 and (got or o or draft), f"{s}: once, or here", (got, o, draft))
        if got and o and DOUBT not in o[1]:
            t = time.time(); gone = until(lambda: not of(A, s), 120); note(f"{s}: arrived, and the outbox says {o}; {'gone from it' if gone else 'still in it'} after {time.time() - t:.0f} s more: {of(A, s)}")
            check(gone or DOUBT in (of(A, s) or {"error": ""})["error"], f"{s}: what has arrived is not called unsent", of(A, s))
        if o: A.tell(f"take-back {s}"); reset()
    note(str(n))

@test("313")
def let_it_be():
    """The recipient has it: the letter leaves the outbox, lies in Sent like any other, on the server too, and nothing is sent"""
    for how in ("in the letter", "in the list"):
        reset()
        s, w = doubtful(A, "Leave " + how.split()[-1], "leave" + how.split()[-1])
        if not check(s, "a doubtful letter"): return
        before = there(w)
        if how == "in the letter": check(choose(A, s, "Let it be"), "Let it be can be pressed"); time.sleep(.6); A.a.shot("post-let-be")
        else: A.do("cmd go-sent", "wait 500", f'rclick "To beka@example.org, {s}" listitem', "wait 300"); A.a.shot("post-let-be-menu"); A.do('click "Let it be" menuitem', "wait 600")
        check(not of(A, s), f"{how}: it leaves the outbox", outbox(A))
        A.do(f'expect "To beka@example.org, {s}" listitem', 'absent "It may have arrived"')
        becomes(lambda: ana.where(s) == ["sent"], f"{how}: the server has it in Sent", 20)
        time.sleep(3)
        check(there(w) == before and len([e for e in ana.emails(s)]) == 1, f"{how}: nothing was sent, and there is one of it", (before, there(w), len(ana.emails(s))))

@test("313")
def left_as_it_is_and_still_there():
    """'Let it be', then: another start, a kill at once, and what the server and a second computer have of it. The words must not vanish from Sent"""
    for how in ("ended", "killed at once", "line cut"):
        k = how.split()[0]; reset(); s, w = doubtful(A, f"Left {k}", f"left{k}")
        if not check(s, "a doubtful letter"): return
        n = there(w)
        if how == "line cut": A.line.set("cut"); time.sleep(3)
        check(choose(A, s, "Let it be"), "Let it be can be pressed")
        if how == "killed at once": A.kill(); A.start(False)
        time.sleep(3); A.a.shot(f"post-left-{how.split()[0]}")
        if how == "line cut": A.line.set("on")
        A.quiet(30); A.quit(); A.start(); time.sleep(3); settled(A)
        A.do("cmd go-sent", "wait 500")
        check(any(w in e["preview"] and "sent" in e["where"] for e in A.a.emails(s)), f"{how}: the letter stands in Sent, with its words", [(e["jid"], e["where"], e["preview"]) for e in A.a.emails(s)])
        check(ana.where(s) == ["sent"], f"{how}: and on the server, for the other computers", ana.where(s))
        check(not of(A, s) and not A.tell('expect "It may have arrived"')[0], f"{how}: and nothing warns of it any more", of(A, s))
        check(there(w) == n, f"{how}: and it was not sent again", (n, there(w)))

@test("300")
def told_without_looking():
    """The person has gone on to something else: what says that the letter has not left? Pictures of the ten seconds after it is known, and of the next start"""
    reset(); A.do("cmd go-inbox")
    s, w = doubtful(A, "Told", "told")
    if not check(s, "a doubtful letter"): return
    A.quit()  # the same once more from the first moment: with the line broken it is known at the next start
    s = "Told late"; A.start(); write(A, s, "toldlate"); A.do("key ctrl+enter"); time.sleep(UNDO - .25); A.line.set((3, .001)); time.sleep(1.6); A.line.set("on")
    seen = []
    for i in range(24):
        for t in ("Your letter", "Could not be sent", DOUBT):
            if A.tell(f'expect "{t}"')[0]: seen.append((i, t))
        if i in (0, 4, 10): A.a.shot(f"post-told-{i}")
        if of(A, s) and of(A, s)["state"] == 2 and i > 8: break
    note(f"shown in the inbox: {sorted(set(t for _, t in seen))}, outbox {of(A, s)}")
    check(any(t == "Your letter" for _, t in seen), "the bar says it, where one is", seen)
    A.quit(); A.start()
    told = until(lambda: A.tell(f'expect "{bar(A, 'Told')}" alert')[0], 30, .3); A.a.shot("post-told-start")
    check(told, "and again after another start", outbox(A))

@test("302")
def undo_and_then_dead():
    """Undo within its time, and the program dies at once: the letter does not go, and its words are there"""
    reset()
    for i in range(16):
        s, w = f"Undone {i}", f"undone{i}x"
        write(A, s, w); time.sleep((0, 1.4)[i % 2]); A.do("key ctrl+enter"); time.sleep((.7, 1.5, 2.4)[i % 3])
        ok = A.tell('click "Undo" button')[0]
        opened = any(w in x["text"] for x in A.writing())
        time.sleep((0, .02, .1, 0, .5)[i % 5]); A.kill(); A.start(); time.sleep(4.5); settled(A)
        n, o, draft = verdict(A, s, w)
        if ok and opened: check(n == 0 and (draft or o), f"undone, killed {(0, .02, .1, 0, .5)[i % 5]} s later: it does not go, and it is there", (n, o, draft, A.writing()))
        else: check(n == 1 or draft or o, "too late: it goes or is there", (n, o, draft))
        reset()

@test("302")
def undone_sent_again_and_dead():
    """Undo, a word more, Send again within the ten seconds in which the first one is still written down, and a kill: the second one goes, once, the first never"""
    reset()
    for i, at in enumerate((0, .3, 1, UNDO - .1, UNDO + .3, UNDO + 1, 0, UNDO + .1)):
        s, w = f"Twice sent {i}", f"twicesent{i}x"
        write(A, s, w); A.do("key ctrl+enter"); time.sleep(1.2)
        if not check(A.tell('click "Undo" button')[0], "Undo"): continue
        A.do("wait 300"); A.front(f" more{i}y"); A.do("key ctrl+enter"); time.sleep(at); A.kill(); A.start(); time.sleep(1); settled(A); time.sleep(12)
        got = [body(e) for e in beka.emails(full=True) if w in body(e)]; n, o, draft = verdict(A, s, w)
        back = any(f"more{i}y" in x["text"] for x in A.writing()) and not got and at < .5  # before the postmark has landed it is an open letter again
        check(back or (len(got) == 1 and f"more{i}y" in got[0] and not draft), f"killed {at} s after the second Send: once, with the word more, and nothing left over", (got, o, draft, [x["text"] for x in A.writing()], shown()))
        reset()

@test("300")
def for_later():
    """Sent for a certain time: killed and cut before, at and after it; taken back on this and on the other computer"""
    for i, what in enumerate(("nothing", "kill before", "cut over the time", "kill at the time", "taken back", "taken back and killed", "taken back too late", "seen elsewhere")):
        reset(); s, w = f"Later {i}", f"later{i}x"
        write(A, s, w); time.sleep(1.5); A.do("later 12"); t = time.time(); time.sleep(3)
        note(f"{what}: outbox {[(o['state'], round(o['when'] - time.time())) for o in outbox(A)]}, server {ana.where(s)}, seen on the right {[e['where'] for e in B.a.emails(s)]}")
        if what == "kill before": A.kill(); time.sleep(15); A.start()
        if what == "cut over the time": A.line.set("cut"); time.sleep(14); A.line.set("on")
        if what == "kill at the time": time.sleep(max(0, t + 11.8 - time.time())); A.kill(); time.sleep(3); A.start()
        if what.startswith("taken back"):
            if what.endswith("late"): time.sleep(max(0, t + 12.5 - time.time()))
            ok = A.tell(f"take-back {s}"); note(f"  take back: {ok}, open {[x['text'] for x in A.writing()]}")
            if what.endswith("killed"): A.kill(); A.start()
        time.sleep(max(0, t + 16 - time.time())); settled(A, 40); time.sleep(3)
        n, o, draft = verdict(A, s, w)
        if what in ("taken back", "taken back and killed"): check(n == 0 and draft, f"{what}: it does not go and is there", (n, o, draft, ana.where(s)))
        else: check(n == 1 and not o and not draft, f"{what}: it goes once", (n, o, draft, ana.where(s), beka.where(s)))

@test("300")
def for_later_killed_at_its_time():
    """The outbox empties by itself once the letter has gone, whenever the program died"""
    for i, at in enumerate((-1, -.3, 0, .3, .8, 1.5)):
        reset(); s, w = f"Moment {i}", f"moment{i}x"
        write(A, s, w); time.sleep(1.2); A.do("later 9"); t = time.time()
        time.sleep(9 + at - (time.time() - t)); A.kill(); time.sleep(4); A.start(); time.sleep(3)
        got = until(lambda: there(w) == 1 and not of(A, s), 30)
        said = of(A, s)
        if not check(got, f"killed {at} s from its time: gone, and out of the outbox after 30 s", (there(w), said, [(e["jid"], e["where"]) for e in A.a.emails(s)])):
            A.do("cmd go-inbox", "wait 200", "cmd go-sent", "wait 500"); A.a.shot(f"post-moment-{i}"); time.sleep(60)
            note(f"  after 90 s: {of(A, s)}"); A.quit(); A.start(); time.sleep(8); note(f"  after another start: {of(A, s)}, arrived {there(w)}")
            if of(A, s): A.do("cmd go-sent", "wait 500"); A.a.shot(f"post-moment-{i}-again")

@test("300")
def two_computers_one_draft():
    """The same draft is sent on both, at the same moment, and with one of them cut off"""
    for i, how in enumerate(("both at once", "left cut", "left killed")):
        reset(); s, w = f"Both {i}", f"both{i}x"
        write(A, s, w); until(lambda: w in words_there(), 12); A.quiet(); A.close()
        if not (A.open(w) and B.open(w)): continue
        A.do("key ctrl+enter"); B.do("key ctrl+enter")
        time.sleep(UNDO - .1)
        if how == "left cut": A.line.set("cut"); time.sleep(5); A.line.set("on")
        if how == "left killed": A.kill(); time.sleep(2); A.start()
        settled(A); settled(B); time.sleep(3)
        note(f"{how}: arrived {there(w)}, left {verdict(A, s, w)[1:]}, right {verdict(B, s, w)[1:]}")
        check(1 <= there(w) <= 2, f"{how}: each computer sent it at most once", there(w))

def post(seed):
    """One round"""
    r, log = random.Random(seed), []
    reset()
    mail = [(f"Post {seed}", f"post{seed}a")] + ([(f"Also {seed}", f"post{seed}b")] if r.random() < .4 else [])
    say = lambda x: log.append(f"{time.time() - t0:5.2f} {x}")
    t0 = time.time()
    for s, w in mail: write(A, s, w)
    if r.random() < .5: time.sleep(r.choice((.3, 1.5, 3)))
    t0 = time.time()
    for s, w in mail:
        A.do("key ctrl+enter"); say(f"Send, {s}")
        if len(mail) > 1: A.tell("wait 500")
    # What happens, and when: around the moment at which it goes out
    plan = []
    if r.random() < .75: plan.append((UNDO + r.uniform(-.4, .9), "line", r.choice(("deaf", "deaf", "cut", "held", 0, 60, 400, 1200, 2500, 5000) if r.random() < .5 else [(r.randint(1, 5), r.choice((0, .001, .003, .006, .01, .02, .04)))])))
    if r.random() < .7: plan.append((r.choice((r.uniform(0, .5), r.uniform(.5, 1.6), r.uniform(1.6, UNDO), UNDO + r.uniform(-.2, 1.2), UNDO + r.uniform(0, 3))), "kill", None))
    undone = None
    if r.random() < .3: plan.append((r.uniform(.6, UNDO + .3), "undo", None))
    for at, what, how in sorted(plan, key=lambda x: x[0]):
        time.sleep(max(0, t0 + at - time.time()))
        if what == "line": A.line.set(how); say(f"line {how}")
        elif what == "kill" and A.alive(): A.kill(); say("killed")
        elif what == "undo" and A.alive():
            ok = A.tell('click "Undo" button')[0]; time.sleep(.05)
            undone = [w["text"] for w in A.writing()] if ok else None; say(f"Undo: {ok}, open again {undone}")
            if ok and r.random() < .5: time.sleep(r.choice((0, .02, .2, 1))); A.kill(); say("killed after Undo")
    if type(A.line.how) in (int, tuple) or A.line.how in ("deaf", "held"): time.sleep(r.choice((.2, 1.5, 4))); A.line.set("cut"); say("line cut"); time.sleep(r.choice((.1, 1)))
    if not A.alive() and r.random() < .3: A.start(False); time.sleep(r.choice((.3, 2))); A.kill(); say("started without a line, killed again")
    A.line.set("on"); say("line on")
    if not A.alive(): A.start(); say("started")
    time.sleep(1); ended = settled(A, 90); say(f"settled {ended}: {outbox(A)}")
    if r.random() < .3: A.quit(); A.start(); time.sleep(1); settled(A); say("ended and started once more")
    time.sleep(1.5)
    good, seen = check(ended, f"seed {seed}: it comes to an end", (outbox(A), A.a.pending(), log)), []
    for s, w in mail:
        n, o, draft = verdict(A, s, w); seen.append((n, o, draft))
        was_undone = undone is not None and any(w in t for t in undone)
        good &= check(n <= 1, f"seed {seed}: {s} arrives at most once", (n, log))
        good &= check(n or o or draft, f"seed {seed}: {s} is somewhere", (seen, log))
        if was_undone: good &= check(n == 0, f"seed {seed}: {s} was taken back and does not go", (seen, log))
        if was_undone: good &= check(draft, f"seed {seed}: {s} was taken back: its words are there", (seen, log))
        if n and o: good &= check(DOUBT in o[1], f"seed {seed}: {s} arrived; the outbox may doubt it, but not deny it", (o, log))
        if n and draft: good &= check(False, f"seed {seed}: {s} arrived and lies among the drafts, too", (seen, log))
        if o: A.tell(f"take-back {s}"); A.tell("wait 300")
    print(f"    seed {seed}: {'good' if good else 'BAD'} {seen} {[x[6:22] for x in log]}", flush=True)
    return good, seen

names = ARGS
if __name__ == "__main__":
    if names and names[0].startswith("post:"):
        _, seed, rounds = names[0].split(":")
        @test("random")
        def at_random():
            t = {"once": 0, "twice": 0, "nowhere": 0, "doubt": 0, "doubt, arrived": 0, "refused": 0, "draft": 0, "bad": 0}
            for i in range(int(rounds)):
                try: good, seen = post(int(seed) + i)
                except (EOFError, BrokenPipeError, TimeoutError, ConnectionError) as e: good, seen = check(False, f"seed {int(seed) + i}: the program ended: {type(e).__name__} {str(e)[-900:]}"), []
                t["bad"] += not good
                for n, o, draft in seen:
                    t["once"] += n == 1; t["twice"] += n > 1; t["nowhere"] += not (n or o or draft); t["draft"] += bool(draft)
                    if o: t["doubt" if DOUBT in o[1] else "refused"] += 1; t["doubt, arrived"] += DOUBT in o[1] and n == 1
            note(f"{rounds} rounds: {t}")
        names = ["at_random"]
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__" and (t[0].__name__ == "two_computers" or not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (A, B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
