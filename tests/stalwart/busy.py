"""When guests are free and when they are busy: the whole program against the real
server, which answers for others (Principal/getAvailability). Run by busy.sh."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../app/live"))
from kit import *
import kit

ana, dato = Server("ana"), Server("dato")

@test("D04")
def guests_busy():
    """Dato lets Ana see when he is busy, not with what; of Big she may see nothing."""
    cal = dato.ask("Calendar/get", ids=None)["list"][0]["id"]
    r = dato.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal: True}, "title": "Secret of Dato", "uid": "dato-1",
                                                    "start": "2031-03-20T15:30:00", "timeZone": "Asia/Tbilisi", "duration": "PT1H30M"}})
    check(r.get("created"), "made", r)
    r = dato.ask("Calendar/set", update={cal: {f"shareWith/{ana.id}": {"mayReadFreeBusy": True}}})
    check(r.get("updated") is not None, "shared", r)
    a = App("one")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500", "cmd go-calendar", "wait 300")
    def ask(who):
        a.do("key c", "wait 200", "type Tea 20 march 2031 16:00", 'click "More details"', "wait 300", 'click "Guests" text', f"type {who}@example.org,", "wait 700")
    ask("dato")
    m = a.json("calendar")
    check(not any("Secret" in e["title"] for e in m["events"]), "his event is not here", m["events"])
    if not a.tell('expect "Someone is busy. Move to 17:00"')[0]: a.do('expect "Someone is busy. Move to 5:00 PM"')
    a.shot("busy")
    a.tell('click "Someone is busy. Move to"')
    a.do("wait 200", 'expect "Everyone is free, as far as Fosta can see."')
    a.shot("free")
    a.do("key esc", "wait 200", 'click "Leave"', "wait 300")
    ask("big")
    a.do('expect "Their calendars cannot be seen from here."')
    a.shot("unknown")
    a.do("key esc", "wait 200", 'click "Leave"', "wait 300")
    a.quit()

sys.exit(kit.run(sys.argv[1:]))
