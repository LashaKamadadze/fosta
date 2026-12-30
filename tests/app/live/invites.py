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

@test("491")
def several_addresses():
    """A second address of the account, and a second account: the organiser is the address of the account that the calendar belongs to"""
    def admin(path, body, method):
        r = urllib.request.Request(URL + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"}); return json.loads(urllib.request.urlopen(r).read())
    if ONE:
        ask = lambda what, **args: admin("/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[what, args, "0"]]}, "POST")["methodResponses"][0][1]
        who = next(x for x in ask("x:Account/get", ids=None)["list"] if x["name"] == "ana"); ask("x:Account/set", update={who["id"]: {"aliases": {"0": {"name": "a.first", "domainId": who["domainId"]}}}})
    else: admin("/api/principal/ana", [{"action": "addItem", "field": "emails", "value": "a.first@example.org"}], "PATCH")
    if not any(i["email"].startswith("a.first") for i in ana.ask("Identity/get", ids=None)["list"]): ana.ask("Identity/set", create={"x": {"name": "Ana First", "email": "a.first@example.org"}})
    a = app[0]; a.do("cmd refresh"); becomes(lambda: any(i["email"].startswith("a.first") for x in a.model("none")["accounts"] for i in x["identities"]), "the second address is known here", 60)
    large("Aliased tomorrow 10:00"); guest("beka"); button("Send invitations"); hears(beka, "Aliased", ["Invitation"], "two addresses"); check(organiser(beka, "Aliased") == ["ana@example.org"], "from the address of the account", organiser(beka, "Aliased"))
    dato_too()
    until(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) > 1, 20); his = [c["name"] for c in a.json("calendar")["calendars"] if c["account"] == a.model("none")["accounts"][-1]["id"]][0]
    large("Datos turn tomorrow 11:00"); guest("beka"); a.do('click "Mariam"' if False else f'click "{[c["name"] for c in a.json("calendar")["calendars"] if c["name"] != his][0]}" combobox', "wait 300") if a.tell(f'expect "{[c["name"] for c in a.json("calendar")["calendars"] if c["name"] != his][0]}" combobox')[0] else a.tell("print"); a.tell(f'click "{his}"'); a.do("wait 300"); a.shot("invite-calendar"); button("Send invitations")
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
        large("In his tomorrow 13:00"); guest("beka"); mine = next(c["name"] for c in a.json("calendar")["calendars"] if c["default"] and c["account"] in own); a.tell(f'click "{mine}" combobox') if a.tell(f'expect "{mine}" combobox')[0] else a.tell(f'click "{mine}"'); a.do("wait 300"); a.tell(f'click "{his[0]}"'); a.do("wait 400"); a.shot("invite-shared")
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
    a.do("cmd go-calendar", "key w", "wait 200", "key pgup", "wait 500", 'click "Gone by" event', "wait 400", "key delete", "wait 500"); check(not seen("Delete “Gone by”?"), "no question"); same(lambda: len(events(ana, "Gone by")), 0, "deleted"); hears(beka, "Gone by", [], "one that is over")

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

names = sys.argv[1:]
code = kit.run(["begins"] + names if names else [])
if app[0] and app[0].p.poll() is None: app[0].quit()
sys.exit(code)
