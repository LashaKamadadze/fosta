"""ana shows beka a mailbox and her calendar; what beka finds in the program. Run by shared.sh."""
import os, sys, time, datetime
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit

ana, beka = Server("ana"), Server("beka")
@test("A07", "D06")
def shared():
    deliver("ana", "For both"); until(lambda: ana.email("For both")); deliver("beka", "Only for Beka")
    b, inbox = beka.id, ana.box(role="inbox")["id"]
    r = ana.ask("Mailbox/set", update={inbox: {f"shareWith/{b}": {"mayReadItems": True, "maySetSeen": True}}},
                create={"t": {"name": "Team", "shareWith": {b: {"mayReadItems": True, "mayAddItems": True, "mayRemoveItems": True, "maySetSeen": True, "maySetKeywords": True}}}})
    check(r.get("created"), "shared by the server", r)
    cal = ana.ask("Calendar/get", ids=None)["list"][0]["id"]
    ana.ask("Calendar/set", update={cal: {f"shareWith/{b}": {"mayReadItems": True, "mayReadFreeBusy": True}}})
    day = datetime.date.today().isoformat()
    ana.ask("CalendarEvent/set", create={"e": {"uid": "shared-2", "calendarIds": {cal: True}, "title": "Dentist of Ana", "start": f"{day}T12:00:00", "timeZone": "Asia/Tbilisi", "duration": "PT1H"}})
    a = App("two", size="1400x960")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.tell('expect "Shared by"')[0], "the sidebar says whose mail it is", 25)
    a.do('expect "Team" treeitem', "wait 1500"); a.shot("shared-side")
    becomes(lambda: a.email("For both"), "her letter is there", 15)
    a.do('click "Team" treeitem', "wait 300", "cmd go-calendar", "wait 1500"); a.shot("shared-calendar")
    becomes(lambda: a.tell('expect "Dentist of Ana" event')[0], "her event is in the calendar", 25)
    # The sidebar keeps to the rights (340): out of her inbox letters can only be copied (the server ties the star to maySetSeen, so that cannot be shown here)
    a.do("cmd go-mail", "wait 300")
    m = a.model("none")
    hers = next(b for b in m["boxes"] if b["role"] and b["name"] == ana.box(role="inbox")["name"] and b["account"] == next(t["account"] for t in m["boxes"] if t["name"] == "Team"))
    owner = next(x["email"] for x in m["accounts"] if x["id"] == hers["account"])
    a.do("size 1400 1500 1", "wait 300"); a.shot("shared-tall")
    a.do(f'do box-open "{owner}/{hers["name"]}"', "wait 500", 'expect "Outside, For both" listitem')
    a.do('dragover "Outside, For both" listitem "Team" treeitem', "wait 200", 'expect "Copy" label'); a.shot("shared-copy"); a.do("release", "wait 300")
    same(lambda: ana.where("For both"), ["Team", "inbox"], "a copy: it stays in her inbox", 15)
    a.quit()
sys.exit(kit.run([]))
