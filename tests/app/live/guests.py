"""What guests of a meeting hear, and what the program says where a server does not tell them: at both kinds of Stalwart, through the real form, with the server as the second eye.
RUN=guests.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
args = sys.argv[1:]; sys.argv = sys.argv[:1]
import types, copy, kit
from kit import *
M = types.ModuleType("meet"); M.__file__ = os.path.join(HERE, "meetings.py"); exec(compile(open(M.__file__).read().split("names = [a for a in args")[0], M.__file__, "exec"), M.__dict__)
ana, beka, dato, big, ONE, D_, DAY = M.ana, M.beka, M.dato, M.big, M.ONE, M.wall, 86400
kit.tests.clear()
app, box = {}, {}
start = (int(time.time() + 4 * 3600) // DAY + 3) * DAY + 10 * 3600 - 4 * 3600
def D(k, h=0): return M.wall(start + k * DAY + int(h * 3600))
def new_letters(who, uid, wait=4):
    """What has come to him about it since the last look"""
    if who not in box: box[who] = M.Letters(who)
    time.sleep(wait); return [l for l in box[who].fetch() if l[0] == uid]
def said(ls): return [(l[1], [e.rid for e in l[3]]) for l in ls]
def event(s, uid): return next((e for e in s.ask("CalendarEvent/get", ids=None)["list"] if e.get("uid") == uid), None)
def over(s, uid, k): return ((event(s, uid) or {}).get("recurrenceOverrides") or {}).get(D(k))
def names(ps): return sorted({(p.get("calendarAddress") or "").replace("mailto:", "").split("@")[0] for p in (ps or {}).values()})  # 0.15 names the organiser twice
def put(s, id, patch, quiet=False):
    r = s.ask("CalendarEvent/set", update={id: patch}, sendSchedulingMessages=not quiet); check(not r.get("notUpdated"), "the server takes it", r.get("notUpdated"))
def make(title, *who, rule="", s="ana"):
    """A meeting by the program's own form"""
    out = app[s].do(f'do event-form "new" {start} ' + json.dumps({"title": title, "place": "Hall", "minutes": 60, **({"rrule": rule} if rule else {}), "add": [f"{w}@example.org" for w in who]})).split(" "); uid = out[3]
    becomes(lambda: event(ana, uid), f"{title} is at the server", 20); app[s].quiet(); [new_letters(w, uid, 3 if w == who[0] else 0) for w in who]; return uid
def form(uid, k, scope, **ch):
    """What the form does with the day k: how many hear of it"""
    a = app["ana"]; hears, asked, own = a.do(f'do event-form "{uid}" {start + k * DAY} ' + json.dumps({"scope": scope, **ch})).split(" ")[:3]
    if asked == "1": a.do(f'click "{M.SCOPE[scope]}" button', "wait 60")
    return int(hears)
def here(who, uid): return next((e for e in app[who].json("calendar")["events"] if e["uid"] == uid and not e["recurrence"]), None)
def planner(who, days):
    a = app[who]
    for _ in range(3): a.tell("key esc"); a.tell('click "Leave" button')
    a.do("cmd go-calendar", "wait 300", "key t", "key d", "wait 300", *["key right"] * days, "wait 500")
def seen(who, words, role=""): return app[who].tell(f'expect "{words}" {role}'.strip())[0]
DAILY = "FREQ=DAILY;COUNT=4"

@test("702")
def begins():
    for who in ("ana", "beka"):
        app[who] = a = App(who, size="1300x1200"); a.do('expect "Welcome to Fosta"'); sign_in(a, who); becomes(lambda: seen(who, "Open the inbox"), f"{who} is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500"); until(lambda: a.json("calendar")["calendars"], 20)

@test("702")
def a_link_and_a_zone():
    """Neither Stalwart writes about these alone. The guests hear of them all the same, and it is promised"""
    uid = make("Quay", "beka", "big"); id = event(ana, uid)["id"]
    planner("ana", 3); a = app["ana"]; a.do('click "Quay" event', "wait 400", 'click "Edit" button', "wait 500", 'click "Link" text', "type https://meet.example/quay", "wait 300"); a.shot("link")
    check(seen("ana", "Save and tell the guests", "button"), "it says that they are told"); a.do('click "Save and tell the guests" button', "wait 500")
    for w in ("beka", "big"):
        ls = new_letters(w, uid); check([l[1] for l in ls] == ["REQUEST"], f"one letter to {w}", [M.words(l) for l in ls])
        if w == "beka" and ls: b = app["beka"]; b.tell("key esc"); b.do("cmd go-inbox", "wait 500"); becomes(lambda: b.tell(f'do letter-show "{ls[0][4]}"')[0], "beka has the letter", 15); becomes(lambda: seen("beka", "https://meet.example/quay") or seen("beka", "Join the call"), "and it shows her the link", 10); b.shot("link-letter")  # into her calendar neither server takes it (plain.py)
    a.quiet(); planner("ana", 3); a.do('click "Quay" event', "wait 400", 'click "Edit" button', "wait 500", 'click "My time zone" button', "wait 300", "type Europe/London", "wait 300", "key enter", "wait 400"); a.shot("zone")
    if check(seen("ana", "Save and tell the guests", "button"), "another zone: they are told, too"): a.do('click "Save and tell the guests" button', "wait 500")
    ls = new_letters("beka", uid); check([l[1] for l in ls] == ["REQUEST"], "one letter to beka", [M.words(l) for l in ls]); same(lambda: event(beka, uid).get("timeZone"), "Europe/London", "her calendar has the zone")

@test("702")
def a_link_of_one_day():
    uid = make("Pier", "big", rule=DAILY); id = event(ana, uid)["id"]; planner("ana", 4); a = app["ana"]
    a.do('click "Pier" event', "wait 400", 'click "Edit" button', "wait 500", 'click "Link" text', "type https://meet.example/pier", "wait 300"); check(seen("ana", "Save and tell the guests", "button"), "it says that they are told")
    a.do('click "Save and tell the guests" button', "wait 500", 'click "Only this one" button', "wait 300"); a.quiet(); ls = new_letters("big", uid); check([l[1] for l in ls] == ["REQUEST"] and [e.rid for e in ls[0][3]] == [start + DAY], "one letter, about that day", [M.words(l) for l in ls])
    check("pier" in json.dumps(over(ana, uid, 1)), "the server has it", over(ana, uid, 1))

@test("1108")
def one_guest_answers_for_a_day():
    """Stalwart 0.15 then has nobody but him on that day. Fosta puts the others back, and nobody is written to"""
    uid = make("Reeds", "big", "beka", "dato", rule=DAILY); seq = event(ana, uid).get("sequence", 0)
    M.deliver_reply("big", uid, seq, (start + DAY, 60), start + DAY, 1, "google", "Reeds", "Hall")
    becomes(lambda: over(ana, uid, 1), "the server has the answer", 20)
    if not ONE: becomes(lambda: names((over(ana, uid, 1) or {}).get("participants")) == ["ana", "beka", "big", "dato"], "all of them stand on that day again", 30)
    ls = [new_letters(w, uid, 3 if w == "big" else 0) for w in ("big", "beka", "dato")]; check(not any(ls), "nobody was written to", [[M.words(l) for l in x] for x in ls])
    becomes(lambda: any(e["uid"] == uid and e["recurrence"] and {g["email"].split("@")[0]: g["status"] for g in e["guests"]} == {"ana": 1, "big": 1, "beka": 0, "dato": 0} for e in app["ana"].json("calendar")["events"]), "Fosta shows them, and his yes", 20)
    check(form(uid, 1, 1, by=0, place="Attic") == 1, "that day gets another place: they are told"); app["ana"].quiet()
    for w in ("beka", "dato"): ls = new_letters(w, uid, 4 if w == "beka" else 0); check(ls and ls[-1][3][0].place == "Attic" or any(e.rid == start + DAY and e.place == "Attic" for l in ls for e in l[3]), f"{w} hears of it", [M.words(l) for l in ls])

@test("1105")
def asked_to_one_day_only():
    """He is written to about his day, and about no other"""
    uid = make("Weir", "big", rule=DAILY); form(uid, 1, 1, add=["dato@example.org"]); app["ana"].quiet(); ls = new_letters("dato", uid); check(said(ls) == [("REQUEST", [start + DAY])], "an invitation to that day", [M.words(l) for l in ls])
    form(uid, 0, 0, title="Weir and lock"); app["ana"].quiet(20); ls = new_letters("dato", uid, 6); check(ls and all(e.rid == start + DAY for l in ls for e in l[3] if l[1] == "REQUEST") and ls[-1][3][0].title == "Weir and lock", "all of them get a name: he hears of his day", [M.words(l) for l in ls])
    check(names((over(ana, uid, 1) or {}).get("participants")) == ["ana", "big", "dato"] if not ONE else True, "and is still asked to it", over(ana, uid, 1))

@test("1095")
def nobody_comes_to_a_day_that_goes():
    """The only guest has said no to it. 0.15 tells him that it goes, and 1 does not: the question knows which of them it is"""
    uid = make("Sluice", "big", rule=DAILY); M.deliver_reply("big", uid, event(ana, uid).get("sequence", 0), (start + DAY, 60), start + DAY, 2, "google", "Sluice", "Hall"); becomes(lambda: over(ana, uid, 1), "his no is at the server", 20)
    becomes(lambda: any(e["uid"] == uid and e["recurrence"] and any(g["status"] == 2 for g in e["guests"]) for e in app["ana"].json("calendar")["events"]), "and here", 20); app["ana"].quiet(); time.sleep(1); new_letters("big", uid, 1)
    hears = app["ana"].do(f'do event-drop "{uid}" {start + DAY} 1').split(" ")[0]; app["ana"].do('click "Only this one" button', "wait 200"); app["ana"].quiet(); ls = new_letters("big", uid, 5)
    check((hears == "1") == bool(ls), f"promised is what comes ({hears})", [M.words(l) for l in ls]); check((hears == "1") == (not ONE), "a letter at 0.15, none at 1")

@test("1105")
def the_first_who_is_asked():
    """The first guests that a series has, asked to one day only: they hear of that day, and of no other, and so does the calendar of a guest. The same when that day had another place before"""
    a = app["ana"]
    for title, before in (("Groyne", False), ("Berm", True)):
        uid = make(title, rule=DAILY)
        if before: form(uid, 1, 1, place="Attic"); a.quiet()
        form(uid, 1, 1, add=["beka@example.org"]); a.quiet(20); ls = new_letters("beka", uid, 6); check(said(ls) == [("REQUEST", [start + DAY])] and ls[0][3][0].place == ("Attic" if before else "Hall"), f"{title}: an invitation to that day", [M.words(l) for l in ls])
        has = [e for e in beka.ask("CalendarEvent/get", ids=None)["list"] if e.get("uid") == uid]; check(len(has) == 1 and has[0]["start"] == D(1) and not has[0].get("recurrenceRule"), "her calendar has that day", [e.get("start") for e in has])
        e = event(ana, uid); check(names(e.get("participants")) == ["ana"], "ana stands in the series as before", e.get("participants")); check("beka@" in json.dumps(over(ana, uid, 1)), "and beka on that day")
        form(uid, 2, 1, add=["big@example.org"]); a.quiet(20); ls = new_letters("big", uid, 6); check(said(ls) == [("REQUEST", [start + 2 * DAY])], "the next one, asked to another day", [M.words(l) for l in ls]); check(not new_letters("beka", uid, 0), "beka hears nothing of that")
        form(uid, 1, 1, start=start + DAY + 3600); a.quiet(20); ls = new_letters("beka", uid, 6); check(said(ls) == [("REQUEST", [start + DAY])] and ls[0][3][0].start == start + DAY + 3600, "her day moves", [M.words(l) for l in ls])

@test("deleted")
def a_day_that_was_deleted_stays_deleted():
    """beka deletes one day of ana's series. ana's next version brings it back at both servers, and Fosta takes it out again; a day that has moved is another question"""
    uid = make("Locks", "beka", rule=DAILY); becomes(lambda: event(beka, uid) and here("beka", uid), "beka has it", 20); b = app["beka"]
    b.do(f'do event-says "{uid}" {start} 1'); b.quiet(); time.sleep(2)
    for k in (1, 2): b.do(f'do event-drop "{uid}" {start + k * DAY} 1', 'click "Only this one" button', "wait 300")
    b.quiet(); becomes(lambda: (over(beka, uid, 1) or {}).get("excluded") and (over(beka, uid, 2) or {}).get("excluded"), "both days are out at her server", 20); time.sleep(3); heard = len(ana.emails())
    e = event(ana, uid); put(ana, e["id"], {"locations": {"1": {"@type": "Location", "name": "Attic"}}}); until(lambda: "Attic" in json.dumps(event(beka, uid)), 15)
    becomes(lambda: "Attic" in json.dumps(event(beka, uid)) and (over(beka, uid, 1) or {}).get("excluded") and (over(beka, uid, 2) or {}).get("excluded"), "the place is new, and both days are out again", 30)
    time.sleep(3); check(len(ana.emails()) == heard, "ana hears nothing more of it", [x["subject"] for x in ana.emails()][:3]); check(here("beka", uid)["exdates"] == 2, "Fosta shows it so", here("beka", uid))
    b.quit(); time.sleep(1); b2 = App("beka", size="1300x1200"); app["beka"] = b2; until(lambda: here("beka", uid), 20)
    put(ana, event(ana, uid)["id"], {"title": "Locks and weirs"}); becomes(lambda: "weirs" in json.dumps(event(beka, uid)) and (over(beka, uid, 1) or {}).get("excluded"), "also after a new start", 30)
    b2.tell("cmd undo") if False else None

@test("uninvited")
def guests_whom_nobody_asked():
    """An event with guests from elsewhere: 1.3.2 names an organiser by itself, and still nobody was asked. Fosta says so, tells nobody, and asks nothing before it goes"""
    uid = f"raw-{int(time.time())}"; r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {ana.ask("Calendar/get", ids=None)["list"][0]["id"]: True}, "uid": uid, "title": "Bollard", "start": D(0, 5), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "participants": {"p2": {"@type": "Participant", "calendarAddress": "mailto:big@example.org", "roles": {"attendee": True}, "participationStatus": "needs-action"}}}}, sendSchedulingMessages=False); assert r.get("created"), r
    becomes(lambda: here("ana", uid), "it is here", 20); planner("ana", 3); a = app["ana"]; a.do('click "Bollard" event', "wait 400", 'click "Edit" button', "wait 500"); a.shot("uninvited")
    check(seen("ana", "These guests have not been invited yet."), "it says that nobody has asked them"); a.do('click "Title" text', "key ctrl+a", "type Bollards", "wait 200"); check(seen("ana", "Save", "button") and not seen("ana", "Save and tell"), "a new title: nobody is told"); a.do('click "Save" button', "wait 500"); a.quiet(); check(not new_letters("big", uid), "and nobody was")
    planner("ana", 3); a.do('click "Bollards" event', "wait 400", 'click "Edit" button', "wait 500", 'click "Send invitations" button', "wait 500"); a.quiet(); ls = new_letters("big", uid); check([l[1] for l in ls] == ["REQUEST"], "asked, he gets an invitation", [M.words(l) for l in ls])
    planner("ana", 3); a.do('click "Bollards" event', "wait 400", 'click "Edit" button', "wait 500"); check(not seen("ana", "These guests have not been invited yet."), "and now they are"); a.tell("key esc")

@test("990")
def a_late_answer_on_the_card():
    """big says yes to the old hour after the meeting has moved, and the server counts it: the card in the calendar says so"""
    uid = make("Beacon", "big"); a = app["ana"]; form(uid, 0, 0, start=start + 2 * 3600); a.quiet(); new_letters("big", uid); M.deliver_reply("big", uid, 0 if ONE else 1, (start, 60), None, 1, "google", "Beacon", "Hall")
    becomes(lambda: any(g["email"].startswith("big@") and g["status"] == 1 for g in (here("ana", uid) or {"guests": []})["guests"]), "the server has counted it", 20); planner("ana", 3); a.do('click "Beacon" event', "wait 1500"); a.shot("late")
    becomes(lambda: seen("ana", "big@example.org answered for another time.") or seen("ana", "Big Test answered for another time."), "the card says that it was given for another time", 10)
    for n in range(13): M.deliver_reply("big", f"other-{n}", 0, (start, 60), None, 1, "google", f"Other {n}", "Hall")
    becomes(lambda: sum("Accepted: Other" in x["subject"] for x in ana.emails()) == 13, "thirteen newer answers of his, to other meetings", 30); a.tell("key esc"); a.quiet(); planner("ana", 3); a.do('click "Beacon" event'); becomes(lambda: seen("ana", "big@example.org answered for another time.") or seen("ana", "Big Test answered for another time."), "the card still says it", 20)
    a.tell("key esc"); M.deliver_reply("big", uid, 5, (start + 2 * 3600, 60), None, 1, "google", "Beacon", "Hall"); time.sleep(4); planner("ana", 3); a.do('click "Beacon" event', "wait 1500"); check(not seen("ana", "Big Test answered for another time.") and not seen("ana", "big@example.org answered for another time."), "he says yes to the new one: nothing more"); a.tell("key esc")

@test("reply")
def an_answer_without_a_time():
    """RFC 5546 lets a REPLY leave out when the meeting is. It has a card all the same"""
    uid = make("Jetty", "big"); a = app["ana"]
    now = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()); cal = "\r\n".join(["BEGIN:VCALENDAR", "PRODID:-//x//y//EN", "VERSION:2.0", "METHOD:REPLY", "BEGIN:VEVENT", f"UID:{uid}", f"DTSTAMP:{now}", "SEQUENCE:0" if ONE else "SEQUENCE:1", "ORGANIZER:mailto:ana@example.org", "ATTENDEE;PARTSTAT=ACCEPTED:mailto:big@example.org", "END:VEVENT", "END:VCALENDAR", ""])
    raw = f"From: Big Test <big@example.org>\r\nTo: ana@example.org\r\nSubject: Accepted: Jetty\r\nMessage-ID: <{time.time()}@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: text/calendar; charset=utf-8; method=REPLY\r\n\r\n{cal}"
    up = json.loads(big.http(big.session["uploadUrl"].replace("{accountId}", big.id), raw.encode(), "message/rfc822")); e = big.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {big.box(role="sent")["id"]: True}, "keywords": {"$seen": True}}})["created"]["i"]["id"]
    big.ask("EmailSubmission/set", create={"s": {"identityId": big.ask("Identity/get", ids=None)["list"][0]["id"], "emailId": e, "envelope": {"mailFrom": {"email": "big@example.org"}, "rcptTo": [{"email": "ana@example.org"}]}}})
    becomes(lambda: any("Accepted: Jetty" in x["subject"] for x in ana.emails()), "it has come", 15); a.tell("key esc"); a.do("cmd go-inbox", "wait 800"); becomes(lambda: seen("ana", "Big Test, Accepted: Jetty"), "it is in the list", 20); a.do('click "Big Test, Accepted: Jetty"'); a.do("wait 1500"); a.shot("no-time")
    check(seen("ana", "Your calendar has this answer.") or seen("ana", "Enter the answer", "button"), "it has a card"); check(not seen("ana", "The answer was given for"), "which finds nothing wrong with it")

@test("1094")
def two_single_days():
    """beka is asked to two single days of ana's series. Her own Stalwart keeps one of them (plain.py), so the letter about the other says that it is not in her calendar yet, and her answer adds it"""
    uid = make("Mole", "big", rule=DAILY); form(uid, 1, 1, add=["beka@example.org"]); app["ana"].quiet(20); form(uid, 2, 1, add=["beka@example.org"]); app["ana"].quiet(20); ls = new_letters("beka", uid, 6); check(sorted(e.rid for l in ls for e in l[3]) == [start + DAY, start + 2 * DAY], "a letter about each", [M.words(l) for l in ls])
    b = app["beka"]; mine = lambda: sorted(e["start"] for e in b.json("calendar")["events"] if e["uid"] == uid and not e["cancelled"] and e["recurrence"]); until(mine, 10); time.sleep(3); note(f"her calendar has {len(mine())} of the two"); there = mine()
    new = [l for l in ls if l[3][0].rid not in there]
    check(len(there) == 1 and len(new) == 1, "one of them is there, and one is not", there)
    b.tell("key esc"); b.do("cmd go-inbox", "wait 800"); ok = False
    for l in new:
        day = time.strftime("%B %-d", time.gmtime(l[3][0].rid + 4 * 3600)) if ONE else ""; b.do(f"do letter-show \"{l[4]}\"", "wait 1500"); b.shot("single-day")
        ok = seen("beka", "This day is not in your calendar yet. Your answer adds it."); check(ok, "the card says that this day is not in her calendar"); b.do(f'do letter-says "{l[4]}" 1'); becomes(lambda: mine() == [start + DAY, start + 2 * DAY], "her answer adds it, and the other stays", 20)

@test("answer")
def an_answer_while_others_write():
    """beka says no to one day, maybe to another and yes to all as soon as the letter is there, while another program writes into the same event all the time: each answer stands where it belongs"""
    import threading
    uid = make("Marsh", "beka", "big", rule=DAILY); form(uid, 1, 1, place="Attic"); becomes(lambda: over(beka, uid, 1) and here("beka", uid) and any(e["uid"] == uid and e["recurrence"] for e in app["beka"].json("calendar")["events"]), "she has it, and the changed day", 30); b, on = app["beka"], [True]; id = event(beka, uid)["id"]
    def busy():
        n = 0
        while on[0]:
            time.sleep(.03); n += 1
            try: beka.ask("CalendarEvent/set", update={id: {"description": f"note {n}"}}, sendSchedulingMessages=False)
            except RuntimeError: pass  # two at the very same moment: to one of them Stalwart says that it has no time
        note(f"{n} changes in between")
    t = threading.Thread(target=busy); t.start()
    try:
        for k, st in ((None, 1), (1, 2), (2, 3)): b.do(f'do event-says "{uid}" {start + (k or 0) * DAY} {st}'); b.quiet(30)
    finally: on[0] = False; t.join()
    e = event(beka, uid); has = [M.on_day(e, start + k * DAY, (e.get("recurrenceOverrides") or {}).get(D(k), {}))[4].get("beka") for k in range(4)]; check(not seen("beka", "The server refused this: Patch operation failed."), "nothing is refused"); note(f"her calendar: {has}")
    check(has == [3, 2, 3, 3], "the answers stand where they were given", (has, json.dumps(e)[:900]))

@test("3118")
def what_others_write_stays():
    """dato is asked to one day only and goes off it for a moment, whenever all of them change. Another program writes into that very day all the time: nothing of that is lost, and dato is there"""
    import threading
    uid = make("Spit", "big", rule=DAILY); form(uid, 1, 1, add=["dato@example.org"]); app["ana"].quiet(20); new_letters("dato", uid); id, path, on, last = event(ana, uid)["id"], f"recurrenceOverrides/{D(1)}/description", [True], [""]
    def busy():
        n = 0
        while on[0]:
            time.sleep(.01); n += 1
            try: ok = not ana.ask("CalendarEvent/set", update={id: {path: f"note {n}"}}, sendSchedulingMessages=False).get("notUpdated"); last[0] = f"note {n}" if ok else last[0]
            except RuntimeError: pass
            day = over(ana, uid, 1) or {}
            if day.get("description") != last[0]: lost.append((n, last[0], day.get("description")))
    lost = []; t = threading.Thread(target=busy); t.start()
    try:
        for n in range(4): form(uid, 0, 0, title=f"Spit {n}"); time.sleep(1.5)
        time.sleep(3)
    finally: on[0] = False; t.join()
    app["ana"].quiet(60); e = over(ana, uid, 1); note(f"{len(lost)} of {last[0]} lost in between: {lost[:3]}"); check(len(lost) * 100 <= int(last[0].split()[1]), "no more of the other one is lost than these servers lose by themselves, ifInState or not (plain.py, looked_at_and_written)", lost[:3]); check(e.get("description") == last[0], "nor at the end", (e.get("description"), last[0])); note(f"{last[0]} was the last")
    check("dato@" in json.dumps(e), "dato stands on his day", e); check(event(ana, uid)["title"] == "Spit 3", "and all of them have the last name", event(ana, uid)["title"])

@test("3006")
def written_anew_in_between():
    """dato is asked to one day only, and all of them move: he is taken off the old day first. In that moment another computer writes the day anew, with him: he is taken off once more, and does not come to both"""
    uid = make("Tide", "big", rule=DAILY); form(uid, 2, 1, add=["dato@example.org"]); app["ana"].quiet(20); new_letters("dato", uid); before = event(ana, uid); had = (before["recurrenceOverrides"] or {})[D(2)]
    form(uid, 0, 0, start=start + 3600); becomes(lambda: "dato" not in names((over(ana, uid, 2) or {}).get("participants")) and not any("dato@" in json.dumps(v) for v in (over(ana, uid, 2) or {}).values()), "he is off the old day", 10)
    now = event(ana, uid); check(now["start"] == D(0), "and all of them stand where they were still", now["start"]); put(ana, now["id"], {f"recurrenceOverrides/{D(2)}": {**had, "locations": {"1": {"@type": "Location", "name": "Attic"}}}}); app["ana"].quiet(30); ls = new_letters("dato", uid, 8)
    k = M.known([l for l in box["dato"].by[uid]])[0]; check([x[0] for x in k.view()] == [start + 2 * DAY + 3600], "from his letters he knows the new hour, and only that", ([M.words(l) for l in ls], k.view()))
code = kit.run(["begins"] + [a for a in args if a != "begins"] if args else [])
for a in app.values(): a.quit()
sys.exit(code)
