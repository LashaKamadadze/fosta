"""Letters dropped on the list are counted and can be taken back: exactly they go to the trash, whatever id the server has given them by
then, also while they are still going up, twice the same, and with no line (425).  RUN=brought_back.py tests/app/withdraw.sh"""
import calendar, sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ONE, SIXTY = HERE + "/reader/mail/odd-forged.eml", HERE + "/files/sixty.mbox"
MINE = "Quick favour"
PAUSES = [int(x) for x in os.environ.get("PAUSES", "0 40 150 400 900").split()]
def lie():  # where every letter lies: subject and Message-ID, mailboxes
    names = {b["id"]: b["role"] or b["name"] for b in ana.boxes()}
    return sorted((e["subject"], (e["messageId"] or ["-"])[0], tuple(sorted(names[b] for b in e["mailboxIds"]))) for e in ana.emails())
def old(box=None): return [x for x in lie() if x[0].endswith(tuple(f"Old letter {i}" for i in range(1, 2000))) and (box is None or x[2] == (box,))]
def others(): return [x for x in lie() if x not in old()]
def drop(f): app[0].do("key esc", "cmd go-inbox", "wait 300", f"drop 420 700 {f}")
def says(t): return app[0].tell(f'expect "{t}"')[0]
def still(fn, seconds=4):  # it is so, and stays so
    ok = until(fn, 25); time.sleep(seconds); return ok and fn()
def wipe():
    ids = [e["id"] for e in ana.emails() if e["subject"] == MINE or "Old letter" in e["subject"]]
    for i in range(0, len(ids), 200): ana.ask("Email/set", destroy=ids[i:i + 200])
    until(lambda: not app[0].email(MINE, "ana") and not any("Old letter" in e["subject"] for e in app[0].emails(account="ana")), 40); app[0].quiet()

def ghosts(a):  # what stands here and is not in the list of the server, and what that says when it is asked for it
    listed = {e["id"] for e in ana.emails()}; g = [e["jid"] for e in a.emails(account="ana") if "Old letter" in e["subject"] and e["jid"] not in listed]
    def near(t, b, e): p = lambda d: time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(calendar.timegm(time.strptime(t, "%Y-%m-%dT%H:%M:%SZ")) + d)); return ana.ask("Email/query", filter={"after": p(b), "before": p(e)})["ids"]
    return g and [(x["id"], x["subject"], x["receivedAt"], x["messageId"], near(x["receivedAt"], 0, 1), near(x["receivedAt"], -1, 2)) for x in ana.ask("Email/get", ids=g, properties=["id", "subject", "receivedAt", "messageId"])["list"]]

@test("425")
def one_and_twice():
    a = app[0]; fresh("Kept"); a.do("cmd go-inbox", "wait 300", 'click "Outside, Kept" listitem', "wait 300", "key e", "wait 500"); a.quiet()
    until(lambda: ana.where("Kept") == ["archive"], 15); before = lie()
    drop(ONE); check(says("Importing 1 letter into Inbox"), "it says how many, and where"); a.shot("brought-1")
    check(until(lambda: ana.where(MINE) == ["inbox"], 20), "the letter is on the server", ana.where(MINE)); a.do("key ctrl+z")
    check(says("Undone: Imported 1 letter into Inbox"), "Ctrl+Z says what it took back"); a.shot("brought-2")
    check(still(lambda: ana.where(MINE) == ["trash"]), "it lies in the trash", ana.where(MINE))
    check([x for x in lie() if x[0] != MINE] == before, "and nothing else has moved", (before, lie()))
    a.do("key ctrl+shift+z"); check(still(lambda: ana.where(MINE) == ["inbox"]), "done again it is back", ana.where(MINE))
    drop(ONE); check(until(lambda: len(ana.emails(MINE)) == 2, 20), "dropped twice there are two"); a.quiet(); time.sleep(1); newest = lie()
    a.do('click "Undo" button'); check(still(lambda: sorted(x[2] for x in lie() if x[0] == MINE) == [("inbox",), ("trash",)]), "Undo takes one of them", lie())
    a.do("key ctrl+z"); check(still(lambda: [x[2] for x in lie() if x[0] == MINE] == [("trash",)] * 2), "and then the other", lie())
    check(ana.where("Kept") == ["archive"], "what was archived before is still archived", ana.where("Kept")); wipe()

@test("425")
def many_with_new_ids():
    a = app[0]; was = others(); drop(SIXTY); check(says("Importing 60 letters into Inbox"), "sixty are counted")
    first = {}
    def seen():  # the id that each had first
        for e in ana.emails():
            if "Old letter" in e["subject"]: first.setdefault(e["messageId"][0], e["id"])
        return len(first) == 60
    check(until(seen, 60, .01), "all are on the server", len(first)); time.sleep(8); a.quiet()
    now = {e["messageId"][0]: e["id"] for e in ana.emails() if "Old letter" in e["subject"]}; other = sum(first[k] != now[k] for k in first); note(f"{other} of 60 have got another id since they came")
    a.do("key ctrl+z"); check(still(lambda: len(old("trash")) == 60 and len(old()) == 60, 6), "all sixty lie in the trash", (len(old("trash")), len(old("inbox")))); a.shot("brought-60")
    check(others() == was, "nothing else has moved"); check(not [e for e in a.emails(account="ana") if "Old letter" in e["subject"] and e["where"] != ["trash"]], "here as well")
    a.do("key ctrl+shift+z"); check(still(lambda: len(old("inbox")) == 60), "and are back when it is done again", (len(old("trash")), len(old("inbox")))); wipe()

@test("425")
def while_they_go_up():
    a = app[0]
    for pause in PAUSES:
        was = others(); drop(SIXTY); a.do(*([f"wait {pause}"] if pause else []), "key ctrl+z"); check(says("Undone: Imported 60 letters into Inbox"), f"after {pause} ms: taken back")
        time.sleep(3); check(still(lambda: not old("inbox"), 6), f"after {pause} ms: none is left in the inbox", (len(old("inbox")), len(old("trash")))); n = len(old()); note(f"after {pause} ms: {n} had gone up")
        if old("inbox"): a.shot(f"brought-left-{pause}"); note(f"waiting {a.pending()}, said {[x.get('error') for x in a.model('none')['accounts']]}, here {sorted((e['subject'], e['jid'], tuple(e['where'])) for e in a.emails(account='ana') if 'Old letter' in e['subject'])[:70]}, there {sorted((e['subject'], e['id']) for e in ana.emails() if 'Old letter' in e['subject'])[:70]}")
        here = lambda: len([1 for e in a.emails(account="ana") if "Old letter" in e["subject"]])
        t = time.time(); check(until(lambda: here() == n, 40), f"after {pause} ms: each stands here once (525)", (here(), n, ghosts(a))); note(f"after {pause} ms: once each after {time.time() - t:.1f} s")  # 0.15 goes on answering to old ids
        check(len(old("trash")) == n and others() == was, f"after {pause} ms: the rest lies in the trash", old()); wipe()

@test("425")
def a_large_file():
    a = app[0]; big = os.environ["DIR"] + "/big.mbox" if "DIR" in os.environ else "/tmp/big.mbox"
    with open(big, "w") as f:
        for i in range(1, 1501): f.write(f"From old@list.example Mon Feb  3 10:00:00 2020\nFrom: Old List <old@list.example>\nSubject: Old letter {i}\nMessage-ID: <big{i}@list.example>\nDate: Mon, 03 Feb 2020 10:00:00 +0000\n\n" + "Many words that fill a line of this letter.\n" * 200 + "\n")
    was = others(); drop(big); check(says("Importing 1500 letters into Inbox"), "all of a file that comes in slices are counted"); a.do("key ctrl+z", "wait 1000"); time.sleep(5)
    n = len(old()); check(still(lambda: len(old()) == n and not old("inbox"), 8), "it stops, and none stays in the inbox", (n, len(old()), len(old("inbox")))); note(f"{n} of 1500 had gone up")
    check(n < 1500 and others() == was, "the rest never goes up"); a.do("key ctrl+shift+z", "wait 500"); time.sleep(2); check(not old("inbox"), "half of a file is not done again"); wipe()

@test("425")
def without_a_line():
    a = app[0]; was = others(); server("stop"); until(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), 20)
    drop(ONE); a.shot("brought-offline"); a.do("wait 500", "key ctrl+z", "wait 300"); a.shot("brought-offline-undone"); server("start")
    until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 60); check(still(lambda: ana.where(MINE) in (None, ["trash"]) and others() == was, 8), "taken back without a line it does not come later", ana.where(MINE)); wipe()

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
sys.exit(kit.run([]))
