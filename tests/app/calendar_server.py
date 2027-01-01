"""Sharing a calendar in the dialog, and the busy times of guests. Run by calendar_server.sh."""
import base64, json, os, re, sys, threading, time, urllib.request
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "live"))
import kit
from kit import *

ana, beka, dato, big = Server("ana"), Server("beka"), Server("dato"), Server("big")
app = [None, None]

def calendar(s):
    return s.ask("Calendar/get", ids=None, properties=["id", "name", "shareWith", "isDefault"])["list"][0]  # shareWith comes only when it is named
CAL = calendar(ana)["name"]  # 0.15: "Stalwart Calendar (ana)", 1.x with the whole address
def may(s, other):
    """What s allows the other one in her calendar, None: nothing."""
    r = {k: v for k, v in ((calendar(s).get("shareWith") or {}).get(other.id) or {}).items() if v}
    return "write" if r.get("mayWriteAll") or r.get("mayUpdateOwn") or r.get("mayWriteOwn") else "read" if r.get("mayReadItems") else "busy" if r else None
def settled(who, want, what):
    return same(lambda: may(ana, who), want, what)
def has(a, name, role=""):
    return a.tell(f'expect "{name}" {role}'.strip())[0]

@test("D06")
def share():
    a = app[0] = App("one")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana")
    becomes(lambda: has(a, "Open the inbox"), "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500", "cmd go-calendar", "wait 500")
    def dialog():
        a.do(f'rclick "{CAL}" checkbox', "wait 200", 'click "Share" menuitem', "wait 300")
    dialog()
    becomes(lambda: has(a, "Nobody but you."), "nobody sees it at first")
    a.shot("share-empty")
    # What will happen is said before it does
    a.do("type beka@example.org", "wait 100", 'expect "beka@example.org will see every event in this calendar with its place, guests and notes, but cannot change anything."')
    check(may(ana, beka) is None, "nothing has happened yet")
    a.shot("share-before")
    a.do('click "Share" button', 'expect "Is this who you mean?"', 'click "Share" button')
    settled(beka, "read", "beka may read")
    becomes(lambda: not has(a, "Nobody but you."), "the list has somebody")
    a.shot("share-one")
    # Somebody the server does not know
    a.do('click "Who should see it" text', "type nobody@elsewhere.example", 'click "Share" button', "wait 1500")
    a.shot("share-refused")
    check(not has(a, "nobody@elsewhere.example will see"), "it is said why not")
    check(set((calendar(ana).get("shareWith") or {})) == {beka.id}, "and nobody else sees it")
    # A second one, who may change it
    a.do('click "Who should see it" text', "key ctrl+a", "type dato@example.org", "wait 100")
    a.do('click "What they may do"', "wait 200", 'click "Can read and change"', "wait 200")
    a.do('expect "dato@example.org will see every event in this calendar with its place, guests and notes, and can add, change and delete events."', 'click "Share" button', 'expect "Is this who you mean?"', 'click "Share" button')
    settled(dato, "write", "dato may change it")
    a.do("wait 500")
    a.shot("share-two")
    # How it looks in the light, in little room and in Georgian is in the pictures
    for theme in ("light", "dark"):
        a.do(f"theme {theme}", "wait 200")
        a.shot(f"share-{theme}")
    a.do("size 420 800 1", "wait 300")
    a.shot("share-narrow")
    a.do("size 1500 940 1", "wait 300")
    # A right that is changed is asked about, too
    a.do('click "What Dato Test may do"', "wait 300")
    a.shot("share-menu")
    a.do('click "Can see when you are busy"', "wait 300", 'expect "Change what they may do?"')
    a.shot("share-change")
    a.do('click "Change" button')
    settled(dato, "busy", "dato sees only when she is busy")
    a.do("wait 500")
    # Taken back: a question first, and no answer changes nothing
    a.do('click "Stop sharing" button', "wait 300", 'expect "Stop sharing?"')
    a.shot("share-ask")
    a.do("key esc", "wait 300")
    check(may(ana, beka) == "read" and may(ana, dato) == "busy", "Esc changes nothing")
    for left in (1, 0):
        a.do('click "Stop sharing" button', "wait 300", 'click "Stop sharing" button')
        same(lambda: len(calendar(ana).get("shareWith") or {}), left, f"{left} left")
        a.do("wait 600")
    becomes(lambda: has(a, "Nobody but you."), "nobody again")
    a.do('click "Done"', "wait 300")
    check(not has(a, "Who sees it now"), "closed")

@test("D06")
def both_ends():
    """ana shares in her program; beka, in a program of his own, sees it, may change it, and sees it no more. Nobody presses refresh."""
    a, b = app[0], App("two", size="1400x960")
    b.do('expect "Welcome to Fosta"')
    sign_in(b, "beka")
    becomes(lambda: has(b, "Open the inbox"), "beka is in", 20)
    b.do("wait 300", 'click "Open the inbox"', "wait 500", "cmd go-calendar", "wait 500")
    name, own = calendar(ana)["name"], calendar(beka)["name"]
    names = lambda: [c["name"] for c in b.json("calendar")["calendars"]]
    titles = lambda who: [e["title"] for e in who.json("calendar")["events"]]
    a.do("key c", "wait 200", "type Choir 20 march 2031 18:00", "key enter", "wait 500")
    def share(right):
        a.do(f'rclick "{name}" checkbox', "wait 200", 'click "Share" menuitem', "wait 800", *right, "wait 800", 'click "Done"', "wait 300")
    def timed(fn, what, seconds=100):
        t = time.time()
        if becomes(fn, what, seconds):
            note(f"{what}: after {time.time() - t:.0f} s")
    share(["type beka@example.org", 'click "Share" button', 'expect "Is this who you mean?"', 'click "Share" button'])
    timed(lambda: name in names() and "Choir" in titles(b), "her calendar reaches his program with its events")
    b.do("key t", "key a", "wait 300", 'expect "Shared by ana"')
    b.shot("ends-read")
    cal = lambda: next(c for c in b.json("calendar")["calendars"] if c["name"] == name)
    # His own view of it: a colour and hiding it are his, and stay after a restart
    b.do(f'click "{name}" checkbox', "wait 1500")
    check(not cal()["visible"], "he can hide it", cal())
    b.quit()
    b = App("two", size="1400x960")
    b.do("wait 1000", "cmd go-calendar", "wait 1500")
    same(lambda: cal()["visible"], False, "hidden after a restart, too")
    b.do(f'click "{name}" checkbox', "wait 500")
    # Now he may change it: something of his goes into her calendar
    share([f'click "What Beka Test may do"', "wait 300", 'click "Can read and change"', "wait 300", 'click "Change" button'])
    timed(lambda: not cal()["readonly"], "he learns that he may change it")
    b.do("key c", "wait 200", "type Solo of Beka 21 march 2031 18:00", "wait 200", 'click "Calendar" button', "wait 300", f'click "{name}" menuitem', "wait 200", "key enter", "wait 500")
    b.shot("ends-write")
    timed(lambda: "Solo of Beka" in titles(a), "his event reaches her program")
    # And no longer
    share(['click "Stop sharing" button', "wait 300", 'click "Stop sharing" button'])
    timed(lambda: names() == [own], "it is gone from his program")
    b.shot("ends-gone")
    b.quit()

@test("D06")
def read_only():
    """One that is only shared with us does not offer it."""
    a = app[0]
    cal = calendar(beka)["id"]
    r = beka.ask("Calendar/set", update={cal: {f"shareWith/{ana.id}": {"mayReadItems": True, "mayReadFreeBusy": True}}})
    check(cal in (r.get("updated") or {}), "beka shares", r)
    a.do("cmd refresh")
    if not check(until(lambda: any("beka" in c["name"].lower() for c in a.json("calendar")["calendars"]), 90), "beka's calendar arrives", a.json("calendar")["calendars"]):
        return
    a.do("wait 500", f'rclick "{calendar(beka)["name"]}" checkbox', "wait 300", 'expect "Export as a file"')
    check(not has(a, "Share", "menuitem"), "no Share for it")
    a.do("key esc", "wait 200")

@test("D04")
def busy():
    """dato shows when he is busy, not with what; big shows nothing."""
    a, cal = app[0], calendar(dato)["id"]
    dato.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal: True}, "title": "Secret of Dato", "start": "2031-03-20T15:30:00", "timeZone": "Asia/Tbilisi", "duration": "PT1H30M", "uid": "dato-1"}})
    dato.ask("Calendar/set", update={cal: {f"shareWith/{ana.id}": {"mayReadFreeBusy": True}}})
    def ask(who):
        a.do("key c", "wait 200", "type Tea 20 march 2031 16:00", 'click "More details"', "wait 300", 'click "Guests" text', f"type {who}@example.org,", "wait 700")
    ask("dato")
    check(not any("Secret" in e["title"] for e in a.json("calendar")["events"]), "his event is not here")
    a.do('click "Someone is busy. Move to"', "wait 200", 'expect "Everyone is free, as far as Fosta can see."', "key esc", "wait 200", 'click "Leave"', "wait 300")
    ask("big")
    a.do('expect "Their calendars cannot be seen from here."', "key esc", "wait 200", 'click "Leave"', "wait 300")

# ── Invitations with two accounts ───────────────────────────────
SOON = time.time() + 5 * 86400
invited = [0]
def invite(uid, title, guests, method="REQUEST", hour=9, sequence=0, to="beka", organiser="dato", name="", more="", frm=None, written="20261227T000000Z", place=None):
    """A letter as another program writes it: the server puts nothing into the calendar by itself."""
    stamp = lambda h: time.strftime("%Y%m%d", time.gmtime(SOON)) + f"T{h:02}0000Z"
    lines = ["BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//x//y//EN", f"METHOD:{method}", "BEGIN:VEVENT", f"UID:{uid}", f"DTSTAMP:{written}", f"SEQUENCE:{sequence}", *([f"LOCATION:{place}"] if place else []),
             f"DTSTART:{stamp(hour)}", f"DTEND:{stamp(hour + 1)}", f"SUMMARY:{title}", "DESCRIPTION:Secret words", f"ORGANIZER;CN={organiser.capitalize()} Test:mailto:{organiser}@example.org"]
    lines += [f"ATTENDEE;CN={g.split('@')[0].capitalize()};PARTSTAT=NEEDS-ACTION;RSVP=TRUE:mailto:{g}" for g in guests]
    lines += [f"ATTENDEE;CN={organiser.capitalize()} Test;PARTSTAT=ACCEPTED:mailto:{organiser}@example.org", "END:VEVENT", "END:VCALENDAR", ""]
    invited[0] += 1
    subject = {"REQUEST": "Invitation", "CANCEL": "Cancelled"}[method] + f" {invited[0]}: {title}"
    deliver(to, subject, raw="\r\n".join([f"From: {(frm or organiser).capitalize()} Test <{frm or organiser}@example.org>", f"To: {guests[0]}", f"Subject: {subject}", f"Message-ID: <{uid}.{invited[0]}@example.org>",
            time.strftime("Date: %a, %d %b %Y %H:%M:%S +0000", time.gmtime()), "MIME-Version: 1.0", f"Content-Type: text/calendar; method={method}; charset=utf-8" + (f'; name="{name}"\r\nContent-Disposition: attachment; filename="{name}"' if name else ""), "", ""]) + "\r\n".join(lines).replace("END:VEVENT", more + "END:VEVENT"), mail_from=f"{frm or organiser}@example.org")
    return subject
def events(s, uid):
    return [e for e in s.ask("CalendarEvent/get", ids=None)["list"] if e.get("uid") == uid]
def said(s, uid, who):
    return [p.get("participationStatus") for e in events(s, uid) for p in e["participants"].values() if who in (p.get("calendarAddress") or "").lower()]
def answers(s, title):
    """What reached the organiser: from whom, and the calendar part of it."""
    out = []
    for e in s.emails():
        if title in e["subject"] and not e["subject"].startswith(("Invitation", "Cancelled", "Updated")):
            raw = s.blob(e["blobId"]).decode()
            part = re.search(r"Content-Type: text/calendar; ?method=\"?REPLY.*?\r\n\r\n(.*?)\r\n--", raw, re.S | re.I)
            text = base64.b64decode(part[1]).decode() if part and "base64" in part[0] else part[1] if part else ""
            out.append((e["subject"], e["from"][0]["email"], text.replace("\r\n ", "")))
    return out
def heads(s, title):
    return sorted((x[0], x[1]) for x in answers(s, title))
def look(a, subject, where="go-all", who="Dato"):
    a.tell("key esc")
    a.do("cmd go-mail", f"cmd {where}", "wait 300")
    becomes(lambda: a.email(subject), f"{subject} is here")
    a.do(f'click "{who} Test, {subject}"', "wait 900")
def complaints(a):
    return [(x["id"], x["email"], x["state"], x["error"]) for x in a.model("none")["accounts"] if x.get("error") and x["identities"]]  # ours; one that is only shared with us has none
def start_two():
    if app[1] is None:
        a = app[1] = App("both", size="1400x1000")
        a.do('expect "Welcome to Fosta"')
        sign_in(a, "ana")
        becomes(lambda: has(a, "Open the inbox"), "ana is in", 20)
        a.do("wait 300", 'click "Open the inbox"', "wait 300", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400")
        sign_in(a, "beka")
        becomes(lambda: has(a, "Open the inbox"), "beka is in as well", 20)
        a.do("wait 300", 'click "Open the inbox"', "wait 300")
        becomes(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) >= 2, "both have their calendar")  # and those that somebody shares
        a.do("wait 500")
    return app[1]

@test("D04")
def two_accounts():
    """beka is the second account. The answer is his: calendar, sender and letter; and the toast is true."""
    a = start_two()
    letter = invite("two-1", "Rowing", ["beka@example.org"])
    look(a, letter)
    a.shot("two-asked")
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."')
    a.shot("two-yes")
    same(lambda: said(beka, "two-1", "beka@"), ["accepted"], "it is in beka's calendar, accepted")
    check(events(ana, "two-1") == [], "and not in ana's")
    same(lambda: heads(dato, "Rowing"), [("Accepted: Rowing", "beka@example.org")], "one answer reaches the organiser, from beka")
    text = (answers(dato, "Rowing") or [("", "", "")])[0][2]
    check("METHOD:REPLY" in text and text.count("ATTENDEE") == 1 and "PARTSTAT=ACCEPTED" in text and "UID:two-1" in text and "ORGANIZER" in text, "as a calendar reply for one guest", text)
    check("Secret" not in text and "VALARM" not in text, "without what is only ours", text)
    a.do("wait 500", 'expect "2 guests, 2 coming" label')
    # Another answer
    a.do('click "No" button', 'expect "Declined. The organiser will be told."')
    same(lambda: said(beka, "two-1", "beka@"), ["declined"], "changed afterwards")
    same(lambda: heads(dato, "Rowing"), [("Accepted: Rowing", "beka@example.org"), ("Declined: Rowing", "beka@example.org")], "and told")
    # From the planner
    a.do('click "Show in the calendar" button', "wait 900", "check view calendar", 'click "Maybe" button', "wait 300", "key esc")
    same(lambda: said(beka, "two-1", "beka@"), ["tentative"], "from the calendar")
    same(lambda: len(heads(dato, "Rowing")), 3, "is told as well")
    time.sleep(3)
    check(len(heads(dato, "Rowing")) == 3, "nobody is told twice", heads(dato, "Rowing"))
    look(a, letter)
    a.do("wait 6500", 'click "Maybe" button', 'expect "This is your answer already."', 'never "You said maybe. The organiser will be told."', "wait 2500")
    check(len(heads(dato, "Rowing")) == 3, "the same answer once more is no news", heads(dato, "Rowing"))
    check(not complaints(a), "no complaint", complaints(a))

@test("D04")
def two_changes():
    """The organiser moves it, an old letter is opened again, and he calls it off."""
    a = start_two()
    first = invite("two-2", "Rehearsal", ["beka@example.org"])
    look(a, first)
    a.do('click "Yes" button')
    same(lambda: said(beka, "two-2", "beka@"), ["accepted"], "accepted")
    second = invite("two-2", "Rehearsal", ["beka@example.org"], hour=15, sequence=1)
    look(a, second)
    a.do('expect "Your calendar still says: " label')
    a.shot("two-update")
    a.do('click "Maybe" button')
    same(lambda: [e["start"][11:16] for e in events(beka, "two-2")], ["15:00"], "his calendar has the new time")
    same(lambda: said(beka, "two-2", "beka@"), ["tentative"], "with the new answer")
    same(lambda: heads(dato, "Rehearsal"), [("Accepted: Rehearsal", "beka@example.org"), ("Tentative: Rehearsal", "beka@example.org")], "both are told")
    check("SEQUENCE:1" in "".join(x[2] for x in answers(dato, "Rehearsal") if x[0].startswith("Tentative")), "the second for the second version")
    a.do("wait 500")
    check(not has(a, "Your calendar still says"), "it is up to date")
    look(a, first)
    a.do('expect "This has changed since." label')
    a.shot("two-old")
    check(not has(a, "Yes", "button"), "the old one is not answered any more")
    off = invite("two-2", "Rehearsal", ["beka@example.org"], method="CANCEL", hour=15, sequence=2)
    look(a, off)
    a.do('expect "Cancelled by the organiser" label')
    a.shot("two-off")
    a.do('click "Remove from the calendar" button')
    same(lambda: events(beka, "two-2"), [], "gone from beka's calendar")
    time.sleep(2)
    check(len(heads(dato, "Rehearsal")) == 2, "and nobody is told of that", heads(dato, "Rehearsal"))

@test("D04")
def two_others():
    """For somebody else; for both; from one account to the other; another address of the account."""
    a = start_two()
    look(a, invite("two-3", "Not for us", ["big@example.org"]))
    a.do('expect "Somebody else is invited here, not you." label')
    a.shot("two-somebody")
    check(not has(a, "Yes", "button"), "no answer in his name")
    # In ana's letters, for beka: he answers, not she
    look(a, invite("two-4", "Forwarded", ["beka@example.org"], to="ana"))
    a.do('click "Yes" button')
    same(lambda: (said(beka, "two-4", "beka@"), events(ana, "two-4")), (["accepted"], []), "in beka's calendar")
    same(lambda: heads(dato, "Forwarded"), [("Accepted: Forwarded", "beka@example.org")], "from beka")
    # Both are asked, each with a letter
    both = ["beka@example.org", "ana@example.org"]
    look(a, invite("two-5", "Together", both, to="beka"))
    a.do('click "Yes" button')
    same(lambda: said(beka, "two-5", "beka@"), ["accepted"], "beka comes")
    check(events(ana, "two-5") == [], "ana has not said anything")
    letter = invite("two-5", "Together", both, to="ana")
    a.do("key esc")
    becomes(lambda: a.emails(letter), "ana's letter is here")
    look(a, letter)
    a.do('click "No" button')
    same(lambda: (said(ana, "two-5", "ana@"), said(beka, "two-5", "beka@")), (["declined"], ["accepted"]), "each with an answer of their own")
    same(lambda: heads(dato, "Together"), [("Accepted: Together", "beka@example.org"), ("Declined: Together", "ana@example.org")], "and each is told")
    # ana asks beka
    look_from = invite("two-6", "Between us", ["beka@example.org"], organiser="ana")
    a.do("cmd go-mail", "cmd go-all", "wait 300")
    becomes(lambda: a.email(look_from), "ana's own invitation is here")
    a.do(f'click "Ana Test, {look_from}"', "wait 900", 'click "Yes" button')
    same(lambda: said(beka, "two-6", "beka@"), ["accepted"], "one of mine answers the other")
    same(lambda: heads(ana, "Between us"), [("Accepted: Between us", "beka@example.org")], "and is told")
    # An address with a plus reaches beka
    look(a, invite("two-7", "Plus", ["beka+club@example.org"], to="beka"))
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."')
    same(lambda: said(beka, "two-7", "beka+club@"), ["accepted"], "another address of his account")
    same(lambda: heads(dato, "Plus"), [("Accepted: Plus", "beka@example.org")], "is told, too")
    a.do("wait 800")
    check(a.tell('expect "2 guests, 2 coming" label')[0], "and stays shown")
    check(not complaints(a), "no complaint", complaints(a))

@test("D04")
def two_served():
    """dato invites through his server, which puts it into beka's calendar by itself, and goes on doing so."""
    a = start_two()
    c = calendar(dato)["id"]
    person = lambda who, **more: {"@type": "Participant", "name": who, "calendarAddress": f"mailto:{who}@example.org", "roles": {"attendee": True, **more.pop("roles", {})}, **more}
    dato.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "Through the server", "uid": "two-8", "start": time.strftime("%Y-%m-%dT09:00:00", time.gmtime(SOON)), "timeZone": "Etc/UTC", "duration": "PT1H",
             "organizerCalendarAddress": "mailto:dato@example.org", "participants": {"d": person("dato", roles={"owner": True}, participationStatus="accepted"), "b": person("beka", participationStatus="needs-action", expectReply=True)}}}, sendSchedulingMessages=True)
    letter = until(lambda: next((x["subject"] for x in a.emails(account="beka") if x["subject"].startswith("Invitation: Through")), None), 12)
    becomes(lambda: any(e["title"] == "Through the server" for e in a.json("calendar")["events"]), "it is in the calendar here", 12)
    if not check(letter, "the letter came"):
        return
    named = next(x for x in beka.emails() if x["subject"] == letter)["from"][0].get("name") or "dato"
    a.tell("key esc")
    a.do("cmd go-mail", "cmd go-all", "wait 300", f'click "{named}, {letter[:40]}"', "wait 900", 'click "Yes" button')
    same(lambda: said(beka, "two-8", "beka@"), ["accepted"], "beka's calendar")
    same(lambda: said(dato, "two-8", "beka@"), ["accepted"], "the organiser's calendar knows it, too", 12)
    time.sleep(3)
    check(len(heads(dato, "Through the server")) == 1, "told once", heads(dato, "Through the server"))
    dato.ask("CalendarEvent/set", update={events(dato, "two-8")[0]["id"]: {"start": time.strftime("%Y-%m-%dT17:00:00", time.gmtime(SOON))}}, sendSchedulingMessages=True)
    same(lambda: [e["start"][11:16] for e in events(beka, "two-8")], ["17:00"], "the server moves it", 12)
    dato.ask("CalendarEvent/set", destroy=[events(dato, "two-8")[0]["id"]], sendSchedulingMessages=True)
    same(lambda: [e.get("status") for e in events(beka, "two-8")], ["cancelled"], "and calls it off", 12)
    off = until(lambda: next((x["subject"] for x in a.emails(account="beka") if x["subject"].startswith("Cancelled: Through")), None), 12)
    a.tell("key esc")
    a.do("wait 500", f'click "{named}, {letter[:40]}"', "wait 900", 'expect "Cancelled by the organiser" label')
    check(not has(a, "Yes", "button"), "the first letter does not bring it back")
    a.tell("key esc")
    a.do("wait 500", f'click "{named}, {(off or "")[:40]}"', "wait 900", 'click "Remove from the calendar" button')
    same(lambda: events(beka, "two-8"), [], "taken out")

@test("D04")
def two_days():
    """One day of a series is moved, and one is called off: the others stay."""
    a = start_two()
    stamp = lambda day, h: time.strftime("%Y%m%d", time.gmtime(SOON + day * 86400)) + f"T{h:02}0000Z"
    def letter(method, sequence, *lines):
        subject = f"Choir {sequence}"
        deliver("beka", subject, raw="\r\n".join(["From: Dato Test <dato@example.org>", "To: beka@example.org", f"Subject: {subject}", f"Message-ID: <choir{sequence}@example.org>", time.strftime("Date: %a, %d %b %Y %H:%M:%S +0000", time.gmtime()),
                "MIME-Version: 1.0", f"Content-Type: text/calendar; method={method}; charset=utf-8", "", "BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//x//y//EN", f"METHOD:{method}", "BEGIN:VEVENT", "UID:two-9", "DTSTAMP:20261227T000000Z", f"SEQUENCE:{sequence}", *lines,
                "SUMMARY:Choir", "ORGANIZER:mailto:dato@example.org", "ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org", "END:VEVENT", "END:VCALENDAR", ""]), mail_from="dato@example.org")
        return subject
    look(a, letter("REQUEST", 0, f"DTSTART:{stamp(0, 9)}", f"DTEND:{stamp(0, 10)}", "RRULE:FREQ=DAILY;COUNT=5"))
    a.do('click "Yes" button')
    same(lambda: said(beka, "two-9", "beka@"), ["accepted"], "the series")
    look(a, letter("REQUEST", 1, f"RECURRENCE-ID:{stamp(2, 9)}", f"DTSTART:{stamp(2, 15)}", f"DTEND:{stamp(2, 16)}"))
    a.do('click "No" button')
    changed = lambda: [v for e in events(beka, "two-9") for v in (e.get("recurrenceOverrides") or {}).values()]
    same(lambda: [v.get("start", "")[11:16] for v in changed()], ["15:00"], "one day has another time")
    same(lambda: said(beka, "two-9", "beka@"), ["accepted"], "the others are still accepted")
    same(lambda: sorted(x[0] for x in answers(dato, "Choir")), ["Accepted: Choir", "Declined: Choir"], "both are told")
    check(["RECURRENCE-ID" in x[2] for x in sorted(answers(dato, "Choir"))] == [False, True], "the second for that day", answers(dato, "Choir"))
    a.do("wait 500")
    check(not has(a, "Your calendar still says"), "it is up to date")
    look(a, letter("CANCEL", 2, f"RECURRENCE-ID:{stamp(3, 9)}", f"DTSTART:{stamp(3, 9)}", f"DTEND:{stamp(3, 10)}"))
    a.do('click "Remove from the calendar" button')
    same(lambda: sorted(bool(v.get("excluded")) for v in changed()), [False, True], "one day is out")
    check(len(events(beka, "two-9")) == 1, "the series stays")
    check(not complaints(a), "no complaint", complaints(a))

@test("D04", "408")
def two_unread():
    """The box that reads an invitation dies, and one is too large: the file is there, and Try again helps."""
    a = start_two()
    over = threading.Event()
    def kill():  # each box as soon as it is seen
        while not over.is_set():
            for p in filter(str.isdigit, os.listdir("/proc")):
                try:
                    if open(f"/proc/{p}/cmdline").read().startswith("fosta-box\0") and int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1]) == a.p.pid:
                        os.kill(int(p), 9)
                except (OSError, IndexError):
                    pass
            time.sleep(.002)
    letter = lambda title, more="": (invite(f"un-{title}", title, ["beka@example.org"], name="day.ics", more=more))
    t = threading.Thread(target=kill)
    t.start()
    try:
        first = letter("Unread")
        look(a, first)
        becomes(lambda: has(a, "The invitation in this letter could not be read."), "it is said")
        check(has(a, "day.ics"), "its file is there")
        a.shot("two-unread")
    finally:
        over.set()
        t.join()
    a.do('click "Try again" button')
    becomes(lambda: has(a, "Yes", "button"), "Try again brings the event")
    check(not has(a, "day.ics") and not has(a, "The invitation in this letter"), "and then neither the file nor the words stand there")
    look(a, letter("Large", more="X-FILL:" + "x" * 60 + "\r\n" + ("X-FILL:" + "x" * 60 + "\r\n") * 64000))
    becomes(lambda: has(a, "day.ics"), "one over 4 MB stands among the files", 15)
    check(not has(a, "The invitation in this letter"), "with nothing to try again")

def second_address():
    """beka gets b.kobakhidze@example.org as well, in the way of each server."""
    def admin(path, body, method):
        r = urllib.request.Request(URL + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"})
        return json.loads(urllib.request.urlopen(r).read())
    if os.environ["STALWART_IS"] == "1":
        ask = lambda what, **args: admin("/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[what, args, "0"]]}, "POST")["methodResponses"][0][1]
        who = next(x for x in ask("x:Account/get", ids=None)["list"] if x["name"] == "beka")
        ask("x:Account/set", update={who["id"]: {"aliases": {"0": {"name": "b.kobakhidze", "domainId": who["domainId"]}}}})
    else:
        admin("/api/principal/beka", [{"action": "addItem", "field": "emails", "value": "b.kobakhidze@example.org"}], "PATCH")
    if not any(i["email"].startswith("b.k") for i in beka.ask("Identity/get", ids=None)["list"]):
        beka.ask("Identity/set", create={"x": {"name": "Beka K", "email": "b.kobakhidze@example.org"}})

@test("D04")
def two_aliases():
    """Invited at another address of the account: the answer comes from there."""
    second_address()
    a = start_two()
    a.do("cmd refresh")
    becomes(lambda: any(i["email"].startswith("b.k") for x in a.model("none")["accounts"] for i in x["identities"]), "the address is known here", 60)
    look(a, invite("al-1", "Second name", ["b.kobakhidze@example.org"]))
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."')
    same(lambda: said(beka, "al-1", "b.kobakhidze@"), ["accepted"], "in the calendar")
    same(lambda: heads(dato, "Second name"), [("Accepted: Second name", "b.kobakhidze@example.org")], "from that address")
    check("ATTENDEE" in "".join(x[2] for x in answers(dato, "Second name")) and "mailto:b.kobakhidze@example.org" in "".join(x[2] for x in answers(dato, "Second name")), "and for it")

@test("D04")
def two_strangers():
    """Whoever knows the uid cannot change or delete the event: only its organiser can."""
    a = start_two()
    look(a, invite("st-1", "Board", ["beka@example.org"]))
    a.do('click "Yes" button')
    same(lambda: said(beka, "st-1", "beka@"), ["accepted"], "dato's event")
    begins = lambda uid: [(e["start"][11:16], e["title"], e.get("status")) for e in events(beka, uid)]
    was = begins("st-1")
    look(a, invite("st-1", "Board", ["beka@example.org"], organiser="big", hour=15, sequence=99), who="Big")
    a.do('expect "Your calendar has this event from another organiser." label')
    a.shot("two-stranger")
    check(not has(a, "Yes", "button"), "no answer to him")
    look(a, invite("st-1", "Board", ["beka@example.org"], method="CANCEL", organiser="big", sequence=100), who="Big")
    check(not has(a, "Remove from the calendar") and not has(a, "Cancelled by the organiser"), "nor can he call it off")
    # He calls it off and then sets it up anew: the letter in between has no force any more
    off = invite("st-4", "Again", ["beka@example.org"], method="CANCEL", sequence=1)
    look(a, invite("st-4", "Again", ["beka@example.org"], sequence=2))
    a.do('click "Yes" button')
    same(lambda: said(beka, "st-4", "beka@"), ["accepted"], "set up anew")
    look(a, off)
    a.do('expect "This has changed since." label')
    check(not has(a, "Remove from the calendar"), "an old cancellation does not count")
    # In dato's name, but from somebody else: it is said who wrote
    look(a, invite("st-2", "By the assistant", ["beka@example.org"], frm="big"), who="Big")
    a.do('expect "Sent by big@example.org. The organiser is dato@example.org." label', 'click "Yes" button')
    a.shot("two-assistant")
    same(lambda: heads(dato, "By the assistant"), [("Accepted: By the assistant", "beka@example.org")], "the answer goes to the organiser")
    # Our own
    c = calendar(beka)["id"]
    beka.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "My own", "uid": "st-3", "start": time.strftime("%Y-%m-%dT09:00:00", time.gmtime(SOON)), "timeZone": "Etc/UTC", "duration": "PT1H"}})
    becomes(lambda: any(e["title"] == "My own" for e in a.json("calendar")["events"]), "an event of ours", 20)
    look(a, invite("st-3", "My own", ["beka@example.org"], hour=15, sequence=99))
    a.do('expect "Your calendar has this event from another organiser." label')
    look(a, invite("st-3", "My own", ["beka@example.org"], method="CANCEL", sequence=100))
    check(not has(a, "Remove from the calendar"), "is not called off by a letter")
    time.sleep(1)
    check(begins("st-1") == was and begins("st-3") == [("09:00", "My own", None)], "all is as it was", (begins("st-1"), begins("st-3")))
    check(heads(big, "Board") == [], "and big has heard nothing", heads(big, "Board"))

def starts(s, uid):
    return [e["start"][11:16] for e in events(s, uid)]
def button(a, name):
    return has(a, name, "button")

@test("D04", "403")
def two_unnumbered():
    """An organiser whose program never raises SEQUENCE: DTSTAMP tells which letter is newer, and where that does not either, it asks. Never the old time in silence."""
    a = start_two()
    first = invite("un-1", "Unnumbered", ["beka@example.org"], hour=9, written="20261220T080000Z")
    look(a, first)
    a.do('click "Yes" button')
    same(lambda: starts(beka, "un-1"), ["09:00"], "the first one")
    second = invite("un-1", "Unnumbered", ["beka@example.org"], hour=15, written="20261221T080000Z")
    look(a, second)
    a.do('expect "Your calendar still says: " label')
    a.shot("un-newer")
    a.do('click "Yes" button')
    same(lambda: starts(beka, "un-1"), ["15:00"], "the new time is in the calendar")
    same(lambda: len(heads(dato, "Unnumbered")), 2, "yes to the new time is told, too")
    look(a, first)
    a.do('expect "This has changed since. Your calendar says: " label')
    check(not button(a, "Yes"), "the first letter cannot be answered any more")
    # After a restart it is still known: the server keeps the stamp
    a.quit()
    a = app[1] = App("both", size="1400x1000")
    a.do("wait 1500")
    look(a, first)
    a.do('expect "This has changed since. Your calendar says: " label')
    a.shot("un-older")
    # A clock that is years ahead does not make every later letter old
    look(a, invite("un-2", "Ahead", ["beka@example.org"], hour=9, written="20360101T080000Z"))
    a.do('click "Yes" button')
    same(lambda: starts(beka, "un-2"), ["09:00"], "from the future")
    time.sleep(2)
    look(a, invite("un-2", "Ahead", ["beka@example.org"], hour=15, written=time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())))
    a.do('expect "Your calendar still says: " label', 'click "Yes" button')
    same(lambda: starts(beka, "un-2"), ["15:00"], "the next one counts all the same")
    # Only the place is another one
    look(a, invite("un-1", "Unnumbered", ["beka@example.org"], hour=15, written="20261222T080000Z", place="The other hall"))
    a.do('expect "Your calendar still says: " label', 'click "Yes" button')
    same(lambda: "The other hall" in json.dumps(events(beka, "un-1")), True, "the new place, too")
    check(starts(beka, "un-1") == ["15:00"], "at the same time")

@test("D04", "403")
def two_unclear():
    """Neither number nor stamp: the calendar and the letter say two things, and only the person knows."""
    a = start_two()
    first = invite("uc-1", "Unclear", ["beka@example.org"], hour=9)
    look(a, first)
    a.do('click "Yes" button')
    same(lambda: starts(beka, "uc-1"), ["09:00"], "the first one")
    look(a, invite("uc-1", "Unclear", ["beka@example.org"], hour=15))
    a.do('expect "Your calendar says: " label')
    a.shot("uc-asks")
    check(not button(a, "Yes") and button(a, "Take the letter's") and button(a, "Keep the calendar's"), "it asks before there is anything to answer")
    a.do('click "Take the letter\'s" button', "wait 200", 'click "Yes" button')
    same(lambda: starts(beka, "uc-1"), ["15:00"], "taken")
    same(lambda: len(heads(dato, "Unclear")), 2, "and told")
    # The old one again, with the same number and the same stamp
    look(a, first)
    a.do('expect "Your calendar says: " label', 'click "Keep the calendar\'s" button', "wait 200", 'expect "You keep what your calendar says: " label')
    a.shot("uc-kept")
    a.do('click "No" button')
    same(lambda: said(beka, "uc-1", "beka@"), ["declined"], "the answer is for what is in the calendar")
    check(starts(beka, "uc-1") == ["15:00"], "which stays", starts(beka, "uc-1"))
    # One that was taken, then another one was, and the first of them is opened again
    third = invite("uc-1", "Unclear", ["beka@example.org"], hour=11)
    look(a, third)
    a.do('click "Take the letter\'s" button', "wait 200", 'click "Yes" button')
    same(lambda: starts(beka, "uc-1"), ["11:00"], "a third one")
    look(a, first)
    check(button(a, "Take the letter's") and not button(a, "Yes"), "it asks again, for the calendar says something else now")
    # A letter that has none, against the rules: then it is as new as it is itself
    look(a, invite("uc-1", "Unclear", ["beka@example.org"], hour=17, written=""))
    a.do('expect "Your calendar still says: " label')
    # In the calendar without a stamp, as another program may have put it there
    c = calendar(beka)["id"]
    beka.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "Unstamped", "uid": "uc-2", "start": time.strftime("%Y-%m-%dT09:00:00", time.gmtime(SOON)), "timeZone": "Etc/UTC", "duration": "PT1H", "organizerCalendarAddress": "mailto:dato@example.org",
             "participants": {"d": {"@type": "Participant", "calendarAddress": "mailto:dato@example.org", "roles": {"owner": True, "attendee": True}, "participationStatus": "accepted"}, "b": {"@type": "Participant", "calendarAddress": "mailto:beka@example.org", "roles": {"attendee": True}, "participationStatus": "accepted"}}}})
    becomes(lambda: any(e["title"] == "Unstamped" for e in a.json("calendar")["events"]), "it is here", 20)
    look(a, invite("uc-2", "Unstamped", ["beka@example.org"], hour=15))
    a.do('expect "Your calendar says: " label', 'click "Take the letter\'s" button', "wait 200", 'click "Yes" button')
    same(lambda: starts(beka, "uc-2"), ["15:00"], "taken as well")
    check(not complaints(a), "no complaint", complaints(a))

@test("D04", "403")
def two_unnumbered_days():
    """The same for a single day of a series."""
    a = start_two()
    at = lambda day, h: time.strftime("%Y%m%d", time.gmtime(SOON + day * 86400)) + f"T{h:02}0000Z"
    def letter(n, stamp, *lines):
        subject = f"Practice {n}"
        deliver("beka", subject, raw="\r\n".join(["From: Dato Test <dato@example.org>", "To: beka@example.org", f"Subject: {subject}", f"Message-ID: <practice{n}@example.org>", time.strftime("Date: %a, %d %b %Y %H:%M:%S +0000", time.gmtime()),
                "MIME-Version: 1.0", "Content-Type: text/calendar; method=REQUEST; charset=utf-8", "", "BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//x//y//EN", "METHOD:REQUEST", "BEGIN:VEVENT", "UID:ud-1", f"DTSTAMP:{stamp}", *lines,
                "SUMMARY:Practice", "ORGANIZER:mailto:dato@example.org", "ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org", "END:VEVENT", "END:VCALENDAR", ""]), mail_from="dato@example.org")
        return subject
    day = lambda h: (f"RECURRENCE-ID:{at(2, 9)}", f"DTSTART:{at(2, h)}", f"DTEND:{at(2, h + 1)}")
    changed = lambda: [v.get("start", "")[11:16] for e in events(beka, "ud-1") for v in (e.get("recurrenceOverrides") or {}).values()]
    look(a, letter(1, "20261220T080000Z", f"DTSTART:{at(0, 9)}", f"DTEND:{at(0, 10)}", "RRULE:FREQ=DAILY;COUNT=5"))
    a.do('click "Yes" button')
    same(lambda: said(beka, "ud-1", "beka@"), ["accepted"], "the series")
    first = letter(2, "20261221T080000Z", *day(15))
    look(a, first)
    a.do('expect "Your calendar still says: " label', 'click "Yes" button')
    same(changed, ["15:00"], "one day is moved")
    look(a, letter(3, "20261222T080000Z", *day(17)))
    a.do('expect "Your calendar still says: " label', 'click "Yes" button')
    same(changed, ["17:00"], "and once more")
    look(a, first)
    a.do('expect "This has changed since. Your calendar says: " label')
    a.shot("ud-older")
    check(not button(a, "Yes"), "the letter in between is old")
    look(a, letter(4, "20261222T080000Z", *day(19)))
    a.do('expect "Your calendar says: " label', 'click "Keep the calendar\'s" button', "wait 200", 'click "Maybe" button')
    same(lambda: "tentative" in json.dumps(events(beka, "ud-1")[0].get("recurrenceOverrides")), True, "an answer for that day")
    check(changed() == ["17:00"], "as the calendar has it", changed())
    check(starts(beka, "ud-1") == ["09:00"] and said(beka, "ud-1", "beka@") == ["accepted"], "the series is as it was")
    look(a, letter(5, "20261222T080000Z", *day(20)))
    a.do('click "Take the letter\'s" button', "wait 200", 'click "Yes" button')
    same(changed, ["20:00"], "or the letter's")
    # The two that say another time, with the same number and stamp, ask again: at once, and after a restart, when only the server's copy is left
    for again in (False, True):
        if again:
            a.quit()
            a = app[1] = App("both", size="1400x1000")
            a.do("wait 1500")
        look(a, "Practice 3")
        check(button(a, "Take the letter's") and not button(a, "Yes"), "an equal one asks" + (", after a restart, too" if again else ""))
        look(a, "Practice 4")
        check(button(a, "Take the letter's") and not button(a, "Yes"), "also one that was asked about before")
    check(not complaints(a), "no complaint", complaints(a))

@test("D04", "403")
def two_offline():
    """Answered without a connection: the card says so, the last answer counts, and the organiser gets it once."""
    a = start_two()
    one, two = invite("of-1", "Unplugged", ["beka@example.org"]), invite("of-2", "Second thoughts", ["beka@example.org"], hour=11)
    look(a, two)
    look(a, one)
    server("stop")
    until(lambda: all(x["state"] != 0 for x in a.model("none")["accounts"] if x["identities"]), 30)
    a.do("wait 4000")  # the bar moves everything down when it comes
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told when you are online."', "wait 300", 'expect "Your answer goes out when you are online." label')
    a.shot("of-waits")
    a.tell("key esc")
    a.do(f'click "Dato Test, {two}"', "wait 900", 'click "Yes" button', "wait 400", 'click "No" button', "wait 400")
    a.do('expect "Your answer goes out when you are online." label')
    check([x["subject"] for x in a.model("none")["outbox"]] == ["Accepted: Unplugged", "Declined: Second thoughts"], "two letters wait, not three", a.model("none")["outbox"])
    a.quit()
    a = app[1] = App("both", size="1400x1000")
    server("start")
    same(lambda: heads(dato, "Unplugged"), [("Accepted: Unplugged", "beka@example.org")], "after a restart one answer goes", 60)
    same(lambda: heads(dato, "Second thoughts"), [("Declined: Second thoughts", "beka@example.org")], "and the last one of the other", 30)
    same(lambda: (said(beka, "of-1", "beka@"), said(beka, "of-2", "beka@")), (["accepted"], ["declined"]), "the calendar knows both", 30)
    time.sleep(4)
    check(len(answers(dato, "Unplugged")) == 1 and len(answers(dato, "Second thoughts")) == 1, "each once", (heads(dato, "Unplugged"), heads(dato, "Second thoughts")))
    becomes(lambda: a.pending() == 0, "nothing is left to do", 30)
    a.do("cmd refresh", "wait 1500")
    look(a, one)
    check(not has(a, "Your answer goes out when"), "and the card does not say it any more")

@test("D04", "403")
def two_no_calendar():
    """An account without any calendar can answer, and it is said that the event is in none."""
    for c in big.ask("Calendar/get", ids=None)["list"]:
        r = big.ask("Calendar/set", destroy=[c["id"]], onDestroyRemoveEvents=True)
        note(f"big's calendar: {r.get('destroyed') or r.get('notDestroyed')}")
    a = App("big", size="1400x1000")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "big")
    becomes(lambda: has(a, "Open the inbox"), "big is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    note(f"calendars here: {[c['name'] for c in a.json('calendar')['calendars']]}")
    look(a, invite("nc-1", "Nowhere", ["big@example.org"], to="big"))
    a.shot("nc-asked")
    none = not a.json("calendar")["calendars"]
    if none:
        a.do('expect "This account has no calendar. Your answer goes out, but the event stands in this letter only." label')
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."', "wait 300", 'expect "2 guests, 2 coming" label')
    same(lambda: heads(dato, "Nowhere"), [("Accepted: Nowhere", "big@example.org")], "the organiser is told")
    check(not complaints(a), "no complaint", complaints(a))
    a.quit()

code = kit.run(sys.argv[1:] if any("two" in x for x in sys.argv[1:]) else sys.argv[1:] and ["share"] + sys.argv[1:])
for a in app:
    if a:
        a.quit()
sys.exit(code)
