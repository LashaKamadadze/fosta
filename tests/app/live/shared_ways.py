"""Mailboxes that somebody shares, with different rights (380, 381, 384 to 388, 395): nothing is offered that would be refused, what is
grey says why, what is said to be done was done, with its true number.   RUN=shared_ways.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
os.environ["FOSTA_PATIENCE"] = "1" # it asks for three sentences in turn, and the message goes after a while
from kit import *
import kit

ana, beka = Server("ana"), Server("beka")
R = lambda *k: {x: True for x in k}
KINDS = {"Look": R("mayReadItems"), "Mark": R("mayReadItems", "maySetSeen", "maySetKeywords"),
         "Add": R("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems"),
         "Every": R("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}
app = [None]
def refused(): return [x.get("error") for x in app[0].model("none")["accounts"] if x.get("error")]
def row(s): return f'"Outside, {s}" listitem'
def see(a, box): a.do("key esc", f'click "{box}" treeitem', "wait 400")
def alert(a, text): return a.tell(f'expect "{text}" alert')[0]
def here(s): return sorted(x.lower() for x in (app[0].email(s) or {}).get("where") or [])
def there(s): return sorted(x.lower() for x in ana.where(s) or [])
def untouched(what, s, box):
    time.sleep(.4)
    check(there(s) == [box.lower()] and here(s) == [box.lower()] and not refused(), f"{what}: nothing was changed, and nothing refused", (there(s), here(s), refused()))

@test("shared")
def comes_in():
    for k, r in KINDS.items():
        check(ana.ask("Mailbox/set", create={"x": {"name": k, "shareWith": {beka.id: r}}}).get("created"), f"{k} is shared")
    for k in reversed(KINDS): # those that may only be read on top
        for i in range(1, 8): deliver("ana", f"{k} {i}")
    until(lambda: ana.email("Look 7"), 10); time.sleep(1)
    for k in KINDS:
        for i in range(1, 8): ana.ask("Email/set", update={ana.email(f"{k} {i}")["id"]: {"mailboxIds": {ana.box(k)["id"]: True}}})
    deliver("beka", "My own")
    a = app[0] = App("ways", size="1400x2700") # room for all 29: which of those of one second is the last differs
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.email("Look 7") and a.email("Every 7") and a.email("My own"), "the letters are there", 25)
    a.shot("ways-0")
    check(a.tell('expect "Shared by ana" button')[0], "the heading is short")

@test("380")
def in_all_mail():
    """Seen from anywhere, the rights are those of the mailbox the letter lies in"""
    a = app[0]
    a.do("cmd go-all", "wait 500", f"click {row('Look 1')}", "wait 700")
    for key in ("e", "delete", "!", "s", "shift+u"): a.do(f"key {key}", "wait 200")
    check(alert(a, "ana lets you only read “Look”."), "a key says why nothing is done"); a.shot("ways-look")
    untouched("Look, by keys", "Look 1", "Look")
    a.do(f"rclick {row('Look 2')}", "wait 200"); check(a.tell('expect "ana lets you only read “Look”." heading')[0], "its menu says why the entries are grey"); a.shot("ways-menu"); a.do("key esc", "wait 200")
    a.do('rclick "Look" treeitem', "wait 200"); check(a.tell('expect "ana lets you only read “Look”." heading')[0], "the menu of the mailbox too"); a.shot("ways-menu-box"); a.do("key esc", "wait 200")
    a.do(f"click {row('Look 2')}", "wait 600", 'move "Archive" button', "wait 900"); check(a.tell('tells "Archive" ana lets you only read “Look”.')[0], "a grey button has its name, and the reason beside it", a.tell('tells "Archive" ana lets')); a.shot("ways-tools")
    a.do(f"drag {row('Look 2')} \"Every\" treeitem", "wait 300"); untouched("Look, dragged", "Look 2", "Look")
    # Three, one of them allowed
    a.do("key esc", f"click {row('Look 3')}", "hold ctrl", f"click {row('Mark 3')}", f"click {row('Every 7')}", "hold", "check selected 3", "cmd star", "wait 600")
    same(lambda: ["$flagged" in ana.keywords(s) for s in ("Look 3", "Mark 3", "Every 7")], [False, True, True], "the star goes to those that may have one", 10)
    a.do("key esc", "wait 200"); a.shot("ways-three"); check(not refused(), "nothing was refused", refused())

@test("380", "441")
def each_by_its_own_rights():
    """Several with different rights, in both orders: what may goes, the number is true, and nothing is destroyed that could go to the trash"""
    a = app[0]; q1 = "Delete this letter for good?"
    def choose(*those): a.do("key esc", "wait 200", f"click {row(those[0])}", "hold ctrl", *[f"click {row(x)}" for x in those[1:]], "hold", f"check selected {len(those)}", "wait 200")
    def begins(text): return any(a.tell(f'expect "{text} {why}"')[0] for why in ("ana lets you only read “Look”.", "ana does not share Archive with you.", "ana does not share Trash with you."))
    a.do("size 1400 3000 1", "cmd go-all", "wait 300") # so high that no message lies on a row that is clicked
    for order in (("My own", "Look 6", "Every 5"), ("Look 6", "Every 5", "My own"), ("Every 5", "Look 6", "My own")):
        n = ", ".join(order)
        choose(*order); a.do("key e", "wait 300"); a.shot("ways-each-archive")
        check(begins("Archived: My own. 2 letters stay."), f"{n}, archive: one went, two stay"); a.do("key ctrl+z", "wait 300")
        choose(*[x for x in order if x != "My own"])
        if order[0] == "My own": check(a.tell('tells "Archive" disabled')[0] and a.tell('tells "Snooze" disabled')[0], "the page is as grey as the tools above the list"); a.shot("ways-each-page")
        a.do("key delete", "wait 300"); a.shot("ways-each-ask")
        check(a.tell(f'expect "{q1}" dialog')[0] and a.tell(f'tells "{q1}" One letter stays. ana lets you only read “Look”.')[0], f"{n}, delete without one's own: it asks about one, and says that one stays")
        a.do('click "Cancel" button', "wait 200")
        choose(*order); a.do("key delete", "wait 500"); a.shot("ways-each-both")
        check(a.tell(f'expect "{q1}" dialog')[0] and here("My own") == ["trash"], f"{n}, delete: one's own is in the trash, and it asks about one", here("My own"))
        check(a.tell(f'tells "{q1}" Every 5')[0] and a.tell("check selected 1")[0], "it says which one, and that one is still chosen")
        a.do('click "Cancel" button', "wait 200"); a.quiet(8)
        check(there("Every 5") == ["every"] and there("Look 6") == ["look"], "nothing was destroyed", (there("Every 5"), there("Look 6")))
        beka.ask("Email/set", update={beka.email("My own")["id"]: {"mailboxIds": {beka.box(role="inbox")["id"]: True}}}); a.do("key ctrl+r"); becomes(lambda: here("My own") == ["inbox"], "back in the inbox", 20)
    choose("Every 5", "Look 6"); a.do("key delete", "wait 300", 'click "Delete" button', "wait 300"); a.shot("ways-each-gone")
    check(a.tell('expect "Deleted for good. One letter stays. ana lets you only read “Look”."')[0], "and says it afterwards")
    check(until(lambda: ana.where("Every 5") is None, 15) and there("Look 6") == ["look"] and not refused(), "one is gone, one is there, nothing was refused", (ana.where("Every 5"), refused()))
    a.do("size 1400 2300 1", "wait 200")

@test("381")
def every_right_but_no_trash():
    a = app[0]; see(a, "Every"); a.do(f"click {row('Every 1')}", "wait 600"); a.shot("ways-every")
    a.do("key e", "wait 200"); check(alert(a, "ana does not share Archive with you."), "Archive says why")
    a.do("key !", "wait 200"); check(alert(a, "ana does not share Spam with you."), "Spam says why")
    untouched("Every", "Every 1", "Every")
    a.do("key delete", "wait 400"); a.shot("ways-doom")
    check(a.tell('expect "Delete" button')[0] and there("Every 1") == ["every"], "Delete asks, for it is for good")
    a.do('click "Delete" button', "wait 300"); becomes(lambda: not ana.email("Every 1"), "and then it is gone", 25)
    check(not refused() and [b["name"] for b in ana.boxes() if b["name"] in ("Archive", "Trash", "Spam")] == [b["name"] for b in ana.boxes() if b["name"] in ("Archive", "Trash", "Spam")], "no refusal")
    a.do(f"drag {row('Every 2')} \"Trash\" treeitem", "wait 300"); untouched("Every, dropped on one's own trash", "Every 2", "Every")

@test("384", "385")
def moving():
    a = app[0]; see(a, "Every"); a.do(f"click {row('Every 4')}", "wait 500", "key v", "wait 400"); a.shot("ways-move")
    check(a.tell('expect "Add" menuitem')[0] and a.tell('absent "Look" menuitem')[0] and a.tell('absent "Mark" menuitem')[0], "only what takes letters is offered")
    a.do("type Brandnew", "wait 200"); check(a.tell('absent "Create" menuitem')[0], "and nothing is made there"); a.shot("ways-none")
    a.do("key ctrl+a", "type add", "key enter", "wait 500"); a.shot("ways-stuck")
    check(alert(a, "Moved to Add. ana does not let you take letters out of “Add”."), "the way back is not offered")
    check(a.tell('absent "Undo" button')[0], "no button for it"); a.do("key ctrl+z", "wait 500"); a.shot("ways-undo")
    check("$flagged" in ana.keywords("Every 7") and alert(a, "ana does not let you take letters out of “Add”."), "Ctrl+Z says it too, and does not take back something else instead")
    same(lambda: there("Every 4"), ["add"], "and it stays where it was put", 10); check(not refused(), "nothing was refused", refused())

@test("386", "387")
def said():
    a = app[0]; see(a, "Look"); a.do(f"click {row('Look 4')}", "wait 500"); a.shot("ways-grey")
    a.do("cmd mark-all-read", "wait 300"); check(alert(a, "ana lets you only read “Look”."), "all as read: says why")
    # One of them lies in Every as well
    i = ana.email("Look 5")["id"]
    ana.ask("Email/set", update={i: {f"mailboxIds/{ana.box('Every')['id']}": True}}); a.do("key ctrl+r"); becomes(lambda: here("Look 5") == ["every", "look"], "one lies in both", 15)
    note("a letter in two mailboxes, a star by the server: " + str(ana.ask("Mailbox/get", ids=None)["list"][0].get("name")))
    before = a.tell("print x")[1]
    a.do("cmd mark-all-read", "wait 400"); a.shot("ways-both"); check(not refused(), "nothing refused", refused()); note(before)

@test("rights change")
def taken_away_meanwhile():
    """The program believes it may, the server says no by now: it comes back, with a word"""
    a = app[0]; see(a, "Every"); a.do(f"click {row('Every 6')}", "wait 500")
    a.p.send_signal(signal.SIGSTOP)
    ana.ask("Mailbox/set", update={ana.box("Every")["id"]: {f"shareWith/{beka.id}": KINDS["Look"]}})
    a.p.stdin.write(b"cmd delete-forever\\nwait 100\\n".replace(b"\\n", b"\n")); a.p.send_signal(signal.SIGCONT); a.line(20); a.line(20)
    a.tell('click "Delete" button'); time.sleep(15); a.shot("ways-late")
    check(there("Every 6") == ["every"], "it is still there on the server", there("Every 6")); check(until(lambda: here("Every 6") == ["every"], 10), "and here again", here("Every 6"))
    ana.ask("Mailbox/set", update={ana.box("Every")["id"]: {f"shareWith/{beka.id}": KINDS["Every"]}}); time.sleep(2)

@test("395")
def share_taken_back():
    a = app[0]; see(a, "Mark"); a.do(f"click {row('Mark 5')}", "wait 600")
    ana.ask("Mailbox/set", update={ana.box("Mark")["id"]: {"shareWith": {}}}); a.do("wait 500", "key ctrl+r")
    got = until(lambda: alert(a, "ana no longer shares “Mark” with you."), 20); a.shot("ways-gone")
    check(got, "it is said"); check(a.tell("check box Inbox")[0] and a.tell("check open no")[0], "one is in the inbox, and the letter is closed")
    a.quit()

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "comes_in" or not names or any(n in t[0].__name__ for n in names)]
code = kit.run([])
if app[0] and app[0].p.poll() is None: app[0].quit()
sys.exit(code)
