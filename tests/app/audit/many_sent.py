"""366, by somebody who did not write the repair: more letters than the server keeps records for, the list filled by another program, a real
shortage of space, and the program killed while it clears its own records. Counted at the other end: every letter once, none twice, none lost.
  RUN=../audit/many_sent.py tests/app/withdraw.sh [part of a test's name ...]     OLD=driver: also what an earlier program leaves behind"""
import os, random, subprocess, sys, threading, time
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
ONE, MOST, FULL = os.environ.get("STALWART_IS") == "1", 500, "The server's list of sent letters is full."
S = "EmailSubmission/"
def notes(): return ana.ask(S + "query", limit=2000)["ids"]
def everything(s):
    out, at = [], 0
    while True:
        ids = s.ask("Email/query", sort=[{"property": "receivedAt"}], position=at, limit=400)["ids"]
        if not ids: return out
        for i in range(0, len(ids), 100): out += s.ask("Email/get", ids=ids[i:i + 100], properties=["id", "subject", "mailboxIds", "keywords"])["list"]
        at += len(ids)
def counted(prefix, n):
    """(those that are missing with beka, those that are there twice, the same in Sent of ana, others of these lying about)"""
    def of(s): 
        c = {}
        for e in everything(s):
            if (e["subject"] or "").startswith(prefix + " "): c.setdefault(e["subject"], []).append(e)
        return c
    b, a = of(beka), of(ana); sent = ana.box(role="sent")["id"]; want = [f"{prefix} {i}" for i in range(n)]
    return {"missing": [x for x in want if x not in b], "twice": [x for x in b if len(b[x]) > 1], "not in Sent": [x for x in want if x not in a or sent not in a[x][0]["mailboxIds"]], "Sent twice": [x for x in a if len(a[x]) > 1]}
NONE = {"missing": [], "twice": [], "not in Sent": [], "Sent twice": []}
def fill(n):
    drafts, me = ana.box(role="drafts")["id"], ana.ask("Identity/get", ids=None)["list"][0]["id"]
    e = ana.ask("Email/set", create={"e": {"mailboxIds": {drafts: True}, "subject": "Another program", "from": [{"email": "ana@example.org"}], "bodyValues": {"t": {"value": "x"}}, "bodyStructure": {"partId": "t", "type": "text/plain"}}})["created"]["e"]["id"]
    made = []
    while len(made) < n:
        k = min(50, n - len(made)); r = ana.ask(S + "set", create={f"s{i}": {"identityId": me, "emailId": e, "envelope": {"mailFrom": {"email": "ana@example.org"}, "rcptTo": [{"email": "big@example.org"}]}} for i in range(k)})
        got = [x["id"] for x in (r.get("created") or {}).values()]; made += got
        if len(got) < k: check(False, "the list can be filled", r.get("notCreated")); break
    return made
def start(home="many", program=None):
    if not os.path.exists(f"{DIR}/{home}"): return signed_in(home, program)
    a = App(home, program=program, size="1280x860"); until(lambda: a.model("none")["accounts"] and a.model("none")["accounts"][0]["state"] == 0, 30); return a
def signed_in(home="many", program=None):
    a = App(home, program=program, size="1280x860"); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 40); a.do("wait 300", 'click "Open the inbox"', "wait 300"); return a
def outbox(a): return [(o["subject"], o["state"], o["error"][:60]) for o in a.model("none")["outbox"]]
def empty(a, seconds=60): return until(lambda: a.pending() == 0 and not outbox(a), seconds, .3)

@test("366")
def six_hundred():
    a = signed_in(); n = int(os.environ.get("LETTERS", 620)); most = 0; t = time.time()
    for i in range(n):
        a.do(f'do send "Many {i}" beka@example.org')
        if i % 31 == 30: until(lambda: a.pending() < 5, 60); most = max(most, len(notes()))
        if i in (200, 450): a.kill(); a = start()  # dead in the middle, twice
    # What was on the wire when it was killed nobody can know about: it asks, and sends nothing a second time by itself. One letter a kill, no more
    until(lambda: a.pending() == 0 and all(x[1] == 2 for x in outbox(a)), 240); doubts = [x for x in outbox(a) if x[1] == 2 and x[2].startswith("The connection broke while this letter")]
    check(len(doubts) <= 2, "in doubt is at most the one that was being sent, for each kill", doubts); note(f"in doubt after two kills: {[x[0] for x in doubts]}")
    for subject, *_ in doubts: a.do(f"let-be {subject}" if beka.email(subject) else f'do outbox-retry "{subject}"')
    check(empty(a, 240), "the outbox is empty in the end", (a.pending(), outbox(a)[:5]))
    c = until(lambda: (lambda x: x if x == NONE else None)(counted("Many", n)), 90, 2) or counted("Many", n)
    note(f"{n} letters in {time.time() - t:.0f} s; at most {most} records on the server at a look, now {len(notes())}")
    check(c == NONE, "every letter once, and once in Sent", {k: v[:8] for k, v in c.items()})
    check(not ana.emails(box=ana.box(role="drafts")["id"]), "nothing is left among the drafts"); a.quit()

@test("366")
def another_program_fills_it():
    a = start(); a.do("cmd refresh"); until(lambda: not notes(), 30, .5); theirs = fill(MOST - 3)
    for i in range(12): a.do(f'do send "Beside {i}" beka@example.org')
    check(empty(a, 180), "all have gone", outbox(a)); t = time.time(); c = until(lambda: counted("Beside", 12) == NONE, 300, 1); check(c, "each once", counted("Beside", 12)); note(f"with beka after {time.time() - t:.0f} s more")
    check(not set(theirs) - set(notes()), "every record of the other program is still there", len(set(theirs) - set(notes())))
    if ONE:
        until(lambda: (a.do("cmd refresh"), len(notes()))[1] == len(theirs), 40, 1); theirs += fill(MOST - len(notes()))
        a.do('do send "Stuck 0" beka@example.org'); o = until(lambda: next((x for x in a.model("none")["outbox"] if x["state"] == 2), None), 60)
        check(o and o["error"].startswith(FULL), "full of others: said as it is", o and o["error"]); a.shot("many-full")
        check(not set(theirs) - set(notes()) and counted("Stuck", 1)["missing"], "nothing of theirs deleted, and it has not gone")
        a.quit(); a = start(); check(any(x[1] == 2 for x in outbox(a)), "after a restart it is still in the outbox", outbox(a))
        ana.ask(S + "set", destroy=theirs[:2]); a.do('do outbox-retry "Stuck 0"'); check(empty(a, 60) and until(lambda: counted("Stuck", 1) == NONE, 30, 1), "with room again it goes, once", (outbox(a), counted("Stuck", 1))); theirs[:2] = []
    for i in range(0, len(theirs), 50): ana.ask(S + "set", destroy=theirs[i:i + 50])
    a.quit()

@test("366")
def killed_while_it_clears():
    """The list is full, partly by letters of its own. It is refused, clears its own and sends again: dead at each moment of that"""
    a = start(); a.do("cmd refresh"); until(lambda: not notes(), 30, .5); theirs = fill(MOST - 8) if ONE else []
    doubts = []; r, n, hit, rounds = random.Random(int(os.environ.get("SEED", 3))), 0, 0, int(os.environ.get("KILLS", 24))
    for k in range(rounds):
        while ONE and len(notes()) < MOST: a.do(f'do send "Dead {n}" beka@example.org'); n += 1; empty(a, 30)
        log = open(a.log.name, "rb"); log.seek(0, 2); after = r.choice((0, 0, .001, .002, .004, .008, .015, .03))
        way = "deleted on the server" if ONE and k % 3 else None
        a.do(f'do send "Dead {n}" beka@example.org', f'do send "Dead {n + 1}" beka@example.org'); n += 2; seen = b""; end = time.time() + 8
        if way:
            while time.time() < end and way.encode() not in seen: seen += log.read() or b""
            hit += way.encode() in seen; time.sleep(after)
        else: time.sleep(r.random() * .12)
        a.kill(); a = start()
        until(lambda: a.pending() == 0 and all("cannot tell" in o["error"] for o in a.model("none")["outbox"]), 60, .3)
        for o in a.model("none")["outbox"]:  # killed while the server was at it: nobody can know, and that is said. It is never sent again by itself
            if not check("cannot tell" in o["error"], f"kill {k}: gone, or in doubt", (o["subject"], o["error"])): continue
            time.sleep(1); there = len([1 for e in beka.emails() if e["subject"] == o["subject"]]); doubts.append((k, bool(way), o["subject"], there)); a.do(f"take-back {o['subject']}"); time.sleep(.3); a.tell('click "Throw away" button'); a.tell("wait 200")
    c = until(lambda: (lambda x: x if x == NONE else None)(counted("Dead", n)), 60, 1) or counted("Dead", n)
    for d in doubts: [v.remove(d[2]) for v in (c["missing"], c["not in Sent"]) if d[2] in v]
    note(f"{rounds} kills, {hit} of them just after records were deleted; {n} letters; in doubt (kill, after clearing, letter, with beka): {doubts}"); check(c == NONE, "every letter once; missing only what is said to be in doubt", c)
    check(all(d[3] <= 1 for d in doubts), "and none in doubt twice", doubts)
    check(not set(theirs) - set(notes()), "nothing of the other program is deleted")
    for i in range(0, len(theirs), 50): ana.ask(S + "set", destroy=theirs[i:i + 50])
    a.quit()

def admin(method, path, body): 
    r = urllib.request.Request(os.environ["URL"] + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"})
    return json.loads(urllib.request.urlopen(r, timeout=20).read())
def space(n):
    if not ONE: return admin("PATCH", "/api/principal/ana", [{"action": "set", "field": "quota", "value": n}])
    x = lambda *c: admin("POST", "/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[c[0], c[1], "0"]]})["methodResponses"][0]
    me = next(u["id"] for u in x("x:Account/get", {"ids": None})[1]["list"] if u.get("name") == "ana")
    r = x("x:Account/set", {"update": {me: {"quotas": {"maxDiskQuota": n}}}}); return r
@test("366")
def really_no_space():
    a = start(); used = ana.ask("Quota/get", ids=None)["list"][0]["used"]; note(f"{used} bytes used; {str(space(max(1024, used - 1000)))[:160]}"); time.sleep(1.5)
    a.do('do send "Space 0" beka@example.org'); o = until(lambda: next((x for x in a.model("none")["outbox"] if x["error"]), None), 90); time.sleep(1); a.shot("many-space")
    said = str(o and o["error"]) + str([x["error"] for x in a.model("none")["accounts"]]); note(said)
    check("mailbox is full" in said and FULL not in said, "a shortage of space is called that", said)
    space(2000000000); time.sleep(1.5); a.do('do outbox-retry "Space 0"') if o and o["state"] == 2 else a.do("cmd refresh")
    check(until(lambda: counted("Space", 1) == NONE, 120, 1), "with space again it goes, once", (counted("Space", 1), outbox(a))); a.quit()

@test("366")
def from_an_earlier_program():
    """An earlier program knew nothing of this: what it left is not known as ours"""
    old = os.environ.get("OLD")
    if not old or not ONE: return note("only with OLD=driver, on 1.x")
    a = start(); a.do("cmd refresh"); until(lambda: not notes(), 30, .5); a.quit(); a = start(program=old); n = 0
    while n < 540 and not any(o[1] == 2 for o in outbox(a)):
        for _ in range(20): a.do(f'do send "Early {n}" beka@example.org'); n += 1
        until(lambda: a.pending() < 3, 30)
    note(f"the earlier program stops after {n} letters: {outbox(a)[:1]}; {len(notes())} records"); a.quit()
    a = start(); stuck = [o for o in outbox(a) if o[1] == 2]
    for s, _, _ in stuck: a.do(f'do outbox-retry "{s}"')
    gone = empty(a, 40); note(f"with the new program: outbox empty {bool(gone)}, {outbox(a)[:2]}, {len(notes())} records"); a.quit()
kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__" and (not names or t[0].__name__ == "six_hundred" and "nofirst" not in names or any(n in t[0].__name__ for n in names))]
sys.exit(kit.run([]))
