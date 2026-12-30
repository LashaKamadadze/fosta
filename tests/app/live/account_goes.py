"""An account goes, or seems to: what is only on this computer is named before it is lost, the safe answer keeps it, and a server that
refuses the sign-in takes nothing away (446).   RUN=account_goes.py tests/app/withdraw.sh [part of a test's name]"""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
Q, REST = "Remove ana@example.org?", "The copy of its mail and its password"
app = mm.app
def the_question(a):
    a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "ana@example.org"', "wait 400", "scroll 700 700 0 4000", "wait 300", 'click "Remove" button', "wait 300", f'expect "{Q}" dialog')
def tells(a, words): return a.tell(f'tells "{Q}" {words}')[0]
def leave(a): a.do("key esc", "wait 200", 'click "Close" button', "wait 300", "check settings closed")
def waiting(a): return sorted(o["subject"] for o in a.model("none")["outbox"])

@test("446")
def named_and_kept():
    """Letters, a draft, changes, also in what beka shares: all named; "Keep the account" keeps them, and they arrive"""
    a = app[0]; the_question(a); check(tells(a, REST) and not tells(a, "will be lost"), "nothing waits: nothing is said of it"); leave(a)
    mm.moody.set("all:503"); a.do("key ctrl+r", "wait 500")
    letter("Waits one", "Onewords", True); letter("Waits two", "Twowords", True); a.do("wait 500"); letter("Only a draft", "Draftwords", False)
    a.do("size 1500 2600 1", "cmd go-all", "wait 300"); [a.do(f'click "Outside, {s}" listitem', "wait 200", "cmd star", "wait 200") for s in ("Own 3", "Kept 1")]
    check(all("starred" in x["flags"] or "star" in x["flags"] or "flagged" in x["flags"] for s in ("Own 3", "Kept 1") for x in a.model(s)["emails"]), "both have their star here", [x["flags"] for s in ("Own 3", "Kept 1") for x in a.model(s)["emails"]])
    a.do("size 1500 1700 1", "wait 200") # the message at the foot does not hide a row that is clicked
    the_question(a); a.shot("goes-named")
    check(tells(a, "3 letters have not been sent yet and will be lost."), "two letters and a draft", a.tell(f'tells "{Q}" 3 letters'))
    check(tells(a, "changes are not on the server yet and will be lost.") or tells(a, "1 change is not"), "the stars, too", a.tell(f'tells "{Q}" x'))
    note(a.tell(f'tells "{Q}" x')[1])
    a.do('click "Keep the account" button', "wait 300", 'click "Close" button', "wait 300")
    check(len(a.model("none")["accounts"]) > 1 and waiting(a) == ["Waits one", "Waits two"], "kept", (a.model("none")["accounts"], waiting(a)))
    a.do("cmd settings", "wait 300", 'click "About" tab', "wait 300", "scroll 700 700 0 4000", "wait 200", 'click "Delete" button', "wait 300"); a.shot("goes-everything")
    check(a.tell('tells "Delete everything on this computer?" 3 letters have not been sent yet and will be lost.')[0], "before everything goes it is said as well"); a.do('click "Cancel" button', "wait 200", "key esc", "wait 200")
    mm.moody.set(""); a.do("key ctrl+r")
    for s in ("Waits one", "Waits two"): check(until(lambda: len(gone(s)) == 1, 90), f"{s}: arrives, once", len(gone(s)))
    check(until(lambda: len(drafts("Only a draft")) == 1 and "$flagged" in ana.keywords("Own 3") and "$flagged" in beka.keywords("Kept 1"), 60), "and the draft and the stars", (len(drafts("Only a draft")), ana.keywords("Own 3"), beka.keywords("Kept 1"), [(x["subject"], x.get("flags"), x.get("jid")) for s in ("Own 3", "Kept 1") for x in a.model(s)["emails"]], a.model("none")["accounts"], a.tail(1500)))
    check(steady(), "all is quiet")

@test("446")
def refused_sign_in():
    """The server takes back the sign-in while a letter waits: nothing goes, not after another start either; signed in again it is sent"""
    a = app[0]; mm.moody.set("all:401"); a.do("key ctrl+r", "wait 500"); letter("Refused one", "Refusedwords", True); a.do("wait 9000"); a.shot("goes-refused")
    for again in (False, True):
        if again: back("quit"); a = app[0]; a.do("wait 6000")
        m = a.model("none"); check(any(x["email"] == "ana@example.org" for x in m["accounts"]) and a.email("Own 5") and waiting(a) == ["Refused one"], f"{'after another start' if again else 'refused'}: account, mail and letter are here", (m["accounts"], waiting(a)))
    the_question(a); check(tells(a, "1 letter has not been sent yet and will be lost."), "and the question names it"); leave(a)
    mm.moody.set(""); back("quit")
    check(until(lambda: len(gone("Refused one")) == 1, 90), "accepted again: it arrives, once", len(gone("Refused one"))); check(steady(), "all is quiet")

@test("446")
def gone_for_good():
    """Removed all the same: nothing speaks of what is gone, nothing goes out behind one's back, what others share goes with it"""
    a = app[0]; mm.moody.set("all:503"); a.do("key ctrl+r", "wait 500"); letter("Lost one", "Lostwords", True); the_question(a)
    check(tells(a, "1 letter has not been sent yet and will be lost."), "it was said"); a.do("key tab", 'click "Remove" button', "wait 800"); a.shot("goes-gone")
    m = a.model("none"); check(not m["accounts"] and not m["outbox"], "nothing of it is left", (m["accounts"], m["outbox"]))
    check(all(a.tell(f'absent "{w}"')[0] for w in ("Undo", "Open again", "Will be sent when you are online")), "and no message speaks of it"); check(a.tell('expect "Welcome to Fosta"')[0], "the welcome is there")
    mm.moody.set(""); time.sleep(8); check(not gone("Lost one"), "it was not sent behind one's back")
    back("quit"); m = app[0].model("none"); check(not m["accounts"] and not m["outbox"], "nor is it there after another start", m["outbox"]); app[0].quit()

if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["begins"] + (names or ["named_and_kept", "refused_sign_in", "gone_for_good"]))
    world.end(); sys.exit(code)
