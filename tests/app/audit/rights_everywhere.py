"""340, 380, 381: a letter that may only be read, seen in its mailbox, in All mail, Unread, Today, a search, a window of its own, among several, and
dropped on things: no deed asks the server for what it refuses; what is allowed goes.   RUN=../audit/rights_everywhere.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
R = lambda *k: {x: True for x in k}
KINDS = {"Look": R("mayReadItems"), "Every": R("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}
DEEDS = ("star", "unread", "read", "toggle-read", "pin", "archive", "delete", "spam", "mute", "to-inbox", "delete-forever", "snooze", "label", "move")
KEYS = ("s", "u", "shift+i", "shift+u", "p", "e", "delete", "!", "m", "shift+e", "shift+delete", "b", "l", "v")
@test("340", "380", "381")
def everywhere():
    for k, r in KINDS.items():
        check(ana.ask("Mailbox/set", create={"x": {"name": k, "shareWith": {beka.id: r}}}).get("created"), f"{k} is shared")
        for i in range(1, 5): deliver("ana", f"{k} {i}")
        until(lambda: ana.email(f"{k} 4"), 20)
        for i in range(1, 5): ana.ask("Email/set", update={ana.email(f"{k} {i}")["id"]: {"mailboxIds": {ana.box(k)["id"]: True}}})
    for i in range(1, 4): deliver("beka", f"Mine {i}")
    a = App("every", size="1500x1300"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); a.tell('do label-new "Paper"')
    becomes(lambda: a.email("Every 4") and a.email("Look 4") and a.email("Mine 3"), "all letters are there", 30)
    errors = lambda: [x["error"] for x in a.model("none")["accounts"] if x["error"]]
    state = lambda: {s: (ana.where(s), sorted(ana.keywords(s))) for s in ("Look 1", "Look 2")}
    first = state(); boxes = sorted(b["name"] for b in ana.boxes()); bad = []; picked = []; tries = 0
    def quiet(what):
        nonlocal tries; tries += 1; a.tell("key esc"); a.tell("wait 80"); a.tell("key esc"); a.quiet(10); time.sleep(.25); now = state()
        if now != first or errors() or sorted(b["name"] for b in ana.boxes()) != boxes or a.tell('expect "The server does not allow this." alert')[0]: bad.append((what, now, errors())); a.shot("every-" + str(len(bad)))
    # `expect` waits a second when nothing is there: patience is cut for this
    row = lambda s: f'"Outside, {s}" listitem'
    places = {"its mailbox": ('click "Look" treeitem',), "All mail": ("cmd go-all",), "Unread": ('click "Unread" treeitem',), "Today": ('click "Today" treeitem',), "a search": ("key /", "type subject:Look", "key enter")}
    for place, way in places.items():
        for n, deed in enumerate(DEEDS):
            a.do("cmd go-inbox", "wait 60", *way, "wait 200"); a.tell(f"click {row('Look 1')}"); a.tell("wait 150")
            a.tell(f"cmd {deed}" if n % 2 else f"key {KEYS[n]}"); a.tell("wait 150")
            if deed in ("label", "move") and a.tell('expect "Label" text' if deed == "label" else 'expect "Move to" text')[0]:  # else the letters would be keys
                picked.append(f"{place}: {deed}"); a.tell("type Pap" if deed == "label" else "type Every"); a.tell("wait 100"); a.tell("key enter"); a.tell("wait 100")
            if deed == "snooze": a.tell("key enter"); a.tell("wait 100")
            if deed == "delete-forever" or deed == "delete": a.tell('click "Delete" button'); a.tell("wait 100")
            quiet(f"{place}: {deed}")
        a.shot("every-" + place.replace(" ", "-"))
    note(f"a picker opened for {picked}; {tries} deeds in {len(places)} places"); check(not bad, "nothing was asked that is refused", bad[:6]); bad.clear()
    # Its own window; right click; dropped on a label, on Starred, on Archive, Trash, Spam and a mailbox of one's own
    a.do("cmd go-all", "wait 200", f"click {row('Look 1')}", "wait 200", "key shift+o", "wait 500")
    if a.tell("window 1")[0]:
        for k in KEYS: a.tell("window 1"); a.tell(f"key {k}"); a.tell("wait 120"); a.tell("key enter") if k == "b" else a.tell("key esc") if k in "lv" else None; a.tell("wait 80")
        a.shot("every-window"); a.tell("window 0"); quiet("a window of its own")
    for to in ("Paper", "Starred", "Archive", "Trash", "Spam", "Inbox", "Every"):
        a.do("cmd go-all", "wait 250"); a.tell(f'drag {row("Look 2")} "{to}" treeitem'); a.tell("wait 250"); a.tell('click "Delete" button'); a.tell("wait 100")
        if to == "Every":  # out of Look nothing can be taken: a copy is right, and it is the owner's as well
            a.quiet(10); time.sleep(.5); check("Look" in ana.where("Look 2") and not errors(), "onto a mailbox that takes letters: at most a copy", (ana.where("Look 2"), errors())); note(f"onto Every: {ana.where('Look 2')}")
            if len(ana.where("Look 2")) > 1: first["Look 2"] = (ana.where("Look 2"), first["Look 2"][1])
        quiet(f"dropped on {to}")
    check(not bad, "nor dropped, nor in its own window", bad)
    # Several: one of one's own, one that may only be read, one with every right but no Archive there
    bad.clear(); a.do("cmd go-all", "wait 300", f"click {row('Mine 1')}", "wait 150", "hold ctrl", f"click {row('Look 1')}", f"click {row('Every 1')}", "hold", "wait 150"); a.shot("every-three"); a.do("key e", "wait 500"); a.shot("every-three-after"); check(not a.tell('expect "Archived 3 conversations" alert')[0], "it does not say that three were archived")
    a.quiet(10); same(lambda: beka.where("Mine 1"), ["archive"], "of three the own one is archived", 10); check(ana.where("Every 1") == ["Every"] and ana.where("Look 1") == first["Look 1"][0] and not errors(), "and the others stay, nothing refused", (ana.where("Every 1"), errors()))
    a.do("key ctrl+z", "wait 400"); a.quiet(10); same(lambda: beka.where("Mine 1"), ["inbox"], "one Undo brings it back", 10); check(state() == first, "and changes nothing else", state())
    # What the rights do allow
    a.do("cmd go-all", "wait 300", f"click {row('Every 2')}", "wait 200", "key s", "wait 300"); a.quiet(10); same(lambda: "$flagged" in ana.keywords("Every 2"), True, "a star where keywords are allowed", 10)
    a.do("key delete", "wait 300"); a.shot("every-delete"); check(ana.where("Every 2") == ["Every"], "Delete asks first"); a.tell("key tab"); a.tell("key enter"); a.quiet(10)
    same(lambda: ana.where("Every 2"), None, "and deletes for good when one says so, some seconds later as with one's own", 40); check(not errors(), "nothing refused", errors())
    # Whoever answers late, in Georgian, with ana's own account beside it: the same letter twice, once with all rights
    a.do("cmd settings", 'click "Accounts" tab', 'click "Add an account" button', "wait 400"); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in too", 30); a.do("wait 300", 'click "Open the inbox"', "wait 600")
    a.do("cmd settings", 'click "General" tab', 'click "Language"', 'click "ქართული" menuitem', "wait 300"); a.tell("key esc"); a.tell("key esc")
    # On 1.3.2 both are called ana@example.org, and a mailbox is found by the name of its account: the shared one was here first, and with its heading shut only ana's own is left
    m = a.model("none"); looks = sorted((x for x in m["boxes"] if x["name"] == "Look"), key=lambda x: x["account"]); lent, own = looks[0], looks[-1]
    mail = {x["id"]: x["email"] for x in m["accounts"]}; check(lent["account"] < own["account"], "it is there twice", looks)
    a.do(f'do box-open "{mail[lent["account"]]}/Look"', "wait 400", "key j", "wait 200", "key e", "wait 400"); a.shot("every-ka"); a.quiet(10); time.sleep(.5); check(state()["Look 1"] == first["Look 1"] and ana.where("Look 4") == ["Look"] and not errors(), "as beka it may not", (state(), errors()))
    if mail[lent["account"]] != mail[own["account"]]: a.do("key esc", f'do box-open "{mail[own["account"]]}/Look"')
    else: a.do("key esc", 'click "გიზიარებთ ana"', "wait 400", 'click "Look" treeitem')
    a.do("wait 400", f"click {row('Look 4')}", "wait 200"); a.shot("every-own"); a.do("key e", "wait 400"); a.quiet(10); same(lambda: ana.where("Look 4"), ["archive"], "as ana it may", 10); check(not errors(), "nothing refused", errors())
    a.quit()
sys.exit(kit.run([]))
