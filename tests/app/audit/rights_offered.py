"""340, 347: a mailbox that somebody lets us only read: neither key, menu, drop nor sidebar does what would be refused; and what is refused all
the same is said over the columns, with the account when there are two, in both languages.  RUN=../audit/rights_offered.py tests/app/withdraw.sh"""
import os, signal, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
@test("340", "347")
def only_to_look_at():
    b = beka.id
    full = {k: True for k in ("mayReadItems", "mayAddItems", "mayRemoveItems", "maySetSeen", "maySetKeywords")}
    r = ana.ask("Mailbox/set", create={"l": {"name": "Look", "shareWith": {b: {"mayReadItems": True}}}, "t": {"name": "Team", "shareWith": {b: full}}})
    check(r.get("created"), "shared", r)
    for s, box in (("One to see", "Look"), ("Two to see", "Look"), ("For the team", "Team")):
        deliver("ana", s); until(lambda: ana.email(s))
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box(box)["id"]: True}}})
    a = App("rights2", size="1500x1300")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    a.tell("do label-new \"Paper\""); a.quiet(10)
    becomes(lambda: a.email("Two to see") and a.email("For the team"), "her letters are there", 25)
    errors = lambda: [x.get("error") for x in a.model("none")["accounts"] if x.get("error")]
    state = lambda: (ana.where("One to see"), sorted(ana.keywords("One to see")), ana.where("Two to see"), sorted(ana.keywords("Two to see")), sorted(x["name"] for x in ana.boxes()))
    before = state()
    a.do('click "Look" treeitem', "wait 500"); a.shot("look-0")
    for deed in ("star", "unread", "read", "pin", "archive", "delete", "spam", "mute", "to-inbox", "delete-forever", "snooze", "label", "move"):
        a.do('click "Outside, One to see"', "wait 200")
        ok = a.tell(f"cmd {deed}")[0]; a.tell("wait 400")
        if deed in ("star", "archive", "label", "move"): a.shot("look-" + deed)
        a.tell("key esc"); a.tell("wait 150"); a.quiet(10); time.sleep(.6)
        now = state(); e = errors()
        shown = a.tell('expect "The server does not allow this."')[0]
        check(now == before and not e and not shown, f"{deed}: nothing asked that is refused", (ok, now, e, shown))
        a.do('click "Look" treeitem', "wait 200")
    # by mouse
    a.do('dragover "Outside, One to see" listitem "Paper" treeitem', "wait 200"); a.shot("look-onto-label"); a.do("release", "wait 300"); a.quiet(10)
    a.do('dragover "Outside, One to see" listitem "Starred" treeitem', "wait 200"); a.shot("look-onto-star"); a.do("release", "wait 300"); a.quiet(10); time.sleep(1)
    check(state() == before and not errors(), "dropped on a label and on Starred: nothing refused", (state(), errors()))
    a.do('rclick "Look" treeitem', "wait 300"); a.shot("look-menu"); a.do("key esc", "wait 200")
    a.do('drag "Look" treeitem "Team" treeitem', "wait 500"); a.quiet(10); time.sleep(1)
    check(state() == before and not errors(), "the mailbox stays where it is", (state(), errors())); a.shot("look-dragged")
    a.do('rclick "Outside, One to see"', "wait 300"); a.shot("look-row-menu"); a.do("key esc")
    # Mark all as read: its key, and the menu of the list
    a.do('click "Look" treeitem', "wait 300", 'click "Sort"', "wait 300"); a.shot("look-sort"); a.do("key esc", "wait 200", "key ctrl+shift+r"); a.quiet(10); time.sleep(1)
    check(state() == before and not errors(), "Ctrl+Shift+R: nothing asked that is refused", (state(), errors())); a.shot("look-all-read")
    # What is refused all the same: the right is taken away between the look and the deed (what the program knows to be forbidden it does not ask, 340).
    # With one account, then in Georgian with two
    def too_late(press, said=()):
        """The star in Team, the program still believing that it may: it stands while the right goes, and has the key before it can hear of it"""
        ana.ask("Mailbox/set", update={ana.box("Team")["id"]: {f"shareWith/{b}": full}}); a.do("cmd refresh"); a.quiet(15); time.sleep(3)
        a.do(*press); a.quiet(10); check("$flagged" not in ana.keywords("For the team") and errors() == list(said), "before it: no star, and nothing more refused", (ana.keywords("For the team"), errors()))
        a.p.send_signal(signal.SIGSTOP); ana.ask("Mailbox/set", update={ana.box("Team")["id"]: {f"shareWith/{b}": {"mayReadItems": True}}})
        a.p.stdin.write(b"cmd star\nwait 60\n"); a.p.send_signal(signal.SIGCONT); did = a.line(20); a.line(20)
        star = "star" in str((a.email("For the team") or {}).get("flags")); check(did, "it could be pressed", did); note(f"starred here first: {star}")
    too_late(('click "Team" treeitem', "wait 300", 'click "Outside, For the team"', "wait 300"))
    becomes(lambda: a.tell('expect "The server does not allow this."')[0], "said over the columns", 20)
    check("another mailbox" not in str(errors()), "and it does not blame another mailbox: the letter lies in this one only (442)", errors())
    a.shot("refused-en"); same(lambda: "star" in str(a.email("For the team")["flags"]), False, "and the star is gone again", 10); check("$flagged" not in ana.keywords("For the team"), "the server never had it", ana.keywords("For the team"))
    a.do('click "Undo" button', "wait 600") if a.tell('expect "Undo" button')[0] else note("no Undo any more")
    a.quiet(10); a.shot("refused-undo"); check(ana.where("For the team") == ["Team"] and "$flagged" not in ana.keywords("For the team"), "Undo of what was refused does no harm", (ana.where("For the team"), ana.keywords("For the team")))
    a.do('click "Close" button', "wait 300"); check(not a.tell('expect "The server does not allow this."')[0], "what was said can be put away")
    a.do("cmd settings", 'click "Accounts" tab', 'click "Add an account" button', "wait 400"); sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in too", 20); a.do("wait 300", 'click "Open the inbox"', "wait 600")
    a.do("cmd settings", 'click "General" tab', 'click "Language"', 'click "ქართული" menuitem', "wait 300"); a.tell("key esc"); a.tell("key esc")
    team = next(x for x in a.model("none")["boxes"] if x["name"] == "Team"); owners = [x for x in a.model("none")["accounts"]]
    note(str([(x["id"], x["email"]) for x in owners]) + str([(x["id"], x["account"]) for x in a.model("none")["boxes"] if x["name"] == "Team"]))
    # Two accounts, in Georgian: the refusal names whose it is
    who = next(x["email"] for x in owners if x["id"] == team["account"])
    for go in range(5):  # ana's own account is open as well, so the program may hear of it first and not ask at all: then once more
        too_late((f'do box-open "{who}/Team"', "wait 400", 'click "Outside, For the team" listitem', "wait 300"), errors())
        if until(lambda: errors() and "server does not" not in str(errors()), 8): break
    note(f"caught at try {go + 1}"); time.sleep(1); a.shot("two-ka")
    said = errors(); check(said and "server does not" not in str(said), "said, and in Georgian", said)
    becomes(lambda: any(a.tell(f'expect "{x}: {said[0]}"')[0] for x in ("ana", "ana@example.org", "Ana Test", "Beka Test", "Shared by ana")), "with the name of the account, after the one before", 25) if said else None; a.shot("two-ka-2")
    a.quit()
sys.exit(kit.run([]))
