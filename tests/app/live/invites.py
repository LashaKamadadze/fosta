"""491: whoever asks others to come is the organiser, and else the server writes to nobody. All of it through the real form, and seen from the guests: each hears
of everything once, and nobody hears of what is not for him. RUN=invites.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import kit
from kit import *

ana, beka, dato, big = Server("ana"), Server("beka"), Server("dato"), Server("big")
app, read = [None], {}
ONE = os.environ.get("STALWART_IS") == "1"
SOON = time.time() + 4 * 3600 + 5 * 86400  # its days are those of Tbilisi
def stamp(hour, day=0): return time.strftime("%Y-%m-%d", time.gmtime(SOON + day * 86400)) + f"T{hour:02}:00:00"
def cal(s=ana): return s.ask("Calendar/get", ids=None)["list"][0]["id"]
def events(s, title): return [e for e in s.ask("CalendarEvent/get", ids=None)["list"] if e.get("title") == title]
def people(s, title): return {(p.get("calendarAddress") or "").replace("mailto:", ""): p.get("participationStatus") for e in events(s, title) for p in (e.get("participants") or {}).values() if p.get("participationStatus") or not p.get("roles") is None}
def organiser(s, title): return [(e.get("organizerCalendarAddress") or "").replace("mailto:", "") for e in events(s, title)]
def letters(s, title): return [x["subject"].split(" @")[0].split(":")[0] for x in s.emails() if title in x["subject"]]
def hears(s, title, want, what):
    """What came since the last look: exactly these, and nothing after them"""
    had = read.get((s.user, title), 0); new = lambda: letters(s, title)[had:]
    until(lambda: len(new()) >= len(want), 15); time.sleep(2.5 if want else 4)
    got = new(); read[(s.user, title)] = had + len(got)
    return check(got == want, f"{what}: {s.user} hears {', '.join(want) or 'nothing'}", got)
def seen(name, role=""): return app[0].tell(f'expect "{name}" {role}'.strip())[0]
def planner():
    app[0].tell("key esc"); app[0].tell("wait 200")  # a card that is open takes the keys
    app[0].do("cmd go-calendar", "wait 300", "key a", "wait 400")
def large(words):
    planner(); app[0].do("key c", "wait 200", f"type {words}", "wait 100", 'click "More details"', "wait 400")
def guest(*who): app[0].do(*(x for w in who for x in ('click "Guests" text', f"type {w}@example.org,", "wait 300")))
def edit(title):
    becomes(lambda: any(e["title"] == title for e in app[0].json("calendar")["events"]), f"{title} is here", 20)
    app[0].tell("key esc"); planner(); app[0].do(f'click "{title}" event', "wait 400", 'click "Edit" button', "wait 500")
def button(name): return app[0].do(f'click "{name}" button', "wait 700")
def raw(title, **more):
    r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal(): True}, "title": title, "uid": "raw-" + title.replace(" ", "-"), "start": stamp(9), "timeZone": "Asia/Tbilisi", "duration": "PT1H", **more}})
    assert r.get("created"), r
def person(who, **more): return {"@type": "Participant", "calendarAddress": f"mailto:{who}@example.org", "roles": {"attendee": True}, "participationStatus": "needs-action", **more}

def dato_too():
    """dato's account is signed in here as well, once"""
    a = app[0]
    if len(app) > 1: return
    a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "dato"); becomes(lambda: seen("Open the inbox"), "dato is in as well", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500"); a.tell("key esc"); app.append("dato")

@test("491")
def begins():
    app[0] = a = App("one", size="1300x1200")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: seen("Open the inbox"), "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500"); until(lambda: a.json("calendar")["calendars"], 20)

@test("491")
def a_meeting():
    """From the first invitation to the end: moved, a guest more, a guest less, only a reminder, called off"""
    a, t = app[0], "Regatta"
    large(f"{t} tomorrow 15:00"); guest("beka"); a.shot("invite-new"); button("Send invitations")
    hears(beka, t, ["Invitation"], "new"); check(organiser(ana, t) == organiser(beka, t) == ["ana@example.org"], "ana is the organiser, here and there", (organiser(ana, t), organiser(beka, t)))
    check(people(ana, t) == {"ana@example.org": "accepted", "beka@example.org": "needs-action"}, "with her among those who come", people(ana, t))
    edit(t); a.shot("invite-edit"); a.do('expect "Save" button', 'click "Starts" text', "key ctrl+a", "type tomorrow 17:00", "wait 300"); check(seen("Save and tell the guests", "button"), "it says that they are told"); button("Save and tell the guests")
    hears(beka, t, ["Updated invitation"], "moved"); check([e["start"][11:16] for e in events(beka, t)] == ["17:00"], "beka has the new time", events(beka, t))
    edit(t); guest("dato"); button("Save and tell the guests"); hears(dato, t, ["Updated invitation" if not letters(dato, t) or letters(dato, t)[0].startswith("Updated") else "Invitation"], "dato is asked as well"); check(len(events(dato, t)) == 1, "and has it"); read[("beka", t)] = len(letters(beka, t))
    edit(t); a.do('click "Remove this guest" button', "wait 200"); gone, stays = (beka, dato) if not seen("beka@example.org") and not seen("Beka") else (dato, beka); read[(gone.user, t)] = len(letters(gone, t)); button("Save and tell the guests")
    hears(gone, t, ["Cancelled"], "taken out"); check(all(e.get("status") == "cancelled" for e in events(gone, t)), "his calendar knows it", events(gone, t)); read[(stays.user, t)] = len(letters(stays, t))
    until(lambda: len(letters(stays, t)) >= 3, 12); time.sleep(4); had = len(letters(stays, t)); note(f"{stays.user} has {letters(stays, t)}"); read[(stays.user, t)] = had
    edit(t); a.do('click "Add another" button', "wait 300", 'click "1 h before" menuitem', "wait 200"); check(not seen("Save and tell the guests") and seen("Save", "button"), "only a reminder: nobody is told, and it does not say so"); button("Save"); hears(stays, t, [], "a reminder")
    a.tell("key esc"); planner(); a.do(f'click "{t}" event', "wait 400", 'click "Delete" button', "wait 400", 'click "Delete and tell the guests" button', "wait 500"); hears(stays, t, ["Cancelled"], "deleted"); hears(gone, t, [], "deleted"); check(letters(ana, t) == [], "ana gets no letter of her own", letters(ana, t))

@test("491")
def answers():
    """beka answers in his own program; ana sees it in the event. Both ways: through the small form this time"""
    a, t = app[0], "Harvest"; planner(); a.do("key c", "wait 200", f"type {t} tomorrow 12:00 beka@example.org", "wait 400"); a.shot("invite-small"); button("Send invitations"); hears(beka, t, ["Invitation"], "the small form")
    b = App("beka", size="1300x1100"); b.do('expect "Welcome to Fosta"'); sign_in(b, "beka"); becomes(lambda: b.tell('expect "Open the inbox"')[0], "beka is in", 20); b.do("wait 300", 'click "Open the inbox"', "wait 800")
    name = next(x for x in beka.emails() if t in x["subject"]); b.do(f'click "{name["from"][0].get("name") or "ana@example.org"}, {name["subject"][:20]}"', "wait 900", 'click "Yes" button', 'expect "Accepted. The organiser will be told."'); b.quit()
    same(lambda: people(ana, t).get("beka@example.org"), "accepted", "his yes is in ana's calendar", 20)
    becomes(lambda: any(g["email"] == "beka@example.org" and g["status"] == 1 for e in a.json("calendar")["events"] if e["title"] == t for g in e["guests"]), "and in her program", 20)
    a.tell("key esc"); planner(); a.do(f'click "{t}" event', "wait 500", 'expect "2 guests, 2 coming" label'); a.shot("invite-answered"); a.tell("key esc"); check(letters(ana, t) == ["Accepted"], "one letter tells of it", letters(ana, t))

def alias():
    """ana has a second address, and the program knows it"""
    def admin(path, body, method):
        r = urllib.request.Request(URL + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"}); return json.loads(urllib.request.urlopen(r).read())
    if ONE:
        ask = lambda what, **args: admin("/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[what, args, "0"]]}, "POST")["methodResponses"][0][1]
        who = next(x for x in ask("x:Account/get", ids=None)["list"] if x["name"] == "ana"); ask("x:Account/set", update={who["id"]: {"aliases": {"0": {"name": "a.first", "domainId": who["domainId"]}}}})
    else: admin("/api/principal/ana", [{"action": "addItem", "field": "emails", "value": "a.first@example.org"}], "PATCH")
    if not any(i["email"].startswith("a.first") for i in ana.ask("Identity/get", ids=None)["list"]): ana.ask("Identity/set", create={"x": {"name": "Ana First", "email": "a.first@example.org"}})
    a = app[0]; a.do("cmd refresh"); becomes(lambda: any(i["email"].startswith("a.first") for x in a.model("none")["accounts"] for i in x["identities"]), "the second address is known here", 60)

@test("491")
def several_addresses():
    """A second address of the account, and a second account: the organiser is the address of the account that the calendar belongs to"""
    alias(); a = app[0]
    large("Aliased tomorrow 10:00"); guest("beka"); button("Send invitations"); hears(beka, "Aliased", ["Invitation"], "two addresses"); check(organiser(beka, "Aliased") == ["ana@example.org"], "from the address of the account", organiser(beka, "Aliased"))
    dato_too()
    until(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) > 1, 20); his = [c["name"] for c in a.json("calendar")["calendars"] if c["account"] == a.model("none")["accounts"][-1]["id"]][0]
    large("Datos turn tomorrow 11:00"); guest("beka"); a.do("scroll 650 600 0 3000", "wait 400"); a.do('click "Mariam"' if False else f'click "{[c["name"] for c in a.json("calendar")["calendars"] if c["name"] != his][0]}" combobox', "wait 300") if a.tell(f'expect "{[c["name"] for c in a.json("calendar")["calendars"] if c["name"] != his][0]}" combobox')[0] else a.tell("print"); a.tell(f'click "{his}"'); a.do("wait 300"); a.shot("invite-calendar"); button("Send invitations")
    hears(beka, "Datos turn", ["Invitation"], "the calendar of the second account"); check(organiser(beka, "Datos turn") == ["dato@example.org"] and len(events(dato, "Datos turn")) == 1 and not events(ana, "Datos turn"), "dato is the organiser, in his own calendar", (organiser(beka, "Datos turn"), events(ana, "Datos turn")))

@test("491")
def not_the_organiser():
    """No guests; somebody else's; a file, and taken back; a calendar of dato's that ana may write into; one that is over"""
    a = app[0]; large("Alone tomorrow 9:00"); check(seen("Create", "button") and not seen("Send invitations"), "without guests: Create"); button("Create"); same(lambda: len(events(ana, "Alone")), 1, "it is saved"); e = events(ana, "Alone")[0]; check(not e.get("participants") and not e.get("organizerCalendarAddress"), "and nobody is in it, not even ana", e)
    raw("Of big", organizerCalendarAddress="mailto:big@example.org", participants={"b": person("big", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "a": person("ana", participationStatus="accepted"), "k": person("beka")})
    edit("Of big"); check(seen("Save", "button") and not seen("tell the guests") and not seen("Send invitations"), "somebody else's: nothing about the guests"); a.do('click "Notes" text', "type mine only"); button("Save"); same(lambda: "mine only" in json.dumps(events(ana, "Of big")), True, "saved"); check(organiser(ana, "Of big") == ["big@example.org"], "big stays the organiser", organiser(ana, "Of big"))
    for s in (beka, big): hears(s, "Of big", [], "somebody else's event")
    day = time.strftime("%Y%m%d", time.gmtime(SOON)); f = DIR + "/three.ics"
    one = lambda n, org: f"BEGIN:VEVENT\r\nUID:file-{n}\r\nDTSTAMP:20261220T000000Z\r\nDTSTART:{day}T1{n}0000Z\r\nDTEND:{day}T1{n}3000Z\r\nSUMMARY:Filed {n}\r\n{org}ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org\r\nEND:VEVENT\r\n"
    open(f, "w", newline="").write("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\n" + one(1, "ORGANIZER:mailto:ana@example.org\r\n") + one(2, "") + one(3, "ORGANIZER:mailto:big@example.org\r\n") + "END:VCALENDAR\r\n")
    a.tell("key esc"); planner(); a.do(f"drop 700 500 {f}", "wait 1500"); same(lambda: [len(events(ana, f"Filed {n}")) for n in (1, 2, 3)], [1, 1, 1], "three events out of a file"); hears(beka, "Filed", [], "a file"); a.shot("invite-file")
    a.tell("key esc"); a.do("wait 300", "key ctrl+z"); same(lambda: sum(len(events(ana, f"Filed {n}")) for n in (1, 2, 3)), 0, "taken back"); hears(beka, "Filed", [], "taken back"); hears(big, "Filed", [], "taken back")
    r = dato.ask("Calendar/set", update={cal(dato): {f"shareWith/{ana.id}": {"mayReadItems": True, "mayWriteAll": True, "mayUpdatePrivate": True, "mayWriteOwn": True, "mayRSVP": True}}}); check(r.get("updated"), "dato shares his calendar", r); a.do("cmd refresh")
    own = {x["id"] for x in a.model("none")["accounts"] if x["identities"]}; his = until(lambda: [c["name"] for c in a.json("calendar")["calendars"] if c["account"] not in own], 90)
    if check(his, "it is here"):
        large("In his tomorrow 13:00"); guest("beka"); a.do("scroll 650 600 0 3000", "wait 400"); mine = next(c["name"] for c in a.json("calendar")["calendars"] if c["default"] and c["account"] in own); a.tell(f'click "{mine}" combobox') if a.tell(f'expect "{mine}" combobox')[0] else a.tell(f'click "{mine}"'); a.do("wait 300"); a.tell(f'click "{his[0]}"'); a.do("wait 400"); a.shot("invite-shared")
        check(seen("Guests are not told of events in a calendar that somebody shares with you.") and seen("Create", "button") and not seen("Send invitations"), "a calendar that dato shares: it says that nobody is told"); button("Create"); hears(beka, "In his", [], "a shared calendar"); check(not any(organiser(dato, "In his")) or ONE, "and ana is not the organiser", organiser(dato, "In his"))
    large(f"Bygone {time.strftime('%d %B %Y', time.gmtime(time.time() - 3 * 86400))} 10:00"); guest("beka"); a.shot("invite-over"); check(seen("It is over, so the guests are not told.") and seen("Create", "button"), "one that is over: it says so"); button("Create"); same(lambda: len(events(ana, "Bygone")), 1, "it is saved"); hears(beka, "Bygone", [], "one that is over")

@test("491")
def from_before():
    """Events with guests from before the cure: opened and saved nobody is told; it says that they were never invited, and invites when it is asked to"""
    a, t = app[0], "Forgotten"; raw(t, participants={"k": person("beka")}); note(f"the server has as organiser: {organiser(ana, t)}"); edit(t); a.shot("invite-before")
    if any(organiser(ana, t)): # 1.3.2 names one by itself: then nothing shows that nobody was asked
        a.do('click "Notes" text', "type hello"); check(seen("Save and tell the guests", "button"), "it says that they are told"); button("Save and tell the guests"); hears(beka, t, ["Invitation"], "saved"); return
    check(seen("These guests have not been invited yet.") and seen("Save", "button") and not seen("Save and tell"), "it is said")
    a.do('click "Notes" text', "type hello"); button("Save"); same(lambda: "hello" in json.dumps(events(ana, t)), True, "saved"); hears(beka, t, [], "saved"); check(not any(organiser(ana, t)), "and still nobody organises it", organiser(ana, t))
    edit(t); a.do('click "Send invitations" button', "wait 700"); hears(beka, t, ["Invitation"], "invited on purpose"); check(organiser(ana, t) == ["ana@example.org"], "by ana", organiser(ana, t))

@test("beside")
def from_a_letter():
    """A letter dropped on a time beside the mail becomes an event with its people, and none of them hears of it until ana says so; the same by the command"""
    a, t = app[0], "Boathouse"; deliver("ana", f"Re: {t}", frm="Beka <beka@example.org>", mail_from="beka@example.org", headers={"To": "ana@example.org, big@example.org"})
    a.tell("key esc"); a.do("cmd go-mail", "wait 300", "size 1500 1000 1"); becomes(lambda: seen(f"Beka, {t}") or seen(f"Beka, Re: {t}"), "the letter is here", 30); row = f"Beka, {t}" if seen(f"Beka, {t}") else f"Beka, Re: {t}"
    a.do("cmd calendar-beside", "wait 500", 'click "Next day" button', "wait 500", f'dragover "{row}" 1400 700', "wait 300"); a.shot("beside-held"); a.do("release", "wait 600"); a.shot("beside-dropped")
    check(seen("These guests have not been invited yet.") and seen("Create", "button"), "it does not ask anybody by itself"); button("Create"); same(lambda: len(events(ana, t)), 1, "it is in the calendar")
    e = events(ana, t); there = {(p.get("calendarAddress") or "").replace("mailto:", "") for p in (e[0].get("participants") or {}).values()}; check({"beka@example.org", "big@example.org"} <= there, "with both of them", there); check((e[0]["start"][11:16] >= "10:00"), "at the time it was dropped on", e[0]["start"]); note(f"the server has as organiser: {organiser(ana, t)}")
    for who in (beka, big): hears(who, t, [], "dropped"); check(not events(who, t), f"{who.user} has nothing in the calendar", events(who, t))
    a.do(f'click "{t}" event', "wait 400", 'click "Edit" button', "wait 500"); a.shot("beside-edit"); button("Send invitations" if seen("Send invitations", "button") else "Save and tell the guests") if not any(organiser(ana, t)) else a.tell("key esc")
    if not any(organiser(ana, t)) or ONE is False:
        for who in (beka, big): hears(who, t, ["Invitation"], "invited on purpose")
    a.do(f'click "{row}"', "wait 500", "cmd letter-event", "wait 500"); check(seen("These guests have not been invited yet."), "the command: the same form"); button("Create"); same(lambda: len(events(ana, t)), 2, "a second one")
    for who in (beka, big): hears(who, t, [], "by the command")
    a.do("cmd calendar-beside", "size 1300 1200 1", "wait 300"); ana.ask("CalendarEvent/set", destroy=[x["id"] for x in events(ana, t)]) # that day is full in the month, and the next tests look for theirs there

@test("491")
def one_day():
    """A guest for one day of a series that ana keeps for herself"""
    a, t = app[0], "Lessons"; raw(t, recurrenceRule={"@type": "RecurrenceRule", "frequency": "daily", "count": 4}); edit(t); guest("beka"); button("Send invitations"); a.do('click "Only this one" button', "wait 700")
    hears(beka, t, ["Invitation"], "one day"); days = [e for e in events(beka, t)]; note(json.dumps(days)[:700]); check(len(days) <= 1 and not any(e.get("recurrenceRule") for e in days), "for that day, not for all", days)
    a.tell("key esc"); planner(); a.do(f'click "{t}" event', "wait 400"); a.shot("invite-day"); a.tell("key esc")

def quiet_s(who, title, what):
    """The question is open, and nothing has gone out"""
    had = read.get((who.user, title), 0); time.sleep(3.5); check(len(letters(who, title)) == had, f"{what}: no letter before the answer", letters(who, title)[had:])
def begins_at(s, title): return [e["start"][:16] for e in events(s, title)]
def asks(what, words, shot=None):
    ok = seen(words); check(ok, f"{what}: it asks", words); app[0].shot(shot) if shot or not ok else None; return ok

@test("505")
def asked_first():
    """A drag, an edge, a key, Undo and Redo: before a letter goes out it asks, once; 'Put it back' sends nothing, and the answer sends one"""
    a, t = app[0], "Mooring"; large(f"{t} tomorrow 10:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "new"); first = begins_at(ana, t)
    a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", "key right", "wait 500"); place = lambda: [int(v) for v in a.tell(f"where {t} event")[1].split()]
    def pull(dy, edge=None):
        x, y, w, h = place(); y0 = y + (h - 3 if edge == "end" else 3 if edge == "start" else h // 2); a.do(f"drag {x + 60} {y0} {x + 60} {y0 + dy}", "wait 400")
    pull(120); asks("dragged", "Tell the guests?", "asked-drag"); quiet_s(beka, t, "dragged"); button("Put it back"); check(begins_at(ana, t) == first, "it is where it was", begins_at(ana, t)); hears(beka, t, [], "put back")
    pull(120); a.do("key enter", "wait 400"); check(begins_at(ana, t) == first, "Enter alone does not send"); a.tell("key esc"); hears(beka, t, [], "Enter, Esc"); check(not seen("Tell the guests?"), "it is closed")
    for edge in ("end", "start"): pull(60 if edge == "end" else -60, edge); asks(f"its {edge} pulled", "Tell the guests?"); button("Put it back")
    hears(beka, t, [], "longer and shorter, put back"); check(begins_at(ana, t) == first and events(ana, t)[0].get("duration") == "PT1H", "as it was", events(ana, t)[0].get("duration"))
    pull(120); button("Change and tell the guests"); hears(beka, t, ["Updated invitation"], "dragged and told"); second = begins_at(ana, t); check(second != first and begins_at(beka, t) == second, "both have the new time", (second, begins_at(beka, t)))
    a.do("key ctrl+z", "wait 400"); asks("Ctrl+Z", "Undo this?", "asked-undo"); quiet_s(beka, t, "Ctrl+Z"); button("Leave it"); hears(beka, t, [], "left"); check(begins_at(ana, t) == second, "it stays")
    a.do("key ctrl+z", "wait 400"); button("Undo and tell the guests"); hears(beka, t, ["Updated invitation"], "undone"); check(begins_at(ana, t) == first == begins_at(beka, t), "back for both", (begins_at(ana, t), begins_at(beka, t)))
    a.do("cmd redo", "wait 400"); asks("Redo", "Do this again?"); button("Leave it"); hears(beka, t, [], "Redo, left"); a.do("cmd redo", "wait 400"); button("Redo and tell the guests"); hears(beka, t, ["Updated invitation"], "done again"); check(begins_at(ana, t) == second, "as it was after the drag")
    a.tell("key esc"); a.do("key m", "wait 500"); x, y, w, h = place(); far = x + 2 * w < 1290; a.do(f"drag {x + 20} {y + h // 2} {x + 20 + (w + 6 if far else 0)} {y + h // 2 + (0 if far else 205)}", "wait 400"); asks("in the month", "Tell the guests?", "asked-month"); button("Put it back"); hears(beka, t, [], "month, put back"); check(begins_at(ana, t) == second, "where it was")
    a.do("key a", "wait 500", f'click "{t}" event', "wait 400", "key delete", "wait 400"); asks("the Delete key", f"Delete “{t}”?", "asked-delete"); quiet_s(beka, t, "Delete"); button("Keep it"); hears(beka, t, [], "kept"); check(len(events(ana, t)) == 1, "it is there")
    a.tell("key esc"); a.do(f'click "{t}" event', "wait 400", "key delete", "wait 400"); button("Delete and tell the guests"); hears(beka, t, ["Cancelled"], "deleted"); check(not events(ana, t), "and gone")
    a.do('click "Undo" button', "wait 400") if a.tell('expect "Undo" button')[0] else a.do("key ctrl+z", "wait 400"); asks("Undo of that", "Undo this?"); button("Leave it"); hears(beka, t, [], "left deleted")

@test("505")
def asked_once_for_a_series():
    """Which ones, and that the guests are told, in one question; then none"""
    a, t = app[0], "Drills"; large(f"{t} every day tomorrow 9:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "a series"); a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", "key right", "wait 500")
    x, y, w, h = [int(v) for v in a.tell(f"where {t} event")[1].split()]; pull = lambda: a.do(f"drag {x + 60} {y + h // 2} {x + 60} {y + h // 2 + 120}", "wait 400")
    pull(); asks("dragged", "Change a repeating event", "asked-series"); check(any(a.tell(f'expect "“{t}” on {time.strftime(form, time.gmtime(SOON - 4 * 86400))} belongs to a series. The guests get a letter about it."')[0] for form in ("%A %-d %B", "%A %-d %B %Y")), "with the letter in the same question"); quiet_s(beka, t, "dragged"); button("Cancel"); hears(beka, t, [], "cancelled")
    pull(); a.do('click "Only this one" button', "wait 500"); check(not seen("Tell the guests?"), "not a second question"); hears(beka, t, ["Updated invitation"], "one day")
    # That day, which differs from the others by now, is deleted: only that one
    a.do(f'click "{t}" event', "wait 400", "key delete", "wait 400"); asks("the changed day deleted", "Delete a repeating event", "asked-day"); a.do('click "Only this one" button', "wait 700"); same(lambda: len(events(ana, t)), 1, "the series is still there"); hears(beka, t, ["Cancelled" if ONE else "Updated invitation"], "that day deleted")
    v = [v for e in events(ana, t) for v in (e.get("recurrenceOverrides") or {}).values()]; check(len(v) == 1 and v[0].get("excluded"), "one day less", v)

@test("955")
def asked_elsewhere_meanwhile():
    """Which days are meant is asked, and nobody hears of it. While that stands open another computer asks beka to it: from then on the question says that a letter goes out"""
    a, t = app[0], "Sculls"; a.tell("key esc"); large(f"{t} every day tomorrow 13:00"); button("Create"); a.quiet(); a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", "key right", "wait 500")
    told = lambda: any(a.tell(f'expect "“{t}” on {time.strftime(form, time.gmtime(SOON - 4 * 86400))} belongs to a series. The guests get a letter about it."')[0] for form in ("%A %-d %B", "%A %-d %B %Y") )
    x, y, w, h = [int(v) for v in a.tell(f"where {t} event")[1].split()]; a.do(f"drag {x + 60} {y + h // 2} {x + 60} {y + h // 2 + 120}", "wait 400"); asks("dragged", "Change a repeating event"); check(not told(), "nobody is asked to it, and it says nothing of a letter")
    set_quietly(ana, t, organizerCalendarAddress="mailto:ana@example.org", participants={"a": person("ana", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "b": person("beka")}); becomes(told, "beka is asked elsewhere, and the same question says so", 40); a.shot("asked-meanwhile"); hears(beka, t, [], "before the answer")
    a.do('click "All of them" button', "wait 500"); hears(beka, t, ["Invitation"], "all of them")
    ana.ask("CalendarEvent/set", destroy=[events(ana, t)[0]["id"]], sendSchedulingMessages=False); becomes(lambda: not any(e["title"] == t for e in a.json("calendar")["events"]), "it makes room for what comes after", 40)

@test("505")
def not_asked():
    """Where nobody is told nothing is asked"""
    a = app[0]; large("Solo tomorrow 13:00"); button("Create"); a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", "key right", "wait 500")
    x, y, w, h = [int(v) for v in a.tell("where Solo event")[1].split()]; was = begins_at(ana, "Solo"); a.do(f"drag {x + 60} {y + h // 2} {x + 60} {y + h // 2 + 60}", "wait 500"); check(not seen("Tell the guests?"), "no guests"); same(lambda: begins_at(ana, "Solo") != was, True, "it is moved")
    a.do("key ctrl+z", "wait 500"); check(not seen("Undo this?"), "nor for its Undo"); same(lambda: begins_at(ana, "Solo") == was, True, "back")
    if not ONE:
        raw("Unasked", start=stamp(11, -4), participants={"k": person("beka")}); becomes(lambda: any(e["title"] == "Unasked" for e in a.json("calendar")["events"]), "one whose guests were never invited", 20)
        a.do("key a", "wait 400", 'click "Unasked" event', "wait 400", "key delete", "wait 500"); check(not seen("Delete “Unasked”?"), "no question"); same(lambda: len(events(ana, "Unasked")), 0, "deleted"); hears(beka, "Unasked", [], "guests who were never invited")
    raw("Gone by", start=stamp(9, -9), organizerCalendarAddress="mailto:ana@example.org", participants={"o": person("ana", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "k": person("beka")}); becomes(lambda: any(e["title"] == "Gone by" for e in a.json("calendar")["events"]), "one that is over", 20)
    a.do("cmd go-calendar", "key w", "wait 500"); seen("Gone by", "event") or a.do("key pgup", "wait 500") # on a Thursday four days ago is still this week
    a.do('click "Gone by" event', "wait 400", "key delete", "wait 500"); check(not seen("Delete “Gone by”?"), "no question"); same(lambda: len(events(ana, "Gone by")), 0, "deleted"); hears(beka, "Gone by", [], "one that is over")

@test("505")
def not_coming():
    """An invitation that ana has accepted: deleting it writes to the organiser, so that is asked, too"""
    a, t = app[0], "Of big two"; o = {"@type": "Event", "calendarIds": {cal(big): True}, "title": t, "uid": "big-2", "start": stamp(9), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "organizerCalendarAddress": "mailto:big@example.org", "participants": {"b": person("big", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "a": person("ana")}}
    big.ask("CalendarEvent/set", create={"x": o}, sendSchedulingMessages=True); becomes(lambda: any(e["title"] == t for e in a.json("calendar")["events"]), "it is here", 30)
    a.tell("key esc"); planner(); a.do(f'click "{t}" event', "wait 400", 'click "Yes" button', "wait 500"); hears(big, t, ["Accepted"], "accepted"); a.tell("key esc"); a.do(f'click "{t}" event', "wait 400", "key delete", "wait 400"); asks("deleted", f"Delete “{t}”?", "asked-guest"); check(a.tell(f'tells "Delete “{t}”?" The organiser gets a letter that you are not coming.')[0], "it says who hears of it"); button("Keep it"); hears(big, t, [], "kept")
    a.tell("key esc"); a.do(f'click "{t}" event', "wait 400", "key delete", "wait 400"); button("Delete and tell the organiser"); hears(big, t, ["Declined"], "deleted")

@test("491")
def out_of_a_file():
    """A meeting of our own comes out of a file: beka hears of none of it, not when it is taken back, done again, deleted and brought back either"""
    a, t, f = app[0], "Archived talk", DIR + "/one.ics"; day = time.strftime("%Y%m%d", time.gmtime(SOON))
    open(f, "w", newline="").write(f"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:again-1\r\nDTSTAMP:20261220T000000Z\r\nDTSTART:{day}T110000Z\r\nDTEND:{day}T113000Z\r\nSUMMARY:{t}\r\nORGANIZER:mailto:ana@example.org\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
    def then(what, n, *do): a.do("key esc", "wait 300", *do, "wait 400"); check(not seen("Undo this?") and not seen("Do this again?") and not seen(f"Delete “{t}”?"), f"{what}: no question"); same(lambda: len(events(ana, t)), n, what); hears(beka, t, [], what)
    a.tell("key esc"); planner(); a.do(f"drop 700 500 {f}", "wait 1500"); same(lambda: len(events(ana, t)), 1, "it is there"); hears(beka, t, [], "out of a file")
    then("taken back", 0, "key ctrl+z"); then("done again", 1, "key ctrl+shift+z"); then("taken back once more", 0, "key ctrl+z"); then("and done again", 1, "key ctrl+shift+z")
    then("deleted", 0, f'click "{t}" event', "wait 400", "key delete"); then("the deletion taken back", 1, "key ctrl+z")

@test("491")
def out_of_a_letter():
    """The same with a meeting of our own that lies in a letter as a file: 'Add to the calendar', Undo, Redo"""
    a, t = app[0], "Enclosed talk"; day = time.strftime("%Y%m%d", time.gmtime(SOON)); s = "Our plans"
    ics = f"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:enclosed-1\r\nDTSTAMP:20261220T000000Z\r\nDTSTART:{day}T120000Z\r\nDTEND:{day}T123000Z\r\nSUMMARY:{t}\r\nORGANIZER:mailto:ana@example.org\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    deliver("ana", s, raw=f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {s}\r\nMessage-ID: <enclosed{os.getpid()}@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nSee here.\r\n--m\r\nContent-Type: application/octet-stream; name=talk.ics\r\nContent-Disposition: attachment; filename=talk.ics\r\n\r\n{ics}--m--\r\n")
    a.tell("key esc"); becomes(lambda: a.email(s), "the letter is here", 20); a.do("cmd go-inbox", "wait 300", f'click "Outside, {s}" listitem', "wait 1500", 'click "talk.ics"', "wait 1500"); a.shot("enclosed"); a.do('click "Add to the calendar" button', "wait 600"); same(lambda: len(events(ana, t)), 1, "it is there"); hears(beka, t, [], "out of a letter")
    for key, n, what in (("ctrl+z", 0, "taken back"), ("ctrl+shift+z", 1, "done again")): a.do("key esc", "wait 300", f"key {key}", "wait 400"); same(lambda: len(events(ana, t)), n, what); hears(beka, t, [], what)
    a.do("cmd go-calendar", "wait 300")

@test("491")
def to_the_other_account():
    """A meeting that beka was asked to is put into the calendar of our other account, and changed there afterwards"""
    a, t = app[0], "Moving day"
    dato.ask("Calendar/set", update={cal(dato): {"shareWith": None}}); dato_too(); becomes(lambda: len(a.json("calendar")["calendars"]) == 2, "hers and his, and none that is shared", 60)
    first = a.model("none")["accounts"][0]["id"]; cals = a.json("calendar")["calendars"]; hers, his = [next(c["name"] for c in cals if (c["account"] == first) == mine) for mine in (True, False)]
    large(f"{t} tomorrow 18:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "new"); edit(t); a.do("scroll 650 600 0 3000", "wait 500", f'click "{hers}" combobox', "wait 400"); a.tell(f'click "{his}" menuitem') if a.tell(f'expect "{his}" menuitem')[0] else a.tell(f'click "{his}" option'); a.do("wait 600"); a.shot("moved-form")
    says = "The guests were invited from ana@example.org. They are not told what changes here."
    check(seen(says) and seen("Save", "button"), "it says beforehand that they hear of nothing any more"); a.do("key ctrl+enter", "wait 700"); same(lambda: (len(events(dato, t)), len(events(ana, t))), (1, 0), "it lies in the other calendar", 15); hears(beka, t, [], "put into the other calendar")
    edit(t); check(seen(says), "and says it there, too"); a.shot("moved-edit"); a.do("scroll 650 600 0 -3000", "wait 300", 'click "Starts" text', "key ctrl+a", "type tomorrow 20:00", "wait 300", "key ctrl+enter", "wait 700"); same(lambda: [e["start"][11:16] for e in events(dato, t)], ["20:00"], "changed there"); hears(beka, t, [], "as it said")

@test("830", "831", "837")
def what_came_since():
    """Undo takes back what was done here and nothing else; and a series is cut at a single date beside its rule: as the server has it"""
    a, t = app[0], "Rowing"; first = int(SOON // 86400 * 86400) + 5 * 3600  # nine o'clock in Tbilisi
    a.do(f'do event-new "{t}" {first} 60 FREQ=WEEKLY;COUNT=4 beka@example.org'); same(lambda: len(events(ana, t)), 1, "it is there", 15); a.quiet(); time.sleep(1)
    a.do(f'do event-edit "{t}" 0 {first} {first} {t} again'); same(lambda: len(events(ana, f"{t} again")), 1, "with a new title", 15); a.quiet()
    e = events(ana, f"{t} again")[0]; who = next(k for k, p in e["participants"].items() if "beka" in (p.get("calendarAddress") or "")); second = stamp(9, 7)
    r = ana.ask("CalendarEvent/set", update={e["id"]: {f"participants/{who}/participationStatus": "declined", f"recurrenceOverrides": {second: {"excluded": True}}, "locations": {"1": {"@type": "Location", "name": "Boathouse"}}}}, sendSchedulingMessages=False); check(e["id"] in (r.get("updated") or {}), "another computer changes it", r)
    here = lambda: next((x for x in a.json("calendar")["events"] if x["title"].startswith(t)), {}); becomes(lambda: any(g["email"] == "beka@example.org" and g["status"] == 2 for g in here().get("guests", [])), "his no is here", 40)
    a.tell("key esc"); planner(); a.do("key ctrl+z", "wait 500"); a.shot("since-undo"); check(not seen("Undo and tell the guests"), "it asks nothing: who has said no gets no letter (983)"); same(lambda: len(events(ana, t)), 1, "the old title is back", 15); a.quiet(); time.sleep(1)
    e = events(ana, t)[0]; check(people(ana, t).get("beka@example.org") == "declined", "his no stays", people(ana, t)); check([p.get("name") for p in (e.get("locations") or {}).values()] == ["Boathouse"], "the place stays", e.get("locations")); check((e.get("recurrenceOverrides") or {}).get(second, {}).get("excluded"), "the deleted day stays deleted", e.get("recurrenceOverrides"))
    t = "Choir evening"; raw(t, recurrenceRule={"@type": "RecurrenceRule", "frequency": "weekly", "count": 4}, recurrenceOverrides={stamp(9, 9): {}}); extra = first + 9 * 86400; days = lambda: sorted(json.loads(a.tell(f'do occurrences "Choir" {first - 86400} {first + 60 * 86400}')[1] or "[]"))
    want = sorted([first + 7 * 86400 * k for k in range(4)] + [extra]); same(days, want, "four and a single one", 30); a.do(f'do event-edit "{t}" 2 {extra} {extra} Choir from now'); check(days() == want, "cut there, every day stays where it is", (days(), want)); a.quiet(); time.sleep(3); same(days, want, "also as the server gives it back", 20)
    e = events(ana, "Choir from now"); check(len(e) == 1 and e[0]["start"] == stamp(9, 14) and e[0]["recurrenceRule"].get("count") == 2, "the new series keeps its weekday and its number", e)

def set_quietly(s, title, **change): r = s.ask("CalendarEvent/set", update={events(s, title)[0]["id"]: change}, sendSchedulingMessages=False); assert r.get("updated"), r
def key_of(s, title, who): return next(k for k, p in events(s, title)[0]["participants"].items() if who in (p.get("calendarAddress") or ""))
def number(s, title): e = [x for x in s.emails(full=True) if title in x["subject"]][-1]; return max(int(n) for p in e["attachments"] if "calendar" in p["type"] or "ics" in p["type"] for n in re.findall(rb"SEQUENCE:(\d+)", s.blob(p["blobId"])))
def on_the_day(n, title): app[0].tell("key esc"); app[0].do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", *["key right"] * n, "wait 400", f'click "{title}" event', "wait 400") # n days from today
def by_day(s, title):
    """Whom each day that is different asks, and what he has said"""
    e = events(s, title)[0]; out = {}
    for day, o in (e.get("recurrenceOverrides") or {}).items():
        p = json.loads(json.dumps(o.get("participants") or e["participants"]))
        for k, v in o.items():
            k = k.split("/")
            if k[0] == "participants" and len(k) == 2: p.pop(k[1], None) if v is None else p.update({k[1]: v})
            if k[0] == "participants" and len(k) == 3: p[k[1]][k[2]] = v
        out[day] = {(x.get("calendarAddress") or "").replace("mailto:", "").split("@")[0]: x.get("participationStatus") for x in p.values() if ONE or "ana@" not in (x.get("calendarAddress") or "")}  # 0.15 leaves her out of a day that was written by its parts
    return out
def knows(title, who, status): return becomes(lambda: any(g["email"].startswith(who) and g["status"] == status for e in app[0].json("calendar")["events"] if e["title"] == title for g in e["guests"]), f"it is known here that {who} said {('nothing', 'yes', 'no', 'maybe')[status]}", 20)

@test("980", "981")
def the_only_guest():
    """The only guest is taken out and asked again, by hand, by Undo and by Redo: beka hears of each"""
    a, t = app[0], "Duet"; large(f"{t} tomorrow 11:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "new")
    edit(t); a.do('click "Remove this guest" button', "wait 300"); button("Save and tell the guests"); hears(beka, t, ["Cancelled"], "the only guest is taken out")
    edit(t); guest("beka"); button("Send invitations"); hears(beka, t, ["Updated invitation"], "asked again"); check([e.get("status") for e in events(beka, t)] != ["cancelled"], "and he has it", events(beka, t))
    for want in ("Cancelled", "Updated invitation"): a.do("key esc", "wait 200", "key ctrl+z", "wait 500"); button("Undo and tell the guests"); hears(beka, t, [want], "Undo")
    for want in ("Cancelled", "Updated invitation"): a.do("key esc", "wait 200", "cmd redo", "wait 500"); button("Redo and tell the guests"); hears(beka, t, [want], "Redo")
    planner(); a.do(f'click "{t}" event', "wait 400", "key delete", "wait 400"); button("Delete and tell the guests"); hears(beka, t, ["Cancelled"], "deleted"); off = number(beka, t)
    a.do("key esc", "wait 200", "key ctrl+z", "wait 500"); button("Undo and tell the guests"); hears(beka, t, ["Invitation"], "Undo of that"); check(number(beka, t) > off, "under a higher number than the letter that called it off", (off, number(beka, t)))

@test("983", "984")
def who_has_said_no():
    """The server writes nothing to who has said no, until the hour changes: so no letter is promised. And somebody else's meeting, doubled, is one's own"""
    a, t = app[0], "Solo part"; large(f"{t} tomorrow 12:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "new"); set_quietly(ana, t, **{f"participants/{key_of(ana, t, 'beka')}/participationStatus": "declined"}); knows(t, "beka", 2)
    edit(t); a.do('click "Place" text', "type Hall"); check(seen("Save", "button") and not seen("Save and tell"), "a place: it promises nothing"); button("Save"); same(lambda: "Hall" in json.dumps(events(ana, t)), True, "saved"); hears(beka, t, [], "a place")
    edit(t); a.do('click "Starts" text', "key ctrl+a", "type tomorrow 15:00", "wait 300"); check(seen("Save and tell the guests", "button"), "another hour: he is asked anew"); button("Save and tell the guests"); hears(beka, t, ["Updated invitation"], "another hour"); same(lambda: people(ana, t).get("beka@example.org"), "needs-action", "he has not answered to that")
    t = "Of big four"; raw(t, organizerCalendarAddress="mailto:big@example.org", participants={"b": person("big", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "a": person("ana", participationStatus="accepted")})
    becomes(lambda: any(e["title"] == t for e in a.json("calendar")["events"]), "somebody else's is here", 20); planner(); a.do(f'click "{t}" event', "wait 400", 'click "More" button', "wait 300", 'click "Duplicate" menuitem', "wait 500"); button("Create"); same(lambda: len(events(ana, t)), 2, "it is there twice")
    check(sorted(bool(e.get("participants")) for e in events(ana, t)) == [False, True], "the second one has no guests: big knows nothing of it", [e.get("participants") for e in events(ana, t)])

@test("985", "986", "987")
def the_list_of_all():
    """beka has said no to one day, and another one was moved. Then big is asked to all of them, all of them move, and beka goes: each time from the last day"""
    a, t = app[0], "Quartet"; large(f"{t} every day tomorrow 9:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "a series"); first = int(SOON // 86400 * 86400) - 4 * 86400 + 5 * 3600
    day = lambda n, h=9: time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(first + n * 86400 + (h - 5) * 3600)); who = key_of(ana, t, "beka"); me = {"ana": "accepted"} if ONE else {}
    set_quietly(ana, t, **{f"participants/{who}/participationStatus": "accepted", "recurrenceOverrides": {day(1): {f"participants/{who}/participationStatus": "declined"}}}); knows(t, "beka", 2)
    a.do(f'do event-edit "{t}" 1 {first + 2 * 86400} {first + 2 * 86400 + 7200} {t}'); hears(beka, t, ["Updated invitation"], "one day moved")
    def all_of(what, *do):
        on_the_day(4, t); a.do('click "Edit" button', "wait 500", *do); button("Save and tell the guests"); button("All of them"); a.quiet(); check(not seen("The server refused this"), f"{what}: the server takes it")
    all_of("big as well", 'click "Guests" text', "type big@example.org,", "wait 300"); hears(big, t, ["Updated invitation"], "asked to all of them"); hears(beka, t, ["Updated invitation"], "big as well"); same(lambda: people(ana, t), {"ana@example.org": "accepted", "beka@example.org": "accepted", "big@example.org": "needs-action"}, "beka's yes stays")
    same(lambda: by_day(ana, t), {day(1): {**me, "beka": "declined", "big": "needs-action"}, day(2): {**me, "beka": "needs-action", "big": "needs-action"}}, "and his no to that day, and big is asked for each")
    stand = [g["email"] for e in a.json("calendar")["events"] if e["title"] == t and e["rrule"] for g in e["guests"] if not g["organizer"]]; out = ('click "Remove this guest" button', "wait 300")  # the last of them
    all_of("beka goes", *(out if stand[-1].startswith("beka") else (*out, *out, 'click "Guests" text', "type big@example.org,", "wait 300"))); hears(beka, t, ["Cancelled"], "taken out")
    same(lambda: ("beka@example.org" in people(ana, t), {w for d in by_day(ana, t).values() for w in d}), (False, {*me, "big"}), "of no day is he a guest any more")
    all_of("dato, and an hour later", 'click "Guests" text', "type dato@example.org,", "wait 300", 'click "Starts" text', "key ctrl+a", f"type {time.strftime('%d %B %Y', time.gmtime(first + 3 * 86400))} 10:00", "wait 300"); same(lambda: sorted(by_day(ana, t)), [day(1, 10), day(2, 10)], "the days go along"); check(all("dato" in d for d in by_day(ana, t).values()), "dato is asked for each of them", by_day(ana, t))

@test("982")
def one_day_of_theirs():
    """big moves one day of a series, and ana stands in that day under a name of its own, as when the server has put it there: her answer is found there, by both of her computers"""
    a, t = app[0], "Of big five"; day = stamp(9, 1); raw(t, recurrenceRule={"@type": "RecurrenceRule", "frequency": "daily", "count": 3}, organizerCalendarAddress="mailto:big@example.org", participants={"b": person("big", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "a": person("ana", participationStatus="accepted")},
        recurrenceOverrides={day: {"start": stamp(12, 1), "participants/a": None, "participants/b": None, "participants/x": person("ana"), "participants/y": person("big", roles={"owner": True, "attendee": True}, participationStatus="accepted")}}); same(lambda: sum(e["title"] == t for e in a.json("calendar")["events"]), 2, "a series and its day", 20)
    for word, said in (("No", "declined"), ("Yes", "accepted")):
        on_the_day(6, t); button(word); hears(big, t, ["Declined" if word == "No" else "Accepted"], f"{word} to that day"); same(lambda: [e["my_status"] for e in a.json("calendar")["events"] if e["title"] == t and e["recurrence"]], [2 if word == "No" else 1], "it is in the calendar"); check(not ONE or by_day(ana, t).get(day, {}).get("ana") == said, "and on the server", by_day(ana, t))
        check(people(ana, t).get("ana@example.org") == "accepted", "and the others are as they were", people(ana, t))

def replies(who, title, status, start=None, rid=None, seq=None, uid=None, name="", minutes=60, by=None):
    """The answer of a guest whose own server writes it, as Google does; example.net says who may send its letters, but nothing about what to do with others: no DMARC"""
    e = events(ana, title)[0]; z = ";TZID=Asia/Tbilisi:"; flat = lambda t: t.replace("-", "").replace(":", ""); start = start or rid or e["start"]
    end = time.strftime("%Y%m%dT%H%M%S", time.gmtime(time.mktime(time.strptime(start, "%Y-%m-%dT%H:%M:%S")) - time.timezone + minutes * 60)); now = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    cal = ["BEGIN:VCALENDAR", "PRODID:-//Google Inc//Google Calendar 70.9054//EN", "VERSION:2.0", "CALSCALE:GREGORIAN", "METHOD:REPLY", "BEGIN:VEVENT", f"DTSTART{z}{flat(start)}", f"DTEND{z}{end}", f"DTSTAMP:{now}", "ORGANIZER;CN=Ana Test:mailto:ana@example.org", f"UID:{uid or e['uid']}",
           f"ATTENDEE;CUTYPE=INDIVIDUAL;ROLE=REQ-PARTICIPANT;PARTSTAT={status};CN={name or who}:mailto:{who}", *([f"RECURRENCE-ID{z}{flat(rid)}"] if rid else []), f"SEQUENCE:{e.get('sequence', 0) if seq is None else seq}", "STATUS:CONFIRMED", f"SUMMARY:{title}", "END:VEVENT", "END:VCALENDAR", ""]
    subject = f"{status.capitalize()}: {title} {next(count)}"
    if by:  # an account of this server: of his letters it is sure
        text = f"From: Gast <{who}>\nTo: ana@example.org\nSubject: {subject}\nMessage-ID: <{subject.split()[-1]}.{time.time()}@example.org>\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\nMIME-Version: 1.0\nContent-Type: text/calendar; charset=utf-8; method=REPLY\n\n" + "\n".join(cal)
        blob = json.loads(by.http(by.session["uploadUrl"].replace("{accountId}", by.id), text.replace("\n", "\r\n").encode(), "message/rfc822"))["blobId"]; i = by.ask("Email/import", emails={"i": {"blobId": blob, "mailboxIds": {by.box(role="sent")["id"]: True}}})["created"]["i"]["id"]
        r = by.ask("EmailSubmission/set", create={"s": {"identityId": by.ask("Identity/get", ids=None)["list"][0]["id"], "emailId": i, "envelope": {"mailFrom": {"email": who}, "rcptTo": [{"email": "ana@example.org"}]}}}); assert r.get("created"), r
    else: deliver("ana", subject, "\n".join(cal), frm=f"{name or 'Gast'} <{who}>", headers={"Content-Type": "text/calendar; charset=utf-8; method=REPLY"})
    return subject
count = __import__("itertools").count(1)
def open_letter(subject):
    a = app[0]; a.do("cmd go-inbox", "wait 300"); becomes(lambda: seen(f"Gast, {subject}"), f"the letter is here: {subject}", 20); a.do(f'click "Gast, {subject}"', "wait 900")
def outsider(title, also=None, **more): raw(title, organizerCalendarAddress="mailto:ana@example.org", participants={"a": person("ana", roles={"owner": True, "attendee": True}, participationStatus="accepted"), "g": {**person("x"), "calendarAddress": "mailto:gast@example.net", "name": "Gast"}, **({"b": person(also)} if also else {})}, **more)
def gast(title): return people(ana, title).get("gast@example.net")

@test("989")
def an_answer_nobody_vouches_for():
    """The server leaves an answer in the letter when it is not sure of the sender. Fosta says so and offers to enter it; nothing goes out, and Undo takes it back"""
    a, t = app[0], "Lantern"; outsider(t); becomes(lambda: any(e["title"] == t for e in a.json("calendar")["events"]), "it is here", 20)
    s = replies("gast@example.net", t, "ACCEPTED"); open_letter(s); time.sleep(2); check(gast(t) == "needs-action", "the server has not entered it", gast(t)); a.shot("answer-new")
    check(seen("Your calendar does not have this answer yet."), "it says that it is in the letter only"); check(seen("It is not certain that it comes from gast@example.net."), "and that nobody vouches for it")
    button("Enter the answer"); same(lambda: gast(t), "accepted", "one press enters it"); check(seen("Your calendar has this answer."), "it says so"); check(not seen("Enter the answer", "button"), "and offers nothing more"); a.shot("answer-in")
    a.do("key ctrl+z", "wait 500"); same(lambda: gast(t), "needs-action", "Undo takes it back"); check(seen("Enter the answer", "button"), "and it can be entered again"); button("Enter the answer"); same(lambda: gast(t), "accepted", "again")
    s = replies("gast@example.net", t, "DECLINED"); open_letter(s); check(seen("Your calendar has another answer: Yes."), "he has thought again"); button("Enter the answer"); same(lambda: gast(t), "declined", "his no")
    s = replies("other@example.net", t, "ACCEPTED", name="Gast"); open_letter(s); check(seen("other@example.net is not on the list of guests."), "somebody who was not asked"); check(not seen("Enter the answer", "button"), "cannot be entered")
    s = replies("gast@example.net", t, "ACCEPTED", uid="nobody-knows-it"); open_letter(s); check(seen("This event is not in your calendar.") and not seen("Enter the answer", "button"), "an event that is not here")
    check(not [e for e in ana.emails() if t in e["subject"] and e["from"][0]["email"] == "ana@example.org"], "no letter has gone out for it")

@test("989")
def an_answer_for_one_day():
    a, t = app[0], "Lanterns"; outsider(t, recurrenceRule={"@type": "RecurrenceRule", "frequency": "daily", "count": 4}); becomes(lambda: any(e["title"] == t for e in a.json("calendar")["events"]), "it is here", 20); day = stamp(9, 2)
    s = replies("gast@example.net", t, "DECLINED", rid=day); open_letter(s); check(seen("Enter the answer", "button"), "one day of a series"); a.shot("answer-day"); button("Enter the answer")
    same(lambda: by_day(ana, t).get(day, {}).get("gast"), "declined", "his no stands on that day"); check(gast(t) == "needs-action" and list(by_day(ana, t)) == [day], "and on no other", (gast(t), by_day(ana, t))); a.quiet(); time.sleep(2); check(seen("Your calendar has this answer."), "and here as well")
    a.do("key ctrl+z", "wait 500"); same(lambda: by_day(ana, t).get(day, {}).get("gast", "needs-action"), "needs-action", "Undo takes it back")
    s = replies("gast@example.net", t, "ACCEPTED"); open_letter(s); button("Enter the answer"); same(lambda: gast(t), "accepted", "all of them")

@test("990")
def an_answer_to_an_earlier_time():
    """big's yes to nine o'clock is on its way when the meeting is moved to eleven, and the server counts it for eleven. The letter says what it was for, and it can be taken out"""
    a, t = app[0], "Compass"; outsider(t, "big"); becomes(lambda: any(e["title"] == t for e in a.json("calendar")["events"]), "it is here", 20); was = events(ana, t)[0]; said = lambda: people(ana, t).get("big@example.org")
    first = int(SOON // 86400 * 86400) + 5 * 3600; a.do(f'do event-edit "{t}" 0 {first} {first + 7200} {t}'); same(lambda: begins_at(ana, t), [stamp(11)[:16]], "moved to eleven", 20); a.quiet(); e = events(ana, t)[0]; note(f"sequence {was.get('sequence')} -> {e.get('sequence')}")
    s = replies("gast@example.net", t, "ACCEPTED", start=was["start"], seq=was.get("sequence", 0)); open_letter(s); other = lambda: seen("The answer was given for another time")
    check(other() and seen("Your calendar does not have this answer yet."), "nobody vouches for this one: it is in the letter only, and was for another time"); check(gast(t) == "needs-action", "nothing is entered by itself", gast(t)); a.shot("answer-late")
    s = replies("big@example.org", t, "ACCEPTED", start=was["start"], seq=was.get("sequence", 0), by=big); same(said, "accepted", "the server counts big's for the new time", 20); open_letter(s); becomes(other, "but it was given for another one", 20); check(seen("Your calendar counts it all the same."), "both are said"); a.shot("answer-late-in")
    button("Take the answer out"); same(said, "needs-action", "it can be taken out"); becomes(lambda: seen("Enter the answer", "button"), "or entered all the same")
    s = replies("big@example.org", t, "ACCEPTED", by=big); same(said, "accepted", "an answer to the time that it has now"); open_letter(s); check(not other() and seen("Your calendar has this answer."), "is an ordinary one"); check(not seen("Take the answer out", "button"), "and stays")

@test("from which address")
def the_address_that_was_chosen():
    """The form offers every address of both accounts. The calendar goes with it, the guests hear from that address, and their answers find the event"""
    a = app[0]; alias(); dato_too(); until(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) > 1, 20); server_of = {"a.first": ana, "dato": dato}
    for who, title in (("a.first", "By her other name"), ("dato", "By dato")):
        s = server_of[who]; large(f"{title} tomorrow 10:00"); check(not seen("Invitations from"), "nobody is asked yet: nothing to choose"); guest("beka"); a.do('click "Invitations from" combobox', "wait 300"); a.shot(f"from-{who}"); a.do(f'click "{who}@example.org" menuitem', "wait 300")
        if who == "a.first": # the program ends in the middle of it: the form comes back with the address
            time.sleep(2); a.kill(); app[0] = a = App("one", size="1300x1200"); becomes(lambda: seen("Invitations from"), "the form is back", 20); time.sleep(2)  # what comes back by itself does not take a press at once
        button("Send invitations"); hears(beka, title, ["Invitation"], f"from {who}"); check(beka.emails()[-1]["from"][0]["email"] == f"{who}@example.org", "his letter comes from there", beka.emails()[-1]["from"]); check(organiser(beka, title) == organiser(s, title) == [f"{who}@example.org"], "it asks here and there", (organiser(beka, title), organiser(s, title)))
        check([len(events(x, title)) for x in (ana, dato)] == [x is s for x in (ana, dato)], "in the calendar of that account and no other"); check(people(s, title) == {f"{who}@example.org": "accepted", "beka@example.org": "needs-action"}, "nobody stands there twice", people(s, title))
        e = events(beka, title)[0]; k = key_of(beka, title, "beka"); beka.ask("CalendarEvent/set", update={e["id"]: {f"participants/{k}/participationStatus": "accepted"}}, sendSchedulingMessages=True); same(lambda: people(s, title).get("beka@example.org"), "accepted", "his answer finds the event", 20); knows(title, "beka", 1)
        letter = until(lambda: next((x for x in s.emails() if title in x["subject"] and x["from"][0]["email"] == "beka@example.org"), None), 20); a.do("cmd go-inbox", "wait 300"); name = letter["from"][0].get("name") or "beka@example.org"
        if becomes(lambda: seen(f'{name}, {letter["subject"][:20]}'), "his letter is here", 20): a.do(f'click "{name}, {letter["subject"][:20]}"', "wait 900"); becomes(lambda: seen("Your calendar has this answer."), "and says that it is in the calendar", 10)
        edit(title); check(seen(f"You, {who}@example.org") and not seen("Invitations from"), "from then on it is told and not chosen"); a.do('click "Starts" text', "key ctrl+a", "type tomorrow 12:00", "wait 300"); button("Save and tell the guests"); hears(beka, title, ["Updated invitation"], "moved"); check(organiser(beka, title) == [f"{who}@example.org"], "from the same address", organiser(beka, title))
        planner(); a.do(f'click "{title}" event', "wait 400", "key delete", "wait 400"); button("Delete and tell the guests"); hears(beka, title, ["Cancelled"], "deleted")

@test("from which address")
def asked_after_it_has_moved():
    """An event without guests goes to the other account and gets a guest in the same form: a move writes to nobody, so nothing is promised; then he is asked from there"""
    a, t = app[0], "Soliloquy"; dato.ask("Calendar/set", update={cal(dato): {"shareWith": None}}); dato_too(); becomes(lambda: len(a.json("calendar")["calendars"]) == 2, "hers and his, and none that is shared", 60); large(f"{t} tomorrow 9:00"); button("Create"); same(lambda: len(events(ana, t)), 1, "it is hers"); first = a.model("none")["accounts"][0]["id"]; cals = a.json("calendar")["calendars"]; hers, his = [next(c["name"] for c in cals if (c["account"] == first) == mine) for mine in (True, False)]
    edit(t); guest("beka"); a.do("scroll 650 600 0 3000", "wait 500", f'click "{hers}" combobox', "wait 400", f'click "{his}" menuitem', "wait 500"); check(seen("The event goes to another account first.") and seen("Save", "button") and not seen("Send invitations", "button"), "it says that he is not asked yet"); a.shot("from-later"); button("Save")
    same(lambda: (len(events(dato, t)), len(events(ana, t))), (1, 0), "it is there", 20); hears(beka, t, [], "the move")
    if any(organiser(dato, t)): return note("1.3.2 names dato by itself")
    edit(t); check(seen("These guests have not been invited yet."), "it is said"); a.do('click "Send invitations" button', "wait 700"); hears(beka, t, ["Invitation"], "asked then"); check(organiser(beka, t) == ["dato@example.org"], "by dato", organiser(beka, t))

@test("beside")
def its_form_comes_back():
    """Killed over the form of an event about a letter: it lies open again, and still asks nobody by itself. The last one, for it starts the program anew"""
    a, t = app[0], "Slipway"; deliver("ana", t, frm="Beka <beka@example.org>", mail_from="beka@example.org", headers={"To": "ana@example.org, big@example.org"})
    a.tell("key esc"); a.do("cmd go-mail", "wait 300", "size 1500 1000 1", "cmd calendar-beside", "wait 400"); becomes(lambda: seen(f"Beka, {t}"), "the letter is here", 30)
    a.do(f'click "Beka, {t}"', "wait 500", "cmd letter-event", "wait 500", 'click "Notes" text', "type bring the oars", "wait 1500"); a.kill(); app[0] = a = App("one", size="1500x1000")
    becomes(lambda: seen("The event you were writing is back. It is not saved yet."), "the form is back", 30); check(seen("These guests have not been invited yet.") and seen("Create", "button"), "nobody is asked by it")
    a.do("wait 1200", 'click "Title" text', "wait 300"); a.shot("beside-back"); button("Create"); same(lambda: len(events(ana, t)), 1, "saved"); check(seen("Previous day", "button"), "the column stands where it stood")
    for who in (beka, big): hears(who, t, [], "after the kill")
    large("Afterwards tomorrow 18:00"); guest("beka"); check(seen("Send invitations", "button") and not seen("Guests are not told of events in a calendar"), "1103: what is new goes into a calendar of our own, not into the one that dato shares"); a.shot("own-calendar"); button("Cancel")

names = sys.argv[1:]
code = kit.run(["begins"] + names if names else [])
if app[0] and app[0].p.poll() is None: app[0].quit()
sys.exit(code)
