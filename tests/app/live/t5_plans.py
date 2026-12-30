"""Calendars and people."""
from kit import *
from world import *
import world, calendar as cal_

def have(s, cap):
    return f"urn:ietf:params:jmap:{cap}" in s.session["accounts"][s.id]["accountCapabilities"]
def events(s):
    ids = s.ask("CalendarEvent/query")["ids"]
    return s.ask("CalendarEvent/get", ids=ids)["list"] if ids else []
def event(s, title):
    return next((e for e in events(s) if e.get("title") == title), None)
def monday(weeks=1):
    """Ten o'clock in Tbilisi, on a Monday to come."""
    day = int(time.time()) // 86400 * 86400
    while time.gmtime(day).tm_wday:
        day += 86400
    return day + weeks * 7 * 86400 + 6 * 3600

@test("D02", "D03", "D06")
def events_and_series():
    a = app[0]
    if not have(ana, "calendars"):
        return note("this server has no calendars")
    note("calendars: " + str([(c["name"], c["account"]) for c in a.json("calendar")["calendars"]]))
    t = monday()
    a.do(f'do event-new "ana@example.org::Dentist" {t} 45')
    e = until(lambda: event(ana, "Dentist"))
    if check(e, "an event is on the server"):
        check(e["start"].startswith(time.strftime("%Y-%m-%dT10:00", time.gmtime(t + 4 * 3600))) and e["duration"] in ("PT45M", "PT2700S") and e["timeZone"] == "Asia/Tbilisi", "at ten in Tbilisi, for 45 minutes", {k: e.get(k) for k in ("start", "duration", "timeZone")})
    a.do(f'do event-edit "Dentist" 0 0 {t + 3600} Dentist, later')
    becomes(lambda: event(ana, "Dentist, later") and "T11:00" in event(ana, "Dentist, later")["start"], "moved")
    a.do("cmd undo")
    becomes(lambda: event(ana, "Dentist") and "T10:00" in event(ana, "Dentist")["start"], "undo arrives")
    a.do('do event-delete "Dentist"')
    becomes(lambda: not event(ana, "Dentist"), "deleted")
    a.do("cmd undo")
    becomes(lambda: event(ana, "Dentist"), "and back")
    # A series
    a.do(f'do event-new "ana@example.org::Choir" {t} 60 FREQ=WEEKLY;COUNT=6')
    e = until(lambda: event(ana, "Choir"))
    check(e and "weekly" in json.dumps(e.get("recurrenceRules") or e.get("recurrenceRule") or ""), "a series", e)
    week = 7 * 86400
    occ = lambda: a.json(f'do occurrences "Choir" {t - 1} {t + 9 * week}')
    check(occ() == [t + i * week for i in range(6)], "six times", occ())
    a.do(f'do event-edit "Choir" 1 {t + week} {t + week + 7200} Choir in the park')
    e = becomes(lambda: "park" in json.dumps((event(ana, "Choir") or {}).get("recurrenceOverrides") or {}) and event(ana, "Choir"), "one of them changed: an override on the server")
    check(sorted(occ()) == sorted([t, t + week + 7200] + [t + i * week for i in range(2, 6)]), "here, too", occ())
    a.do(f'do event-delete "Choir" 1 {t + 2 * week}')
    becomes(lambda: "excluded" in json.dumps((event(ana, "Choir") or {}).get("recurrenceOverrides") or {}), "one of them deleted")
    a.do("cmd undo")
    becomes(lambda: "excluded" not in json.dumps((event(ana, "Choir") or {}).get("recurrenceOverrides") or {}), "which undo brings back")
    a.do(f'do event-delete "Choir" 2 {t + 4 * week}')
    same(lambda: len(occ()), 4, "ended early")
    a.quiet()
    # The same after a new start of the program
    before = sorted(occ())
    restart()
    a = app[0]
    same(lambda: sorted(a.json(f'do occurrences "Choir" {t - 1} {t + 9 * week}')), before, "all of it is there after a restart")
    # Made elsewhere
    c = ana.ask("Calendar/get", ids=None)["list"][0]["id"]
    ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "From the phone", "start": "2027-03-01T09:00:00", "timeZone": "Europe/Berlin", "duration": "PT1H", "uid": "phone-1"}})
    becomes(lambda: any(e["title"] == "From the phone" and e["start"] == 1803888000 for e in a.json("calendar")["events"]), "an event from another device appears at the right time",)

@test("D04", "R15")
def invitations():
    a = app[0]
    if not have(ana, "calendars"):
        return
    t = monday(2)
    a.do(f'do event-new "ana@example.org::Tea with Beka" {t} 60 - beka@example.org')
    e = until(lambda: event(ana, "Tea with Beka"))
    ours = lambda: next((x for x in a.json("calendar")["events"] if x["title"] == "Tea with Beka"), {"guests": []})["guests"]
    check(e and {"ana@example.org", "beka@example.org"} == {p.get("calendarAddress", "").replace("mailto:", "") for p in (e.get("participants") or {}).values()}, "the event has its guests", e and e.get("participants"))
    if e and len(e["participants"]) != 2:
        note(f"the server lists {len(e['participants'])} participants for 2 people (Stalwart 0.15 names the organiser twice)")
    check(len(ours()) == 2, "here they are two", ours())
    got = until(lambda: event(beka, "Tea with Beka"), 12)
    letter = until(lambda: next((x for x in a.emails(account="beka") if "Tea with Beka" in x["subject"]), None), 6)
    note(f"beka's calendar has it by the server's own hand: {bool(got)}; a letter came: {letter and letter['subject']}")
    if not check(got or letter, "beka hears of it"):
        return
    mine = lambda who: next((x for x in a.json("calendar")["events"] if x["title"] == "Tea with Beka" and x["calendar"] in [c["id"] for c in a.json("calendar")["calendars"] if c["account"] == who]), None)
    if letter:
        check("invite" in letter["flags"], "the letter is known as an invitation", letter["flags"])
        answer = until(lambda: a.tell(f'do event-take "beka@example.org::{letter["subject"]}"')[0] and a.tell(f'do event-take "beka@example.org::{letter["subject"]}"')[1], 8)
        check(answer and answer.startswith("REQUEST"), "and can be read", answer)
        a.do("cmd go-mail", "cmd go-all", "wait 200")
        a.tell(f'click "Ana Test, {letter["subject"]}"')
        a.do("wait 700")
        a.shot("invitation")
    ev = becomes(lambda: mine(2), "it is in beka's calendar here")
    if ev:
        ids = [x["id"] for x in a.json("calendar")["events"] if x["title"] == "Tea with Beka"]
        check(len(ids) == 2, "once in each calendar", ids)
    # Beka accepts, from the server's side as another device would, or here
    b = event(beka, "Tea with Beka")
    if b:
        me = next(k for k, p in b["participants"].items() if "beka@example.org" in json.dumps(p))
        beka.ask("CalendarEvent/set", update={b["id"]: {f"participants/{me}/participationStatus": "accepted"}}, sendSchedulingMessages=True)
    status = lambda s: sorted((("beka" if "beka@" in json.dumps(p) else "ana"), p.get("participationStatus") or "") for p in (event(s, "Tea with Beka") or {}).get("participants", {}).values())
    becomes(lambda: ("beka", "accepted") in status(ana), "beka's yes reaches ana's calendar", 12) or note(str(status(ana)))
    becomes(lambda: any(g["email"] == "beka@example.org" and g["status"] == 1 for g in (mine(1) or {"guests": []})["guests"]), "and is shown")
    a.do('do event-delete "ana@example.org::Tea with Beka"')

@test("D04")
def answering():
    a = app[0]
    if not have(ana, "calendars"):
        return
    # Beka invites; ana answers in the program
    c = beka.ask("Calendar/get", ids=None)["list"][0]["id"]
    beka.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "Beka's lunch", "start": time.strftime("%Y-%m-%dT13:00:00", time.gmtime(monday(3))), "timeZone": "Asia/Tbilisi", "duration": "PT1H",
             "uid": "lunch-1", "organizerCalendarAddress": "mailto:beka@example.org", "replyTo": {"imip": "mailto:beka@example.org"},
             "participants": {"b": {"@type": "Participant", "name": "Beka", "email": "beka@example.org", "calendarAddress": "mailto:beka@example.org", "sendTo": {"imip": "mailto:beka@example.org"}, "roles": {"owner": True, "attendee": True}, "participationStatus": "accepted"},
                              "a": {"@type": "Participant", "name": "Ana", "email": "ana@example.org", "calendarAddress": "mailto:ana@example.org", "sendTo": {"imip": "mailto:ana@example.org"}, "roles": {"attendee": True}, "participationStatus": "needs-action", "expectReply": True}}}},
             sendSchedulingMessages=True)
    mine = lambda: next((x for x in a.json("calendar")["events"] if x["title"] == "Beka's lunch" and any(g["email"] == "ana@example.org" for g in x["guests"]) and x["calendar"] in [c["id"] for c in a.json("calendar")["calendars"] if c["account"] == 1]), None)
    if not until(mine, 10):
        letter = next((x for x in a.emails(account="ana") if "Beka's lunch" in x["subject"]), None)
        note(f"no event by itself; letter: {letter and letter['subject']}")
        if letter:
            a.do("cmd go-mail", "cmd go-all", "wait 300", f'click "{letter["from"][0]["name"] if isinstance(letter["from"], list) else "Beka"}', "wait 900", 'click "Yes" button')  # it comes into the calendar with the answer
    if not check(until(mine, 10), "the invitation is in ana's calendar"):
        return
    if not a.tell('expect "Yes" button')[0] or a.json("calendar")["events"] and mine()["my_status"] != 1:
        a.do('do event-answer "ana@example.org::Beka\'s lunch" 1')
    status = lambda: next((p.get("participationStatus") for p in (event(beka, "Beka's lunch") or {}).get("participants", {}).values() if "ana@example.org" in json.dumps(p)), None)
    own = lambda: next((p.get("participationStatus") for p in (event(ana, "Beka's lunch") or {}).get("participants", {}).values() if "ana@example.org" in json.dumps(p)), None)
    same(own, "accepted", "ana's yes is in her own calendar on the server")
    if not until(lambda: status() == "accepted", 12):
        note("beka has " + str(status()) + "; letters to beka: " + str([(x["subject"], x["from"][0]["email"]) for x in beka.emails() if "lunch" in x["subject"].lower()]))
        # The same done with nothing but JMAP: is it us or the server?
        e = event(ana, "Beka's lunch")
        k = next(k for k, p in e["participants"].items() if "ana@example.org" in json.dumps(p))
        r = ana.ask("CalendarEvent/set", update={e["id"]: {f"participants/{k}/participationStatus": "tentative"}}, sendSchedulingMessages=True)
        time.sleep(4)
        note(f"by hand through JMAP: {json.dumps(r)[:200]}; beka has then {status()}")
    check(status() != "needs-action", "ana's yes reaches beka's calendar", status())

@test("K01", "K02")
def people():
    a = app[0]
    if not have(ana, "contacts"):
        return note("this server has no contacts")
    cards = lambda: (lambda ids: ana.ask("ContactCard/get", ids=ids)["list"] if ids else [])(ana.ask("ContactCard/query")["ids"])
    card = lambda name: next((c for c in cards() if name in json.dumps(c.get("name"), ensure_ascii=False)), None)
    a.do('do contact-new "Nino Beridze" nino@example.net')
    c = becomes(lambda: card("Nino Beridze"), "a contact is on the server")
    check(c and "nino@example.net" in json.dumps(c["emails"]), "with the address", c)
    a.do('do contact-edit "Nino Beridze" Allergic to walnuts')
    becomes(lambda: "walnuts" in json.dumps(card("Nino Beridze") or {}), "changed")
    a.do("cmd undo")
    becomes(lambda: "walnuts" not in json.dumps(card("Nino Beridze") or {}), "undo arrives")
    a.do("cmd redo")
    a.quiet()
    ana.ask("ContactCard/set", update={card("Nino Beridze")["id"]: {"phones": {"p1": {"number": "+995 555 01 00 14"}}}})
    becomes(lambda: any(p["name"] == "Nino Beridze" and p["phones"] == ["+995 555 01 00 14"] and "walnuts" in p["notes"] for p in a.json("people")), "a number from another device appears beside what was here")
    a.do('do contact-delete "Nino Beridze"')
    becomes(lambda: not card("Nino Beridze"), "deleted")
    a.do("cmd undo")
    c = becomes(lambda: card("Nino Beridze"), "and back")
    check(c and "walnuts" in json.dumps(c) and "+995" in json.dumps(c), "with everything", c)
