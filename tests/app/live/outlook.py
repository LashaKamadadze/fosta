"""Invitations as Outlook, Exchange and Google Calendar write them, from people outside, handed in by SMTP. What the letter says, what lands in the calendar, and whether
our answer is one that those programs count: by [MS-OXCICAL] 2.1.3.1.1.1 and [MS-STANOICAL] 2.2.168 to 2.2.170 (what Outlook takes for an answer), RFC 5546 3.2.3 and RFC 6047.
The letters are our own, of the shape that those documents and public bug reports show. RUN=outlook.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import datetime, email, email.policy, kit
from kit import *
os.environ["LC_ALL"] = "C.UTF-8"  # 14:00, not 2:00 PM, whatever this computer is set to

ana = Server("ana")
app = [None]
UTC = datetime.timezone.utc
BASE = datetime.datetime.now(UTC).replace(hour=0, minute=0, second=0, microsecond=0, tzinfo=None) + datetime.timedelta(days=6)
def day(n=0, h=0, m=0): return BASE + datetime.timedelta(days=n, hours=h, minutes=m)
def local(t): return t.strftime("%Y%m%dT%H%M%S")
def utc(t): return local(t) + "Z"
now = [0]
def dtstamp():  # each letter is later than the one before
    now[0] += 1; return utc(datetime.datetime.now(UTC).replace(tzinfo=None) - datetime.timedelta(hours=2) + datetime.timedelta(minutes=now[0]))
def fold(lines, by=" "):  # as Exchange does: by octets, also in the middle of a letter
    out = b""
    for l in lines:
        b = l.encode()
        while len(b) > 75: out += b[:75] + b"\r\n"; b = by.encode() + b[75:]
        out += b + b"\r\n"
    return out

# ── Outlook and Exchange ────────────────────────────────────────
PETRA, ANA = "petra@example.net", "ana@example.org"
ZONES = {"Georgian Standard Time": ("+0400", None), "W. Europe Standard Time": ("+0100", "+0200")}
def zone(name):
    std, dst = ZONES[name]
    if not dst: return ["BEGIN:VTIMEZONE", f"TZID:{name}", "BEGIN:STANDARD", "DTSTART:16010101T000000", f"TZOFFSETFROM:{std}", f"TZOFFSETTO:{std}", "END:STANDARD", "END:VTIMEZONE"]
    return ["BEGIN:VTIMEZONE", f"TZID:{name}", "BEGIN:STANDARD", "DTSTART:16010101T030000", f"TZOFFSETFROM:{dst}", f"TZOFFSETTO:{std}", "RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=-1SU;BYMONTH=10", "END:STANDARD",
            "BEGIN:DAYLIGHT", "DTSTART:16010101T020000", f"TZOFFSETFROM:{std}", f"TZOFFSETTO:{dst}", "RRULE:FREQ=YEARLY;INTERVAL=1;BYDAY=-1SU;BYMONTH=3", "END:DAYLIGHT", "END:VTIMEZONE"]
def ms_uid(n, date="00000000"): return "040000008200E00074C5B7101A82E008" + date + "00F0C1D2E3F4DC01000000000000000010000000" + f"{n:032X}"
TEAMS = "https://teams.microsoft.com/l/meetup-join/19%3ameeting_TmFtZQ%40thread.v2/0?context=%7b%22Tid%22%3a%22a%22%7d"
def outlook(method, uid, title, start, end, seq=0, rid=None, rule=None, z="Georgian Standard Time", who=(("Ana Test", ANA),), organiser=("Petra Wyss", PETRA), allday=False, more=(), part=None, comment=None, name="Meeting room 2"):
    ask = method == "REQUEST"
    lines = ["BEGIN:VCALENDAR", f"METHOD:{method}", "PRODID:Microsoft Exchange Server 2010", "VERSION:2.0", *zone(z), "BEGIN:VEVENT"]
    if organiser: lines.append(f"ORGANIZER;CN={organiser[0]}:mailto:{organiser[1]}")
    for n, a in who: lines.append(f'ATTENDEE;ROLE=REQ-PARTICIPANT;PARTSTAT=NEEDS-ACTION;RSVP=TRUE;CN={n}:mailto:{a}' if not part else f"ATTENDEE;PARTSTAT={part};CN={n}:mailto:{a}")
    if comment: lines.append("COMMENT;LANGUAGE=en-US:" + comment)
    elif ask: lines.append("DESCRIPTION;LANGUAGE=en-US:Fahrpläne und Preise. გთხოვთ\\, მოიტანოთ ნიმუშები.\\n\\n" + "_" * 80 + "\\nMicrosoft Teams meeting\\nJoin: " + TEAMS + "\\n")
    if rule: lines.append("RRULE:" + rule)
    lines += [f"UID:{uid}", f"SUMMARY;LANGUAGE=en-US:{title}", f"DTSTART;TZID={z}:{local(start)}", f"DTEND;TZID={z}:{local(end)}"]
    if rid: lines.append(f"RECURRENCE-ID;TZID={z}:{local(rid)}")
    lines += ["CLASS:PUBLIC", "PRIORITY:5", f"DTSTAMP:{dtstamp()}", "TRANSP:OPAQUE", "STATUS:" + ("CANCELLED" if method == "CANCEL" else "CONFIRMED"), f"SEQUENCE:{seq}", f"LOCATION;LANGUAGE=en-US:{name}",
              "X-MICROSOFT-CDO-APPT-SEQUENCE:0", "X-MICROSOFT-CDO-OWNERAPPTID:2123456789", "X-MICROSOFT-CDO-BUSYSTATUS:" + ("FREE" if method == "CANCEL" else "TENTATIVE"), "X-MICROSOFT-CDO-INTENDEDSTATUS:BUSY",
              f"X-MICROSOFT-CDO-ALLDAYEVENT:{'TRUE' if allday else 'FALSE'}", "X-MICROSOFT-CDO-IMPORTANCE:1", "X-MICROSOFT-CDO-INSTTYPE:0", "X-MICROSOFT-DONOTFORWARDMEETING:FALSE", "X-MICROSOFT-DISALLOW-COUNTER:FALSE", *more]
    if ask: lines += ["BEGIN:VALARM", "DESCRIPTION:REMINDER", "TRIGGER;RELATED=START:-PT15M", "ACTION:DISPLAY", "END:VALARM"]
    return fold(lines + ["END:VEVENT", "END:VCALENDAR"], "\t" if ask else " ")
def b64(b): return b"\r\n".join(base64.b64encode(b)[i:i + 76] for i in range(0, len(base64.b64encode(b)), 76)) + b"\r\n"
def head(to, frm, subject, extra=""):
    letters[0] += 1
    return f"From: {frm}\r\nTo: {to}\r\nSubject: {subject}\r\nMessage-ID: <x{letters[0]}.{os.getpid()}@out.example>\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\n{extra}MIME-Version: 1.0\r\n".encode()
def by_outlook(subject, method, cal, frm="Petra Wyss <petra@example.net>", html=True):
    raw = head("Ana Test <ana@example.org>", frm, subject, "Thread-Topic: x\r\nX-MS-Has-Attach:\r\nContent-Language: en-US\r\n") + b'Content-Type: multipart/alternative;\r\n\tboundary="_000_AM0PR0402_"\r\n\r\n'
    raw += b'--_000_AM0PR0402_\r\nContent-Type: text/plain; charset="iso-8859-1"\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\nFahrpl=E4ne und Preise.\r\n\r\n'
    raw += b'--_000_AM0PR0402_\r\nContent-Type: text/html; charset="iso-8859-1"\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n<html><body><p>Fahrpl=E4ne und Preise.</p></body></html>\r\n\r\n'
    raw += f'--_000_AM0PR0402_\r\nContent-Type: text/calendar; charset="utf-8"; method={method}\r\nContent-Transfer-Encoding: base64\r\n\r\n'.encode() + b64(cal) + b"\r\n--_000_AM0PR0402_--\r\n"
    deliver("ana", subject, raw=raw, mail_from=re.search(r"<(.*)>", frm)[1])

# ── Google Calendar ─────────────────────────────────────────────
GIO = "gio@example.net"
def google(method, uid, title, start, end, seq=0, rid=None, rule=None, who=(("ana@example.org", ANA),), organiser=("Gio Lomidze", GIO), allday=False, part="NEEDS-ACTION", tz="Asia/Tbilisi", more=()):
    if allday: when = [f"DTSTART;VALUE=DATE:{start:%Y%m%d}", f"DTEND;VALUE=DATE:{end:%Y%m%d}"]
    elif rule or rid: when = [f"DTSTART;TZID={tz}:{local(start)}", f"DTEND;TZID={tz}:{local(end)}"]
    else: when = [f"DTSTART:{utc(start - datetime.timedelta(hours=4))}", f"DTEND:{utc(end - datetime.timedelta(hours=4))}"]
    lines = ["BEGIN:VCALENDAR", "PRODID:-//Google Inc//Google Calendar 70.9054//EN", "VERSION:2.0", "CALSCALE:GREGORIAN", f"METHOD:{method}"]
    if rule or rid: lines += ["BEGIN:VTIMEZONE", f"TZID:{tz}", f"X-LIC-LOCATION:{tz}", "BEGIN:STANDARD", "TZOFFSETFROM:+0400", "TZOFFSETTO:+0400", "TZNAME:GMT+4", "DTSTART:19700101T000000", "END:STANDARD", "END:VTIMEZONE"]
    lines += ["BEGIN:VEVENT", *when, *([f"RRULE:{rule}"] if rule else []), f"DTSTAMP:{dtstamp()}", f"ORGANIZER;CN={organiser[0]}:mailto:{organiser[1]}", f"UID:{uid}"]
    if method in ("REQUEST", "CANCEL"): lines.append(f"ATTENDEE;CUTYPE=INDIVIDUAL;ROLE=REQ-PARTICIPANT;PARTSTAT=ACCEPTED;RSVP=TRUE;CN={organiser[0]};X-NUM-GUESTS=0:mailto:{organiser[1]}")
    for n, a in who: lines.append(f"ATTENDEE;CUTYPE=INDIVIDUAL;ROLE=REQ-PARTICIPANT;PARTSTAT={part}{';RSVP=TRUE' if part == 'NEEDS-ACTION' else ''};CN={n};X-NUM-GUESTS=0:mailto:{a}")
    if rid: lines.append(f"RECURRENCE-ID;TZID={tz}:{local(rid)}")
    lines += ["X-GOOGLE-CONFERENCE:https://meet.google.com/abc-defg-hij", "X-MICROSOFT-CDO-OWNERAPPTID:-1234567890", f"CREATED:{dtstamp()}", "DESCRIPTION:Bring the plans\\, please", f"LAST-MODIFIED:{dtstamp()}", "LOCATION:Rustaveli 1\\, Tbilisi",
              f"SEQUENCE:{seq}", "STATUS:" + ("CANCELLED" if method == "CANCEL" else "CONFIRMED"), f"SUMMARY:{title}", "TRANSP:OPAQUE", *more, "END:VEVENT", "END:VCALENDAR"]
    return fold(lines)
def by_google(subject, method, cal, frm="Gio Lomidze <gio@example.net>"):
    raw = head("ana@example.org", frm, subject, "Sender: Google Calendar <calendar-notification@google.com>\r\nAuto-Submitted: auto-generated\r\n") + b'Content-Type: multipart/mixed; boundary="0000mixed"\r\n\r\n--0000mixed\r\nContent-Type: multipart/alternative; boundary="0000alt"\r\n\r\n'
    raw += b'--0000alt\r\nContent-Type: text/plain; charset="UTF-8"; format=flowed; delsp=yes\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(b"You have been invited.\n") + b'--0000alt\r\nContent-Type: text/html; charset="UTF-8"\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n<p>You have been invited.</p>\r\n'
    raw += f'--0000alt\r\nContent-Type: text/calendar; charset="UTF-8"; method={method}\r\nContent-Transfer-Encoding: 7bit\r\n\r\n'.encode() + cal + b'\r\n--0000alt--\r\n--0000mixed\r\nContent-Type: application/ics; name="invite.ics"\r\nContent-Disposition: attachment; filename="invite.ics"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(cal) + b"--0000mixed--\r\n"
    deliver("ana", subject, raw=raw, mail_from=re.search(r"<(.*)>", frm)[1])

# ── The program ─────────────────────────────────────────────────
def seen(name, role=""): return app[0].tell(f'expect "{name}" {role}'.strip())[0]
def look(subject, who):
    a = app[0]; a.tell("key esc"); a.do("cmd go-mail", "cmd go-inbox", "wait 300"); becomes(lambda: a.email(subject), f"{subject}: the letter is here", 30); a.do(f'click "{who}, {subject}"', "wait 900")
    until(lambda: seen("Show in the calendar", "button"), 3)  # the card comes when the box has read the file, which is later on a busy machine; not every letter has one
def here(uid, rid=0): return [e for e in app[0].json("calendar")["events"] if e["uid"].upper() == uid.upper() and (not rid or e["recurrence"] == rid)]
def epoch(t, off=4): return int((t - datetime.datetime(1970, 1, 1)).total_seconds()) - off * 3600
def shown(t): return f"{t:%H:%M}"
def reply(subject):
    """The last answer with this subject, as it left"""
    e = until(lambda: next((x for x in reversed(ana.emails()) if x["subject"] == subject and x["from"][0]["email"] == ANA), None), 20)
    return ana.blob(e["blobId"]) if check(e, f"it has gone out: {subject}") else None
def unfolded(b): return re.sub(r"\r\n[ \t]", "", b.decode()).split("\r\n")
def counts(raw, uid, status, organiser, seq=0, rid=None, comment=None):
    """Would Outlook and Google count it? What Outlook does not take: a part that is called an attachment; more than one event, or not exactly one ATTENDEE with its PARTSTAT"""
    if not raw: return
    m = email.message_from_bytes(raw, policy=email.policy.default); parts = [p for p in m.walk() if p.get_content_type() == "text/calendar"]
    if not check(len(parts) == 1, "one calendar part", [p.get_content_type() for p in m.walk()]): return
    p = parts[0]; text = p.get_payload(decode=True); lines = unfolded(text); of = lambda n: [l for l in lines if re.match(n + "[;:]", l)]
    check((p.get_content_disposition() or "") != "attachment", "Outlook reads it as an answer, not as a file", p["Content-Disposition"])
    check(m.get_content_type() == "multipart/alternative" and [x.get_content_type() for x in m.iter_parts()] == ["text/plain", "text/calendar"], "the calendar beside its words, as an alternative", [x.get_content_type() for x in m.walk()])
    check(str(p.get_param("method")).upper() == "REPLY" and of("METHOD") == ["METHOD:REPLY"], "REPLY in the head and in the text", (p["Content-Type"], of("METHOD"))); check(str(p.get_param("charset")).lower() == "utf-8", "UTF-8, and it says so", p["Content-Type"])
    check(lines.count("BEGIN:VEVENT") == 1, "one event"); a = of("ATTENDEE"); check(len(a) == 1 and len(re.findall("PARTSTAT=", a[0])) == 1 and f"PARTSTAT={status}" in a[0] and a[0].lower().endswith("mailto:" + ANA), f"one guest, who says {status}", a)
    check(len(of("ORGANIZER")) == 1 and of("ORGANIZER")[0].lower().endswith("mailto:" + organiser), "the same organiser", of("ORGANIZER")); check(of("UID") == ["UID:" + uid], "the same UID, letter by letter", of("UID"))
    check((of("SEQUENCE") or ["SEQUENCE:0"]) == [f"SEQUENCE:{seq}"], "of the version that was answered", of("SEQUENCE")); check(len(of("DTSTAMP")) == 1 and re.fullmatch(r"DTSTAMP:\d{8}T\d{6}Z", of("DTSTAMP")[0]), "stamped, in UTC", of("DTSTAMP"))
    got = of("RECURRENCE-ID"); check(not got if rid is None else len(got) == 1 and got[0].endswith((":" + local(rid), ":" + utc(rid - datetime.timedelta(hours=4)))), "for all" if rid is None else "for that day", got)
    check(m["To"] and organiser in str(m["To"]) and ANA in str(m["From"]), "from ana to him", (m["From"], m["To"])); check(all(len(l) <= 75 for l in text.split(b"\r\n")), "its lines are folded")
    if comment: check(of("COMMENT") == ["COMMENT:" + comment], "with her words", of("COMMENT")); check(comment.split("\\")[0] in m.get_body(("plain",)).get_content(), "which stand in the letter as well")

@test("base")
def begins():
    app[0] = a = App("one", size="1300x1200"); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: seen("Open the inbox"), "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500"); until(lambda: a.json("calendar")["calendars"], 20)

def life(name, make, send, who, organiser, uid, first):
    """New, moved, yes; and no"""
    a = app[0]; t, moved = day(first, 15), day(first + 1, 16, 30)
    s = f"{name} plans"; send(s, "REQUEST", make("REQUEST", uid, s, t, t + datetime.timedelta(hours=1))); look(s, who); a.shot(f"{name}-new")
    check(seen(s, "heading") and seen(f"{shown(t)} to 16:00") or seen("Yes", "button"), "the card is there"); check(seen("Join the call", "button"), "with the call"); check(seen("Meeting room 2") or seen("Rustaveli 1, Tbilisi"), "and the place")
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."'); counts(reply(f"Accepted: {s}"), uid, "ACCEPTED", organiser)
    same(lambda: [(e["start"], e["end"] - e["start"], e["my_status"]) for e in here(uid)], [(epoch(t), 3600, 1)], "in the calendar at its time, accepted", 20)
    n = f"{name} plans moved"; send(n, "REQUEST", make("REQUEST", uid, s, moved, moved + datetime.timedelta(minutes=90), seq=1)); look(n, who); a.shot(f"{name}-moved"); check(seen("Your calendar still says") or [e["start"] for e in here(uid)] == [epoch(moved)], "it says that the time is another")
    a.do('click "Maybe" button', "wait 500"); counts(reply(f"Tentative: {s}"), uid, "TENTATIVE", organiser, seq=1); same(lambda: [(e["start"], e["end"] - e["start"], e["my_status"]) for e in here(uid)], [(epoch(moved), 5400, 3)], "moved here as well", 20)
    a.do('click "Answer with a note" button', "wait 200", "type Leider nein, დიდი მადლობა; next time", "wait 100", 'click "No" button', "wait 500"); counts(reply(f"Declined: {s}"), uid, "DECLINED", organiser, seq=1, comment="Leider nein\\, დიდი მადლობა\\; next time"); a.shot(f"{name}-no")
    c = f"{name} plans off"; send(c, "CANCEL", make("CANCEL", uid, s, moved, moved + datetime.timedelta(minutes=90), seq=2)); look(c, who); a.shot(f"{name}-off"); check(seen("Cancelled by the organiser"), "called off, it says"); check(not seen("Yes", "button"), "and there is nothing to answer")
    if seen("Remove from the calendar", "button"): a.do('click "Remove from the calendar" button', "wait 500")
    same(lambda: [e for e in here(uid) if not e["cancelled"]], [], "and it is gone", 20)
@test("life")
def outlook_life(): life("Outlook", outlook, by_outlook, "Petra Wyss", PETRA, ms_uid(1), 0)
@test("life")
def google_life(): life("Google", google, by_google, "Gio Lomidze", GIO, "4k8m2p6r0t4v8x2z6b0d4f8h2j@google.com", 0)

def series(name, make, send, who, organiser, uid, first):
    """A series, one day of it moved, one called off, then all"""
    a = app[0]; t = day(first, 10); hour = datetime.timedelta(hours=1); week = lambda n: t + datetime.timedelta(days=7 * n); s = f"{name} weekly"
    send(s, "REQUEST", make("REQUEST", uid, s, t, t + hour, rule=f"FREQ=WEEKLY;COUNT=4;INTERVAL=1;BYDAY={'MO TU WE TH FR SA SU'.split()[t.weekday()]};WKST=SU")); look(s, who); a.shot(f"{name}-series"); a.do('click "Yes" button', "wait 500"); counts(reply(f"Accepted: {s}"), uid, "ACCEPTED", organiser)
    same(lambda: [(e["start"], bool(e["rrule"])) for e in here(uid)], [(epoch(t), True)], "the series is here", 20)
    n = f"{name} weekly one day"; send(n, "REQUEST", make("REQUEST", uid, s, week(1) + 5 * hour, week(1) + 6 * hour, seq=1, rid=week(1))); look(n, who); a.shot(f"{name}-day"); a.do('click "Yes" button', "wait 500")
    raw = until(lambda: (lambda r: r if r and b"REPLY" in r and any(l.startswith("RECURRENCE-ID") for p in email.message_from_bytes(r).walk() if p.get_content_type() == "text/calendar" for l in unfolded(p.get_payload(decode=True))) else None)(reply(f"Accepted: {s}")), 10, 1); counts(raw, uid, "ACCEPTED", organiser, seq=1, rid=week(1))
    same(lambda: [e["start"] for e in here(uid, epoch(week(1)))], [epoch(week(1) + 5 * hour)], "that day is moved, and only it", 20)
    c = f"{name} weekly day off"; send(c, "CANCEL", make("CANCEL", uid, s, week(2), week(2) + hour, seq=1, rid=week(2))); look(c, who); a.shot(f"{name}-day-off"); check(seen("Cancelled by the organiser"), "one day is called off")
    if seen("Remove from the calendar", "button"): a.do('click "Remove from the calendar" button', "wait 500")
    left = lambda: sorted(o["start"] for o in ana.ask("CalendarEvent/query", filter={"after": local(day(0)).replace("T", "T")}, **{}) and []) if False else sorted([e["exdates"] for e in here(uid) if e["rrule"]])
    same(lambda: [e["exdates"] >= 1 or bool(here(uid, epoch(week(2))) and here(uid, epoch(week(2)))[0]["cancelled"]) for e in here(uid) if e["rrule"]], [True], "and out of the calendar", 20); check([e["start"] for e in here(uid, epoch(week(1)))] == [epoch(week(1) + 5 * hour)], "the moved one stays")
    c = f"{name} weekly all off"; send(c, "CANCEL", make("CANCEL", uid, s, t, t + hour, seq=2)); look(c, who); check(seen("Cancelled by the organiser"), "all are called off")
    if seen("Remove from the calendar", "button"): a.do('click "Remove from the calendar" button', "wait 500")
    same(lambda: [e for e in here(uid) if not e["cancelled"]], [], "and all are gone", 20)
@test("series")
def outlook_series(): series("Outlook", outlook, by_outlook, "Petra Wyss", PETRA, ms_uid(2), 1)
@test("series")
def google_series(): series("Google", google, by_google, "Gio Lomidze", GIO, "7d2f9a1c3e5b8d0f6a4c2e1b9d@google.com", 1)

def mine(title, uid, t, *guests):
    """A meeting that ana has asked them to"""
    p = {"o": {"@type": "Participant", "calendarAddress": f"mailto:{ANA}", "roles": {"owner": True, "attendee": True}, "participationStatus": "accepted"}, **{f"g{i}": {"@type": "Participant", "calendarAddress": f"mailto:{g}", "roles": {"attendee": True}, "participationStatus": "needs-action"} for i, g in enumerate(guests)}}
    r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {ana.ask("Calendar/get", ids=None)["list"][0]["id"]: True}, "title": title, "uid": uid, "start": t.strftime("%Y-%m-%dT%H:%M:%S"), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "organizerCalendarAddress": f"mailto:{ANA}", "participants": p}}, sendSchedulingMessages=False); assert r.get("created"), r
    becomes(lambda: here(uid), f"{title} is here", 30)

@test("counter")
def another_time_is_proposed():
    """COUNTER: the time in the letter is a wish. Nobody may take it for the time of the meeting"""
    a = app[0]; t = day(3, 11); hour = datetime.timedelta(hours=1)
    for name, make, send, who, him, uid in (("Outlook", outlook, by_outlook, "Petra Wyss", PETRA, "counter-1"), ("Google", google, by_google, "Gio Lomidze", GIO, "counter-2")):
        title = f"{name} counter"; mine(title, uid, t, him); s = f"New Time Proposed: {title}"
        more = [f"X-MS-OLK-ORIGINALSTART;TZID=Georgian Standard Time:{local(t)}", f"X-MS-OLK-ORIGINALEND;TZID=Georgian Standard Time:{local(t + hour)}"] if name == "Outlook" else []
        send(s, "COUNTER", make("COUNTER", uid, s if name == "Outlook" else title, t + 3 * hour, t + 4 * hour, organiser=("Ana Test", ANA), who=((who, him),), part="TENTATIVE", more=more)); look(s, who); a.shot(f"{name}-counter")
        check(seen(f"{who} proposes this instead. Your calendar says: "), "it says that it is a proposal, and what holds"); check(not seen("Yes", "button"), "nothing to answer with yes or no"); check([e["start"] for e in here(uid)] == [epoch(t)], "the calendar keeps its time", here(uid))
        a.do('click "Move the event there" button', "wait 500"); a.shot(f"{name}-counter-asks"); check(seen("Tell the guests?"), "taken over: it asks before anybody hears of it"); a.do('click "Put it back" button', "wait 300"); check([e["start"] for e in here(uid)] == [epoch(t)], "put back: nothing has happened")
        a.do('click "Move the event there" button', "wait 500", 'click "Change and tell the guests" button', "wait 500"); same(lambda: [(e["start"], e["end"] - e["start"]) for e in here(uid)], [(epoch(t + 3 * hour), 3600)], "moved to the time that was proposed", 20); becomes(lambda: not seen("Move the event there", "button"), "and there is nothing more to take over")

@test("reply")
def answers_come_in():
    """REPLY of both, with a comment and without: into the calendar, or a button that enters it"""
    a = app[0]; t = day(4, 11); hour = datetime.timedelta(hours=1); n = 0
    for name, make, send, who, him in (("Outlook", outlook, by_outlook, "Petra Wyss", PETRA), ("Google", google, by_google, "Gio Lomidze", GIO)):
        for word, st, says in (("ACCEPTED", 1, "Yes"), ("DECLINED", 2, "No"), ("TENTATIVE", 3, "Maybe")):
            n += 1; title, uid = f"{name} asks {st}", f"reply-{n}"; mine(title, uid, t + n * hour, him); s = f"{word.capitalize()}: {title}"; kw = {"comment": "Ich komme später\\, danke\\n"} if name == "Outlook" and st != 2 else {}
            send(s, "REPLY", make("REPLY", uid, s if name == "Outlook" else title, t + n * hour, t + (n + 1) * hour, organiser=None if name == "Outlook" else ("Ana Test", ANA), who=((who, him),), part=word, **kw)); look(s, who)
            check(seen(says) or seen(who, "button"), "what he says"); a.shot(f"{name}-reply-{st}") if n in (1, 5) else None
            if seen("Enter the answer", "button"): a.do('click "Enter the answer" button', "wait 400")
            same(lambda: [g["status"] for e in here(uid) for g in e["guests"] if g["email"] == him], [st], f"{s}: counted", 20)

@test("list")
def through_a_list():
    """A team is asked, and ana gets it as one of the team; and an invitation that somebody has only passed on. No yes in her name, but she can have it in her calendar"""
    a = app[0]; t = day(5, 9); hour = datetime.timedelta(hours=1)
    for name, make, send, who, uid in (("Outlook", outlook, by_outlook, "Petra Wyss", ms_uid(7)), ("Google", google, by_google, "Gio Lomidze", "list-2@google.com")):
        s = f"{name} team day"; send(s, "REQUEST", make("REQUEST", uid, s, t, t + hour, who=(("Print team", "team@example.net"),))); look(s, who); a.shot(f"{name}-team"); check(seen("Somebody else is invited here, not you."), "it says so"); check(not seen("Yes", "button"), "no answer")
        if check(seen("Add to the calendar", "button"), "but it can be kept"):
            had = len(ana.emails()); a.do('click "Add to the calendar" button', "wait 600"); same(lambda: [e["start"] for e in here(uid)], [epoch(t)], "it is in the calendar", 20); a.quiet(); a.shot(f"{name}-team-in"); check(not seen("Add to the calendar", "button"), "once"); time.sleep(2); check(len(ana.emails()) == had, "nobody is written to")
            a.do("key ctrl+z", "wait 400"); same(lambda: here(uid), [], "Undo takes it out", 20)
            a.do('click "Add to the calendar" button', "wait 600"); same(lambda: len(here(uid)), 1, "in once more", 20); a.quiet()
            n = f"{name} team day later"; send(n, "REQUEST", make("REQUEST", uid, s, t + 3 * hour, t + 4 * hour, seq=1, who=(("Print team", "team@example.net"),))); look(n, who); a.shot(f"{name}-team-moved"); check(seen("Your calendar still says: "), "the team's day is moved: it says what the calendar has")
            a.do('click "Take the letter\'s" button', "wait 500"); same(lambda: [e["start"] for e in here(uid)], [epoch(t + 3 * hour)], "and takes the new time", 20)
            c = f"{name} team day off"; send(c, "CANCEL", make("CANCEL", uid, s, t + 3 * hour, t + 4 * hour, seq=2, who=(("Print team", "team@example.net"),))); look(c, who); a.do('click "Remove from the calendar" button', "wait 500"); same(lambda: here(uid), [], "called off: out of it", 20)
    s = "Passed on"; by_outlook("FW: " + s, "REQUEST", outlook("REQUEST", ms_uid(8), s, t + 6 * hour, t + 7 * hour, who=(("Dato", "dato@example.net"),)), frm="A Friend <friend@example.net>"); look("FW: " + s, "A Friend"); a.shot("passed-on"); check(seen(f"Sent by friend@example.net. The organiser is {PETRA}.") and seen("Add to the calendar", "button"), "a friend has passed it on: whose it is, and it can be kept")

@test("times")
def times():
    """All day, over midnight, over the change of the clock, and no zone at all"""
    a = app[0]; hour = datetime.timedelta(hours=1); d = day(8)
    s = "Outlook all day"; by_outlook(s, "REQUEST", outlook("REQUEST", ms_uid(20), s, d, d + 48 * hour, allday=True)); look(s, "Petra Wyss"); a.shot("allday"); a.do('click "Yes" button', "wait 400"); same(lambda: [(e["all_day"], e["start"], e["end"] - e["start"]) for e in here(ms_uid(20))], [(True, epoch(d, 0), 172800)], "two whole days", 20); counts(reply(f"Accepted: {s}"), ms_uid(20), "ACCEPTED", PETRA)
    s = "Google all day"; by_google(s, "REQUEST", google("REQUEST", "allday@google.com", s, d, d + 24 * hour, allday=True)); look(s, "Gio Lomidze"); a.do('click "Yes" button', "wait 400"); same(lambda: [(e["all_day"], e["start"], e["end"] - e["start"]) for e in here("allday@google.com")], [(True, epoch(d, 0), 86400)], "one whole day", 20)
    s = "Outlook night"; by_outlook(s, "REQUEST", outlook("REQUEST", ms_uid(21), s, d + 23 * hour, d + 26 * hour)); look(s, "Petra Wyss"); a.shot("night"); a.do('click "Yes" button', "wait 400"); same(lambda: [(e["start"], e["end"] - e["start"]) for e in here(ms_uid(21))], [(epoch(d + 23 * hour), 10800)], "over midnight", 20)
    y = BASE.year + (BASE.month > 9); sunday = max(datetime.datetime(y, 10, n) for n in range(25, 32) if datetime.datetime(y, 10, n).weekday() == 6); w = sunday - datetime.timedelta(days=5) + 10 * hour
    s = "Outlook clocks"; by_outlook(s, "REQUEST", outlook("REQUEST", ms_uid(22), s, w, w + hour, z="W. Europe Standard Time", rule="FREQ=WEEKLY;COUNT=2;INTERVAL=1;BYDAY=TU;WKST=SU")); look(s, "Petra Wyss"); a.shot("clocks"); a.do('click "Yes" button', "wait 400"); same(lambda: [e["start"] for e in here(ms_uid(22))], [epoch(w, 2)], "ten o'clock in Berlin, in summer", 20)
    e = ana.ask("CalendarEvent/get", ids=None)["list"]; check([(x.get("timeZone"), x["start"][11:16]) for x in e if x.get("title") == s] == [("Europe/Berlin", "10:00")], "and by the clock of Berlin when it is winter there", [(x.get("timeZone"), x["start"]) for x in e if x.get("title") == s])
    s = "No zone"; cal = outlook("REQUEST", "nozone-1", s, d + 9 * hour, d + 10 * hour).replace(b";TZID=Georgian Standard Time", b""); by_outlook(s, "REQUEST", cal); look(s, "Petra Wyss"); a.shot("nozone"); check(seen("The letter does not say in which time zone. The time is shown as if it were yours."), "without a zone: it says that it is not sure")
    s = "Unknown zone"; cal = outlook("REQUEST", "nozone-2", s, d + 9 * hour, d + 10 * hour); cal = re.sub(rb"BEGIN:VTIMEZONE.*END:VTIMEZONE\r\n", b"", cal, flags=re.S).replace(b"Georgian Standard Time", b"Customized Time Zone"); by_outlook(s, "REQUEST", cal); look(s, "Petra Wyss"); check(seen("The letter names a time zone that nobody here knows: Customized Time Zone. The time is shown as if it were yours."), "nor with a name that nobody knows")
    s = "Tzone"; cal = outlook("REQUEST", "tzone-1", s, d + 9 * hour, d + 10 * hour); cal = re.sub(rb"BEGIN:VTIMEZONE.*END:VTIMEZONE\r\n", b"", cal, flags=re.S).replace(b"Georgian Standard Time", b"tzone://Microsoft/Utc"); by_outlook(s, "REQUEST", cal); look(s, "Petra Wyss"); a.shot("tzone")
    if check(seen("Yes", "button"), "Outlook's tzone://Microsoft/Utc: the card is there"): a.do('click "Yes" button', "wait 400"); same(lambda: [e["start"] for e in here("tzone-1")], [epoch(d + 9 * hour, 0)], "in UTC", 20)

# ── winmail.dat and .msg ────────────────────────────────────────
import outlook_files as of
def winmail(subject, dat, words="When: soon", frm="Petra Wyss <petra@example.net>"):
    raw = head("Ana Test <ana@example.org>, Dato <dato@example.net>", frm, subject) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: text/plain; charset="iso-8859-1"\r\n\r\n' + words.encode("latin-1") + b'\r\n--m\r\nContent-Type: application/ms-tnef; name="winmail.dat"\r\nContent-Disposition: attachment; filename="winmail.dat"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(dat) + b"--m\r\nContent-Type: text/plain; name=beside.txt\r\nContent-Disposition: attachment; filename=beside.txt\r\n\r\nBeside it\r\n--m--\r\n"
    deliver("ana", subject, raw=raw, mail_from=PETRA)
GOID = "040000008200E00074C5B7101A82E008%s3046642B576AC801000000000000000010000000622C639E40D09342B747A16727%02X0000"
RTF = b"{\\rtf1\\ansi\\ansicpg1252\\fromhtml1 {\\fonttbl{\\f0 Arial;}}{\\*\\htmltag19 <html><body>}{\\*\\htmltag64 <p>}Fahrpl\\'e4ne {\\*\\htmltag84 <b>}and prices{\\*\\htmltag92 </b>}{\\*\\htmltag72 </p>}{\\*\\htmltag27 </body></html>}}"
def tnef_meeting(kind, n, title, t, hours=1, seq=0, day="00000000", rule=None, files=(), whole=False):
    import struct
    zone = struct.pack("<iii", -240, 0, -60) + bytes(36)  # Tbilisi, where the clocks never change
    u = lambda x: of.when(x - datetime.timedelta(hours=4)); A, M = of.APPOINTMENT, of.MEETING
    it = {(None, 0x1A): of.text(kind), (None, 0x37): of.text(title), (None, 0x1009): of.data(struct.pack("<IIII", len(RTF) + 12, len(RTF), 0x414C454D, 0) + RTF), (A, 0x820D): u(t), (A, 0x820E): u(t + datetime.timedelta(hours=hours)), (A, 0x8208): of.text("Meeting room 2"),
          (A, 0x8233): of.data(zone), (A, 0x8201): of.number(seq), (A, 0x8205): of.number(2), (A, 0x8223): of.number(1 if rule else 0, 0x0B), (A, 0x8215): of.number(1 if whole else 0, 0x0B), (M, 0x03): of.data(bytes.fromhex(GOID % (day, n))), (M, 0x23): of.data(bytes.fromhex(GOID % ("00000000", n))), (M, 0x1A): of.when(datetime.datetime.now(UTC).replace(tzinfo=None, microsecond=0) + datetime.timedelta(minutes=seq - 60)), "files": list(files)}
    if rule: it[(A, 0x8216)] = of.data(rule)
    return it
def weekly(t, times):  # AppointmentRecurrencePattern
    import struct
    m = lambda x: int((x.replace(hour=0, minute=0) - datetime.datetime(1601, 1, 1)).total_seconds()) // 60; begin = t.hour * 60 + t.minute
    return struct.pack("<HHHHHIIIIIIIIIII", 0x3004, 0x3004, 0x200B, 1, 0, 0, 1, 0, 1 << (t.weekday() + 1) % 7, 0x2022, times, 0, 0, 0, m(t), m(t + datetime.timedelta(days=7 * (times - 1)))) + struct.pack("<IIIIHII", 0x3006, 0x3009, begin, begin + 60, 0, 0, 0)

@test("winmail")
def in_winmail():
    """What only Outlook reads: the meeting, the files and the words in winmail.dat. The card, the answer and the calendar as with any other invitation"""
    a = app[0]; t = day(14, 10); plan = {(None, 0x3707): of.text("Plan für März.txt"), (None, 0x3701): of.data(b"The plan itself\n")}
    uid = GOID % ("00000000", 1); s = "Packed"; winmail(s, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 1, s, t, files=[plan]))); look(s, "Petra Wyss"); becomes(lambda: seen("Yes", "button"), "the meeting is out of winmail.dat, with its card", 15); a.shot("winmail")
    check(seen("Meeting room 2"), "its place"); check(seen("Plan für März.txt") and seen("beside.txt"), "the file that was in it, and the one beside it"); check(not seen("winmail.dat"), "winmail.dat itself is no longer in the way"); check(seen("Fahrpläne and prices"), "and its words, with their look")
    a.do('click "Yes" button', 'expect "Accepted. The organiser will be told."'); counts(reply(f"Accepted: {s}"), uid, "ACCEPTED", PETRA); same(lambda: [(e["start"], e["end"] - e["start"], e["my_status"]) for e in here(uid)], [(epoch(t), 3600, 1)], "in the calendar at its time", 20)
    n = "Packed moved"; winmail(n, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 1, s, t + datetime.timedelta(hours=3), seq=1))); look(n, "Petra Wyss"); becomes(lambda: seen("Your calendar still says") or [e["start"] for e in here(uid)] == [epoch(t + datetime.timedelta(hours=3))], "moved: it says so", 15); a.do('click "Yes" button', "wait 500"); same(lambda: [e["start"] for e in here(uid)], [epoch(t + datetime.timedelta(hours=3))], "and is moved here", 20)
    c = "Packed off"; winmail(c, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Canceled", 1, s, t + datetime.timedelta(hours=3), seq=2))); look(c, "Petra Wyss"); becomes(lambda: seen("Cancelled by the organiser"), "called off", 15); a.do('click "Remove from the calendar" button', "wait 500"); same(lambda: here(uid), [], "and gone", 20)
    s = "Packed files"; it = tnef_meeting("IPM.Note", 9, s, t, files=[plan]); winmail(s, of.tnef({k: v for k, v in it.items() if k == "files" or not k[0]})); look(s, "Petra Wyss"); becomes(lambda: seen("Plan für März.txt"), "only files and words", 15); check(not seen("Yes", "button"), "and no meeting"); a.do("cmd forward", "wait 1500"); a.shot("winmail-forward"); check(seen("Plan für März.txt") and not seen("winmail.dat"), "passed on with the file itself"); a.do("key esc", "wait 500")
    if seen("Discard", "button"): a.do('click "Discard" button', "wait 300")
    # A series, and one day of it called off
    uid = GOID % ("00000000", 2); s = "Packed weekly"; winmail(s, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 2, s, t, rule=weekly(t, 4)))); look(s, "Petra Wyss"); becomes(lambda: seen("Yes", "button"), "a series", 15); a.shot("winmail-series"); a.do('click "Yes" button', "wait 500"); same(lambda: [(e["start"], "COUNT=4" in e["rrule"]) for e in here(uid)], [(epoch(t), True)], "is here with its rule", 20)
    w = t + datetime.timedelta(days=7); c = "Packed day off"; winmail(c, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Canceled", 2, s, w, seq=1, day=f"{w.year:04X}{w.month:02X}{w.day:02X}"))); look(c, "Petra Wyss"); becomes(lambda: seen("Cancelled by the organiser"), "one day is called off", 15); a.do('click "Remove from the calendar" button', "wait 500"); same(lambda: [e["exdates"] for e in here(uid)], [1], "that day and no other", 20)
    # The same, all of the letter being winmail.dat
    s = "Nothing else"; deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: application/ms-tnef; name="winmail.dat"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 3, s, day(15, 0), hours=24, whole=True))), mail_from=PETRA); look(s, "Petra Wyss"); becomes(lambda: seen("Yes", "button"), "the letter is nothing but winmail.dat", 15); a.shot("winmail-alone"); a.do('click "Yes" button', "wait 400"); same(lambda: [(e["all_day"], e["start"]) for e in here(GOID % ("00000000", 3))], [(True, epoch(day(15), 0))], "a whole day", 20)

@test("msg")
def msg_files():
    """A letter that somebody has saved from Outlook as .msg: looked at in a letter, and brought in, as an .eml"""
    a = app[0]; big = bytes(range(256)) * 40; inner = {(None, 0x1A): of.text("IPM.Note"), (None, 0x37): of.text("Inner one"), (None, 0x1000): of.text("Words within"), (None, 0x0C1A): of.text("Dato"), (None, 0x5D01): of.text("dato@example.net")}
    it = {(None, 0x1A): of.text("IPM.Note"), (None, 0x37): of.text("Saved from Outlook: გეგმა"), (None, 0x1000): of.text("The words of the saved one"), (None, 0x0C1A): of.text("Petra Wyss"), (None, 0x0C1E): of.text("SMTP"), (None, 0x0C1F): of.text(PETRA), (None, 0x39): of.when(datetime.datetime(2026, 11, 3, 4, 5, 6)), (None, 0x1035): of.text("<saved.1@example.net>"),
          "files": [{(None, 0x3707): of.text("table.bin"), (None, 0x3701): of.data(big)}, {(None, 0x3001): of.text("Inner one"), "inside": inner}], "people": [{(None, 0x0C15): of.number(1), (None, 0x3001): of.text("Ana Test"), (None, 0x39FE): of.text(ANA)}]}
    raw = of.msg(it); s = "With a msg"; deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nSee it.\r\n--m\r\nContent-Type: application/vnd.ms-outlook; name="saved.msg"\r\nContent-Disposition: attachment; filename="saved.msg"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(raw) + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); a.do('click "saved.msg"', "wait 1200"); a.shot("msg-preview"); becomes(lambda: seen("Saved from Outlook: გეგმა", "heading") and seen("Petra Wyss", "article") and seen("Attachments: table.bin (10 KB), Inner one.eml"), "it is shown as a letter", 15); a.do("key esc", "wait 300")
    def reply_to(what): a.do("cmd reply", "wait 1500"); got = seen(what); a.shot("msg-reply"); a.do("key esc", "wait 500"); seen("Discard", "button") and a.do('click "Discard" button', "wait 300"); return got
    check(not reply_to("Petra Wyss has no key"), "an answer to it: nothing in the file was encrypted, and nothing is said")
    shut = of.msg({(None, 0x1A): of.text("IPM.Note.SMIME"), (None, 0x37): of.text("Sealed"), "files": [{(None, 0x3707): of.text("smime.p7m"), (None, 0x3701): of.data(b"0\x80\x06\x09")}]}); s = "With a sealed msg"
    deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nSee it.\r\n--m\r\nContent-Type: application/octet-stream; name="sealed.msg"\r\nContent-Disposition: attachment; filename="sealed.msg"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(shut) + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); check(reply_to("Petra Wyss has no key"), "but in this one it was, and that is said")
    f = f"{DIR}/saved.msg"; open(f, "wb").write(raw); a.do("cmd go-inbox", "wait 300", f"drop 450 600 {f}", "wait 1500"); a.shot("msg-dropped")
    e = until(lambda: ana.email("Saved from Outlook: გეგმა", full=True), 20)
    if check(e, "dropped on the list it is a letter on the server"):
        check(e["from"][0]["email"] == PETRA and e["to"][0]["email"] == ANA and e["messageId"] == ["saved.1@example.net"], "from her, to ana, by its own name", (e["from"], e["to"], e["messageId"])); check(sorted(x["name"] or "" for x in e["attachments"]) == ["Inner one.eml", "table.bin"], "with its files", [x["name"] for x in e["attachments"]])
        check(ana.blob(next(x["blobId"] for x in e["attachments"] if x["name"] == "table.bin")) == big, "to the byte")
    a.do(f"drop 450 600 {f}", "wait 1500"); time.sleep(2); check(len(ana.emails("Saved from Outlook: გეგმა")) == 1, "once more it is not there twice")
    f = f"{DIR}/broken.msg"; open(f, "wb").write(raw[:600]); had = len(ana.emails()); a.do(f"drop 450 600 {f}", "wait 1500"); a.shot("msg-broken"); time.sleep(1); check(len(ana.emails()) == had, "a broken one is not sent to the server"); check(seen("This file could not be read."), "and that is said")

@test("ways")
def ways_it_comes():
    """Only a file; METHOD in one place only; the secretary; nobody's name; winmail.dat"""
    a = app[0]; hour = datetime.timedelta(hours=1); t = day(10, 9)
    s = "Only a file"; cal = outlook("REQUEST", ms_uid(30), s, t, t + hour); deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nSee the file.\r\n--m\r\nContent-Type: application/octet-stream; name="meeting.ics"\r\nContent-Disposition: attachment; filename="meeting.ics"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(cal) + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); a.shot("only-file"); check(seen("Yes", "button"), "an .ics file without a kind is an invitation, too"); a.do('click "Yes" button', "wait 400"); counts(reply(f"Accepted: {s}"), ms_uid(30), "ACCEPTED", PETRA)
    s = "Alone"; deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: text/calendar; charset=utf-8; method=REQUEST\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n' + __import__("quopri").encodestring(outlook("REQUEST", ms_uid(31), s, t + hour, t + 2 * hour)), mail_from=PETRA); look(s, "Petra Wyss"); a.shot("alone"); check(seen("Yes", "button"), "the letter is nothing but the invitation")
    s = "Head only"; mark = b"METHOD:CANCEL\r\n"; cal = outlook("CANCEL", ms_uid(30), "Only a file", t, t + hour, seq=1).replace(mark, b"").replace(b"STATUS:CANCELLED\r\n", b""); by_outlook(s, "CANCEL", cal); look(s, "Petra Wyss"); a.shot("head-only"); check(seen("Cancelled by the organiser") and not seen("Yes", "button"), "METHOD only in the head of the part: it is a cancellation all the same")
    s = "Boss"; by_outlook(s, "REQUEST", outlook("REQUEST", ms_uid(32), s, t + 2 * hour, t + 3 * hour).replace(b"ORGANIZER;CN=Petra Wyss", b'ORGANIZER;CN=Petra Wyss;SENT-BY="mailto:secretary@example.net"'), frm="Secretary <secretary@example.net>"); look(s, "Secretary"); a.shot("secretary"); check(seen(f"Sent by secretary@example.net. The organiser is {PETRA}."), "it says who has written for whom"); a.do('click "Yes" button', "wait 400"); counts(reply(f"Accepted: {s}"), ms_uid(32), "ACCEPTED", PETRA)
    s = "Broken"; winmail(s, b"\x78\x9f\x3e\x22\x01\x00"); look(s, "Petra Wyss"); a.shot("winmail-broken"); check(seen("winmail.dat"), "the file is there to be seen"); check(seen("The file winmail.dat could not be read."), "and it is said that a meeting may be in it")

# ── What one answer says, and to whom ───────────────────────────
MAL = "mal@example.net"
def events_of(cal): return re.findall(rb"BEGIN:VEVENT\r\n.*?END:VEVENT\r\n", cal, re.S)
def together(*cals):  # the events of all in one file
    end = b"END:VCALENDAR\r\n"; return cals[0].replace(end, b"".join(e for c in cals[1:] for e in events_of(c)) + end)
def told(who, title): return sorted(x["subject"] for x in ana.emails() if title in x["subject"] and x["from"][0]["email"] == ANA and any(t["email"] == who for t in x["to"]))
def days_told(who, title, sender=None):  # for which day each of them speaks: its time as Tbilisi has it, or "all"
    out = []
    for server, address in (((ana, ANA),) if not sender else (sender,)):
        for x in server.emails():
            if title not in x["subject"] or x["from"][0]["email"] != address or not any(t["email"] == who for t in x["to"]): continue
            lines = [l for p in email.message_from_bytes(server.blob(x["blobId"])).walk() if p.get_content_type() == "text/calendar" for l in unfolded(p.get_payload(decode=True))]
            at = next((l for l in lines if l.startswith("RECURRENCE-ID")), None)
            out.append((x["subject"].split(":")[0], "all" if not at else at.split(":")[-1] if not at.endswith("Z") else local(datetime.datetime.strptime(at.split(":")[-1], "%Y%m%dT%H%M%SZ") + datetime.timedelta(hours=4))))
    return sorted(out)
def held(uid):  # what the server has of ana for each day. One kind writes the whole list of a day, the other only what is not as in the series
    out = []
    for e in ana.ask("CalendarEvent/get", ids=None)["list"]:
        for d in e.get("recurrenceOverrides", {}).values() if e["uid"].upper() == uid else ():
            who = json.loads(json.dumps(d.get("participants", e.get("participants", {}))))
            for path, v in d.items():
                at = path.split("/")
                if at[0] == "participants" and len(at) == 2: who[at[1]] = v
                elif at[0] == "participants" and len(at) == 3: who[at[1]][at[2]] = v
            out += [p.get("participationStatus") for p in who.values() if p["calendarAddress"].endswith(ANA)]
    return sorted(str(x) for x in out)
def several_days(n, note):
    a = app[0]; hour = datetime.timedelta(hours=1); t = day(16, 10); week = lambda k: t + datetime.timedelta(days=7 * k)
    s = f"Two masters{note}"; uid = ms_uid(40 + n)
    by_outlook(s, "REQUEST", together(outlook("REQUEST", uid, s, week(1) + hour, week(1) + 2 * hour, rid=week(1)), outlook("REQUEST", uid, s + " of another", week(2) + hour, week(2) + 2 * hour, rid=week(2), organiser=("Mallory", MAL))))
    look(s, "Petra Wyss"); a.shot(f"masters{note}"); check(seen("There is more in the file of this letter than is shown here."), "a day of another organiser: it is said that there is more"); check(not seen("This letter also changes"), "and it is none of hers")
    a.do('click "Yes" button', "wait 1500"); same(lambda: told(PETRA, s), [f"Accepted: {s}"], "she hears of it", 20); time.sleep(2); same(lambda: days_told(PETRA, s), [("Accepted", local(week(1)))], "about her day", 2); check(told(MAL, s) == [], "the other organiser hears nothing: nobody has seen his day", told(MAL, s))
    check(note or len(here(uid)) == 1, "and only her day is in the calendar", here(uid))
    s = f"Two days{note}"; uid = ms_uid(41 + n); a.do("cmd go-inbox")
    by_outlook(s, "REQUEST", together(outlook("REQUEST", uid, s, week(1) + hour, week(1) + 2 * hour, rid=week(1)), outlook("REQUEST", uid, s, week(2) + 3 * hour, week(2) + 4 * hour, rid=week(2), name="Cellar"), outlook("REQUEST", uid, s, week(3) + hour, week(3) + 2 * hour, rid=week(3)).replace(b"STATUS:CONFIRMED", b"STATUS:CANCELLED")))
    look(s, "Petra Wyss"); a.shot(f"days{note}"); check(seen("This letter also changes 2 other days") and seen(f"{week(3):%A} {week(3).day} {week(3):%B}, 11:00 to 12:00. Cancelled by the organiser"), "more days of the same: it says so, and that one is off"); check(seen(f"{week(2):%A} {week(2).day} {week(2):%B}, 13:00 to 14:00, Cellar"), "and when and where the other one is"); check(not seen("There is more in the file"), "nothing is left out")
    a.do('click "Yes" button', "wait 1500"); same(lambda: told(PETRA, s), [f"Accepted: {s}"] * 2, "each day that takes place has its answer", 20); time.sleep(2); same(lambda: days_told(PETRA, s), [("Accepted", local(week(1))), ("Accepted", local(week(2)))], "these two, and no other", 2)
    if not note: same(lambda: held(uid), ["accepted"] * 2, "and so it stands on the server", 20); check(not seen("This invitation is no longer in the calendar."), "which had nothing against it")
    if not note:  # the second day gets another time, and then somebody presses Yes again in the first letter
        n2 = f"Two days later{note}"; by_outlook(n2, "REQUEST", outlook("REQUEST", uid, s, week(2) + 5 * hour, week(2) + 6 * hour, seq=1, rid=week(2))); look(n2, "Petra Wyss"); a.do('click "Yes" button', "wait 1500"); had = len(told(PETRA, s)); look(s, "Petra Wyss")
        a.do('click "Yes" button', "wait 300"); a.shot("days-again"); check(seen(f"This was your answer already: {week(1):%A} {week(1).day} {week(1):%B}, 11:00 to 12:00.\\nThe organiser is not told: {week(2):%A} {week(2).day} {week(2):%B}, 13:00 to 14:00.") or seen(f"This was your answer already: {week(1):%A} {week(1).day} {week(1):%B}, 11:00 to 12:00."), "the first letter once more: what became of each day"); time.sleep(3); check(len(told(PETRA, s)) == had, "and nothing goes out", told(PETRA, s))
    s = f"Off and on{note}"; uid = ms_uid(44 + n); by_outlook(s, "REQUEST", together(outlook("REQUEST", uid, s, week(1) + hour, week(1) + 2 * hour, rid=week(1)).replace(b"STATUS:CONFIRMED", b"STATUS:CANCELLED"), outlook("REQUEST", uid, s, week(2) + hour, week(2) + 2 * hour, rid=week(2))))
    look(s, "Petra Wyss"); a.shot(f"off-and-on{note}"); check(seen("Yes", "button") and seen(f"{week(1):%A} {week(1).day} {week(1):%B}, 11:00 to 12:00. Cancelled by the organiser"), "the first day is off, the second is not: that one can be answered"); a.do('click "Yes" button', "wait 1500"); same(lambda: days_told(PETRA, s), [("Accepted", local(week(2)))], "for the day that takes place", 20)
    s = f"Many days{note}"; uid = ms_uid(42 + n)
    by_outlook(s, "REQUEST", together(*[outlook("REQUEST", uid, s, week(k) + hour, week(k) + 2 * hour, rid=week(k)) for k in range(62)])); look(s, "Petra Wyss"); a.shot(f"manydays{note}")
    check(seen("This letter names 61 other days, too many to show them here."), "more than can be shown: it says so"); check(not seen("Yes", "button"), "and nobody can answer for what he does not see")
    s = f"Two files{note}"; uid = ms_uid(43 + n); one, two = (outlook("REQUEST", ms_uid(43 + n + 100 * k), s, t + k * hour, t + (k + 1) * hour) for k in (1, 2)); check(len(one) == len(two), "two files of one length")
    deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n' + b"".join(b'--m\r\nContent-Type: text/calendar; charset=utf-8; method=REQUEST; name="' + f + b'.ics"\r\nContent-Disposition: attachment; filename="' + f + b'.ics"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(c) for f, c in ((b"first", one), (b"second", two))) + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); a.shot(f"two-files{note}"); check(seen("Yes", "button") and seen("second.ics") and not seen("first.ics"), "two meetings in two files: the card has the first, and the second is still to be seen")
@test("organisers")
def two_organisers(): several_days(0, "")

@test("twice")
def answered_twice():
    """Yes, the end, and no: only the last one goes, however the end came. And one that the earlier program has left (older, ordered; with BEFORE=its driver by that itself as well)"""
    hour = datetime.timedelta(hours=1); t = day(17, 10); before = os.environ.get("BEFORE")
    for k, how in enumerate(["quit", "kill", "cut", "early", "older", "ordered"] + ["before"] * bool(before)):  # older, ordered: the driver answers as the program before did, and ends with its outbox written, or only its order
        a = app[0]; s = f"Twice {how}"; uid = ms_uid(60 + k); by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t + k * hour, t + (k + 1) * hour)); look(s, "Petra Wyss")
        a.quiet()
        if how == "before": a.quit(); a = app[0] = App("one", before, size="1300x1200"); look(s, "Petra Wyss")
        if how in ("older", "ordered"): a.do('do older-answers "now"')
        kit.server("stop"); until(lambda: all(x["state"] != 0 for x in a.model("none")["accounts"]), 30); a.do("wait 4000")
        if how == "ordered": a.do('do cut-unsend "ordered"'); a.p.stdin.write(b'click "Yes" button\nwait 1500\n'); a.p.wait(20); check(a.p.returncode == -9, "ordered: the end comes when the order is written", a.p.returncode)
        else: a.do('click "Yes" button', "wait 1500"); check([x["subject"] for x in a.model("none")["outbox"]] == [f"Accepted: {s}"], f"{how}: yes, and it waits", a.model("none")["outbox"])
        if how == "ordered": pass
        elif how in ("cut", "early"):
            a.do('do cut-unsend "after"' if how == "cut" else 'do cut-unsend "before"'); a.p.stdin.write(b'click "No" button\nwait 1500\n'); a.p.wait(20); check(a.p.returncode == -9, f"{how}: the end comes between the two", a.p.returncode)
        else: a.kill() if how == "kill" else a.quit()
        a = app[0] = App("one", size="1300x1200"); a.do("wait 1000")
        last = "Declined" if how != "early" else "Accepted"  # the later one had not been written: the first holds, here and with her
        if how == "ordered": check([x["subject"] for x in a.model("none")["outbox"]] == [f"Accepted: {s}"], "ordered: the yes waits, out of the order alone", a.model("none")["outbox"])
        if how not in ("cut", "early"): a.do(f'click "Petra Wyss, {s}"', "wait 900"); a.shot(f"twice-{how}"); check(seen("Your answer goes out when you are online.", "label"), f"{how}: after a new start the card still knows that it waits"); a.do('click "No" button', "wait 1500")
        check([x["subject"] for x in a.model("none")["outbox"]] == [f"{last}: {s}"], f"{how}: one letter waits, the last", a.model("none")["outbox"])
        kit.server("start"); same(lambda: told(PETRA, s), [f"{last}: {s}"], f"{how}: she hears the last word", 60); time.sleep(4); check(told(PETRA, s) == [f"{last}: {s}"], f"{how}: and nothing else", told(PETRA, s))
        becomes(lambda: a.pending() == 0, "nothing is left to do", 30); check(a.model("none")["outbox"] == [], "nor in the outbox", a.model("none")["outbox"])
        s2 = f"{last}: {s}"; a.do("cmd refresh", "wait 1500"); look(s, "Petra Wyss"); a.do('click "Maybe" button', "wait 1500"); same(lambda: told(PETRA, s), [s2, f"Tentative: {s}"], f"{how}: an answer after that goes as well", 30)

@test("chosen")
def chosen_day_of_a_series():
    """In the calendar one day of a series is chosen, and answered by its menu or its card: it is asked which ones are meant"""
    a = app[0]; hour = datetime.timedelta(hours=1); next_ = datetime.timedelta(days=1)
    for k, how in enumerate(("menu", "card", "all")):
        t = day(24 + 7 * k, 10); s = f"Chosen {how}"; uid = ms_uid(90 + k)
        by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=DAILY;COUNT=5")); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); same(lambda: days_told(PETRA, s), [("Accepted", "all")], f"{how}: she hears of it", 20); a.quiet()
        a.do('click "Show in the calendar" button', "wait 600", "key esc", "key d", "wait 300", "key right", "wait 200", "key right", "wait 400")
        if how == "card":  # with a note, and not sent at first: what was written stays on the card
            a.do(f'click "{s}" event', "wait 500", 'click "Answer with a note" button', "wait 200", "type Leider nicht", 'click "No" button', "wait 400", 'click "Cancel" button', "wait 500"); a.shot("chosen-cancelled"); a.do('click "No" button', "wait 400")
        else: a.do(f'rclick "{s}" event', "wait 300", 'click "Answer no" menuitem', "wait 400")
        a.shot(f"chosen-{how}"); check(seen("Only this one", "button") and not seen("This and later ones", "button"), f"{how}: it is asked which ones"); time.sleep(1); check(told(PETRA, s) == [f"Accepted: {s}"], f"{how}: she has heard nothing yet", told(PETRA, s))
        a.tell('click "All of them" button' if how == "all" else 'click "Only this one" button')
        same(lambda: days_told(PETRA, s), [("Accepted", "all"), ("Declined", "all" if how == "all" else local(t + 2 * next_))], f"{how}: and for that she gets a no", 20)
        if how != "all": same(lambda: sorted((e["recurrence"], e["my_status"]) for e in here(uid)), [(0, 1), (epoch(t + 2 * next_), 2)], f"{how}: she comes to the others", 20)
        if how != "all": a.quiet(); same(lambda: held(uid), ["declined"], f"{how}: and so it stands on the server", 20)
        if how == "card": check(b"COMMENT:Leider nicht" in email.message_from_bytes(reply(f"Declined: {s}")).get_payload()[1].get_payload(decode=True), "with the note, which was not lost when the question was put away")
        a.tell("key esc")

@test("moved")
def moved_under_the_card():
    """The card lies open, and the meeting is moved elsewhere: what stands on it is what is answered"""
    a = app[0]; hour = datetime.timedelta(hours=1)
    for k, rule in enumerate((None, "FREQ=DAILY;COUNT=5")):
        t = day(45 + 7 * k, 10); at = f"{t:%A} {t.day} {t:%B}"; s = f"Open card {k}"; uid = ms_uid(95 + k)
        by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule=rule)); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); same(lambda: told(PETRA, s), [f"Accepted: {s}"], "she hears of it", 20); a.quiet()
        a.do('click "Show in the calendar" button', "wait 600", "key esc", "key d", "wait 300", f'click "{s}" event', "wait 500"); check(seen(f"{at}, 10:00 to 11:00"), "the card says ten", a.tell("sheet")[1][-500:])
        id_ = next(x["id"] for x in ana.ask("CalendarEvent/get", ids=None)["list"] if x["uid"].upper() == uid.upper()); ana.ask("CalendarEvent/set", update={id_: {"start": (t + hour).strftime("%Y-%m-%dT%H:%M:%S")}}); becomes(lambda: [x["start"] for x in here(uid)] == [epoch(t + hour)], "another computer has moved it", 30)
        a.tell("wait 400"); a.shot(f"moved-{k}"); check(seen(f"{at}, 11:00 to 12:00") and not seen(f"{at}, 10:00 to 11:00"), "and the open card says eleven", a.tell("sheet")[1][-700:])
        a.tell("key esc")

@test("days")
def all_days_of_a_series():
    """Yes to all, no to one day, and "All of them" from another day: that one day follows, in the calendar and with her. Then the same in a calendar that somebody only lets us read"""
    a = app[0]; hour = datetime.timedelta(hours=1); next_ = datetime.timedelta(days=1); dato = Server("dato")
    def open_(t, s, k): a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "wait 300", "key d", "wait 200", *["key right"] * ((t - day()).days + (day().date() - datetime.datetime.now().date()).days + k), "wait 500", f'click "{s}" event', "wait 500")
    def press(s, t, k, button, which): open_(t, s, k); a.do(f'click "{button}" button', "wait 400", f'click "{which}" button', "wait 600")
    for how in ("own", "theirs"):
        t = day(3, 15) if how == "own" else day(3, 18); s = f"Days {how}"; uid = ms_uid(110 if how == "own" else 111); tue = t + next_
        if how == "own": by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=DAILY;COUNT=5")); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); first = [("Accepted", "all")]
        else:
            home = dato.ask("Calendar/get", ids=None)["list"][0]["id"]; first = []
            r = dato.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {home: True}, "title": s, "uid": uid, "start": t.strftime("%Y-%m-%dT%H:%M:%S"), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "organizerCalendarAddress": f"mailto:{PETRA}", "recurrenceRule": {"@type": "RecurrenceRule", "frequency": "daily", "count": 5},
                "participants": {"o": {"@type": "Participant", "calendarAddress": f"mailto:{PETRA}", "roles": {"owner": True}, "participationStatus": "accepted"}, "m": {"@type": "Participant", "calendarAddress": f"mailto:{ANA}", "roles": {"attendee": True}, "participationStatus": "accepted"}}}}); check(r.get("created"), "the series lies in his calendar", r)
            r = dato.ask("Calendar/set", update={home: {"shareWith": {ana.id: {"mayReadItems": True}}}}); check(r.get("updated"), "he shares it, for reading only", r)
            a.do("cmd refresh", "wait 1000"); becomes(lambda: here(uid), "it is here", 90)
        same(lambda: days_told(PETRA, s), first, f"{how}: the beginning", 20); a.quiet()
        press(s, t, 1, "No", "Only this one"); first = sorted(first + [("Declined", local(tue))]); same(lambda: days_told(PETRA, s), first, f"{how}: no to one day", 20); a.quiet()
        if how == "theirs": a.quit(); a = app[0] = App("one", size="1300x1200"); a.do("wait 1500"); becomes(lambda: here(uid), "after a new start", 30)
        open_(t, s, 1); a.shot(f"days-{how}-no"); check(seen("2 guests, 1 coming", "label"), f"{how}: and its card says so", a.tell("sheet")[1][-600:])
        if how == "theirs": press(s, t, 1, "Yes", "Only this one"); first = sorted(first + [("Accepted", local(tue))]); same(lambda: days_told(PETRA, s), first, "yes to that day after all: she hears of it", 20); a.quiet(); press(s, t, 1, "No", "Only this one"); first = sorted(first + [("Declined", local(tue))]); same(lambda: days_told(PETRA, s), first, "and no again", 20); a.quiet()
        if how == "theirs":  # as the calendar draws them: declined the one, maybe the next, yes the others
            press(s, t, 3, "Maybe", "Only this one"); first = sorted(first + [("Tentative", local(t + 3 * next_))]); same(lambda: days_told(PETRA, s), first, "maybe to another day", 20); a.quiet(); a.tell("key esc")
            for v, k in (("month", "m"), ("week", "w"), ("agenda", "a"), ("day", "d")): a.do(f"key {k}", "wait 500"); a.shot(f"days-view-{v}")
        press(s, t, 2, "Yes", "All of them"); a.shot(f"days-{how}-all"); first += [("Accepted", local(t + 3 * next_))] if how == "theirs" else []; first = sorted(first + [("Accepted", local(tue))]); same(lambda: days_told(PETRA, s), first, f"{how}: yes to all of them, and that day is one of them", 20); a.quiet()
        open_(t, s, 1); check(seen("2 guests, 2 coming", "label"), f"{how}: here as well", a.tell("sheet")[1][-600:]); a.tell("key esc")
        if how == "own": same(lambda: held(uid), ["accepted"], "and on the server", 20)

@test("days")
def days_in_two_calendars():
    """The same meeting lies in our calendar and in one that a colleague lets us read: an answer in his is one to ours. Only in his: what we said of it is noted here. And a series of whole days"""
    a = app[0]; hour = datetime.timedelta(hours=1); next_ = datetime.timedelta(days=1); dato = Server("dato"); home = dato.ask("Calendar/get", ids=None)["list"][0]["id"]
    def open_(t, s, k): a.tell("key esc"); a.do("cmd go-calendar", "wait 300", "key t", "wait 300", "key d", "wait 200", *["key right"] * ((t.date() - datetime.datetime.now().date()).days + k), "wait 500", f'click "{s}" event', "wait 500")
    def press(s, t, k, button, which): open_(t, s, k); a.do(f'click "{button}" button', "wait 400", f'click "{which}" button', "wait 600")
    def theirs(s, uid, t):
        who = lambda m, role: {"@type": "Participant", "calendarAddress": f"mailto:{m}", "roles": {role: True}, "participationStatus": "accepted"}
        r = dato.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {home: True}, "title": s, "uid": uid, "start": t.strftime("%Y-%m-%dT%H:%M:%S"), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "organizerCalendarAddress": f"mailto:{PETRA}",
            "recurrenceRule": {"@type": "RecurrenceRule", "frequency": "daily", "count": 5}, "participants": {"o": who(PETRA, "owner"), "m": who(ANA, "attendee")}}}); check(r.get("created"), f"{s} lies in his calendar", r)
    refused = lambda: seen("The server refused this") or [x["error"] for x in a.model("none")["accounts"] if x.get("error")]
    t = day(3, 9); s = "Both ours"; uid = ms_uid(120); his = "Both his"
    by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=DAILY;COUNT=5")); look(s, "Petra Wyss"); theirs(his, uid, t); theirs("Only his", ms_uid(121), t + 2 * hour)
    r = dato.ask("Calendar/set", update={home: {"shareWith": {ana.id: {"mayReadItems": True}}}}); check(r.get("updated"), "he shares it, for reading only", r)
    look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); first = [("Accepted", "all")]; same(lambda: days_told(PETRA, s), first, "yes, from the letter", 20); a.quiet()
    a.do("cmd refresh", "wait 1000"); becomes(lambda: len([e for e in here(uid) if not e["recurrence"]]) == 2, "it is here twice", 90)
    press(his, t, 1, "No", "Only this one"); first = sorted(first + [("Declined", local(t + next_))]); same(lambda: days_told(PETRA, "Both"), first, "no to one day, in his: she hears it once", 20); a.quiet(); time.sleep(2)
    check(days_told(PETRA, "Both") == first, "and not twice", days_told(PETRA, "Both")); same(lambda: sorted(x for x in held(uid)), ["declined"], "it stands in ours, on the server", 20)
    for x in (s, his): open_(t, x, 1); check(seen("2 guests, 1 coming", "label"), f"{x}: the card says so", a.tell("sheet")[1][-400:])
    a.tell("key esc"); a.shot("both-day"); a.do("key a", "wait 500"); a.shot("both-agenda"); a.do("key d")
    press(his, t, 2, "Maybe", "All of them"); first = sorted(first + [("Tentative", "all"), ("Tentative", local(t + next_))]); same(lambda: days_told(PETRA, "Both"), first, "maybe to all, in his: each word once", 20); a.quiet(); check(not refused(), "the server refuses nothing", refused())
    s = "Only his"; press(s, t, 2, "No", "All of them"); same(lambda: days_told(PETRA, s), [("Declined", "all")], "no to all of what only he has", 20); a.quiet(); time.sleep(1); check(not refused(), "and the server was not asked for what it refuses", refused())
    a.do("cmd refresh", "wait 2000"); a.quit(); a = app[0] = App("one", size="1300x1200"); a.do("wait 1500"); becomes(lambda: here(ms_uid(121)), "after a new start", 30)
    for k in (0, 2): open_(t, s, k); check(seen("2 guests, 1 coming", "label"), "the card says no, on each day", a.tell("sheet")[1][-400:])
    a.do('click "No" button', "wait 400", 'click "All of them" button', "wait 600"); check(seen("This is your answer already."), "once more: it has been said"); time.sleep(2); check(days_told(PETRA, s) == [("Declined", "all")], "and nothing goes", days_told(PETRA, s))
    s = "Whole days"; uid = ms_uid(122); whole = t.replace(hour=0); by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, whole, whole + next_, rule="FREQ=DAILY;COUNT=5", allday=True)); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); a.quiet(); same(lambda: len(told(PETRA, s)), 1, "yes to whole days", 20)
    press(s, t, 1, "No", "Only this one"); a.shot("whole-days"); same(lambda: told(PETRA, s), [f"Accepted: {s}", f"Declined: {s}"], "no to one of them", 20); a.quiet(); same(lambda: held(uid), ["declined"], "and so it stands on the server", 20); check(not refused(), "which refused nothing", refused())

@test("apart")
def a_day_apart_under_the_card():
    """The card of one day lies open, or the question which days are meant, and another program changes that day alone: who is asked to it then stands on the card, before anything goes out"""
    a = app[0]; hour = datetime.timedelta(hours=1)
    for k, how in enumerate(("card", "question")):
        t = day(60 + 7 * k, 10); s = f"Apart {how}"; uid = ms_uid(115 + k)
        by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=DAILY;COUNT=5")); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); same(lambda: days_told(PETRA, s), [("Accepted", "all")], "she hears of it", 20); a.quiet()
        a.do('click "Show in the calendar" button', "wait 600", "key esc", "key d", "wait 300", f'click "{s}" event', "wait 500"); check(seen("2 guests, 2 coming", "label") and not seen("Rolf Gast"), "the card has two guests")
        if how == "question": a.do('click "Answer with a note" button', "wait 200", "type Leider nicht", 'click "No" button', "wait 400"); check(seen("Only this one", "button"), "it asks")
        e = next(x for x in ana.ask("CalendarEvent/get", ids=None)["list"] if x["uid"].upper() == uid.upper())
        who = {**e["participants"], "rolf": {"@type": "Participant", "name": "Rolf Gast", "calendarAddress": "mailto:rolf@example.net", "roles": {"attendee": True}, "participationStatus": "needs-action"}}
        r = ana.ask("CalendarEvent/set", update={e["id"]: {"recurrenceOverrides": {f"{t:%Y-%m-%dT%H:%M:%S}": {"participants": who}}}}); check(r.get("updated"), "another program asks somebody else to that day", r); becomes(lambda: len(here(uid)) == 2, "it has come", 30)
        a.tell("wait 400"); a.shot(f"apart-{how}"); check(seen("3 guests, 2 coming", "label") and seen("Rolf Gast"), f"{how}: and the card has three", a.tell("sheet")[1][-700:])
        check(not seen("Only this one", "button"), f"{how}: no question stands there"); time.sleep(1); check(days_told(PETRA, s) == [("Accepted", "all")], f"{how}: and nothing has gone out", days_told(PETRA, s))
        a.do('click "No" button', "wait 600"); same(lambda: days_told(PETRA, s), [("Accepted", "all"), ("Declined", local(t))], f"{how}: the answer is for that day", 20)
        if how == "question": check(b"COMMENT:Leider nicht" in email.message_from_bytes(reply(f"Declined: {s}")).get_payload()[1].get_payload(decode=True), "with what was written before the day changed")
        a.tell("key esc")

@test("apart")
def another_organiser_apart_from_her():
    """The question which days are meant stands open, with a note to her, and the series comes anew with somebody else as its organiser: then the card is shown, and the note goes to nobody unseen"""
    a = app[0]; hour = datetime.timedelta(hours=1); t = day(80, 10); s = "Passed on"; uid = ms_uid(118); bob = "bob@example.net"
    by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=DAILY;COUNT=5")); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 800"); same(lambda: days_told(PETRA, s), [("Accepted", "all")], "she hears of it", 20); a.quiet()
    a.do('click "Show in the calendar" button', "wait 600", "key esc", "key d", "wait 300", f'click "{s}" event', "wait 500", 'click "Answer with a note" button', "wait 200", "type Liebe Petra", 'click "No" button', "wait 400"); check(seen("Only this one", "button"), "it asks")
    e = next(x for x in ana.ask("CalendarEvent/get", ids=None)["list"] if x["uid"].upper() == uid.upper()); who = json.loads(json.dumps(e["participants"]))
    for p in who.values():
        if PETRA in json.dumps(p): p.update(name="Bob Kern", calendarAddress=f"mailto:{bob}")
    r = ana.ask("CalendarEvent/set", update={e["id"]: {"organizerCalendarAddress": f"mailto:{bob}", "participants": who}}); check(r.get("updated"), "another program puts him in her place", r)
    becomes(lambda: seen("Bob Kern"), "his name stands on the card", 30); a.shot("apart-organiser")
    check(not seen("Only this one", "button") and not seen("Petra Wyss"), "no question stands there, nor her name"); time.sleep(1); check(days_told(PETRA, s) == [("Accepted", "all")] and days_told(bob, s) == [], "and nothing has gone out", (days_told(PETRA, s), days_told(bob, s)))
    a.do('click "No" button', "wait 400", 'click "Only this one" button', "wait 600"); same(lambda: days_told(bob, s), [("Declined", local(t))], "now he is answered, by who has seen him", 20); check(days_told(PETRA, s) == [("Accepted", "all")], "and she is not", days_told(PETRA, s)); a.tell("key esc")

@test("midnight")
def midnight():
    """Exchange names one day of a series by its midnight. The series is in the calendar, and the letter has that day alone"""
    a = app[0]; hour = datetime.timedelta(hours=1); t = day(2, 10); week = t + datetime.timedelta(days=7); s = "By midnight"; uid = ms_uid(70)
    by_outlook(s, "REQUEST", outlook("REQUEST", uid, s, t, t + hour, rule="FREQ=WEEKLY;COUNT=4")); look(s, "Petra Wyss"); a.do('click "Yes" button', "wait 500"); same(lambda: len(here(uid)), 1, "the series is here", 20)
    n = "By midnight moved"; by_outlook(n, "REQUEST", outlook("REQUEST", uid, s, week + 4 * hour, week + 5 * hour, seq=1, rid=week.replace(hour=0))); look(n, "Petra Wyss"); a.shot("midnight"); check(seen("Your calendar still says: "), "it is known which day is meant")
    a.do('click "Yes" button', "wait 500"); same(lambda: [e["start"] for e in here(uid, epoch(week))], [epoch(week + 4 * hour)], "that day is moved", 20); check(len(here(uid)) == 2, "and there is no second one", here(uid))
    raw = until(lambda: (lambda r: r if r and b"RECURRENCE-ID" in email.message_from_bytes(r, policy=email.policy.default).get_body(("calendar", "plain")).get_payload(decode=True) or r and any("RECURRENCE-ID" in l for p in email.message_from_bytes(r).walk() if p.get_content_type() == "text/calendar" for l in unfolded(p.get_payload(decode=True))) else None)(reply(f"Accepted: {s}")), 10, 1); counts(raw, uid, "ACCEPTED", PETRA, seq=1, rid=week)
    c = "By midnight off"; w3 = t + datetime.timedelta(days=14); by_outlook(c, "CANCEL", outlook("CANCEL", uid, s, w3, w3 + hour, seq=1, rid=w3.replace(hour=0))); look(c, "Petra Wyss"); a.do('click "Remove from the calendar" button', "wait 500"); same(lambda: [e["exdates"] >= 1 or bool(here(uid, epoch(w3)) and here(uid, epoch(w3))[0]["cancelled"]) for e in here(uid) if e["rrule"]], [True], "and one is called off by it", 20)
    w4 = t + datetime.timedelta(days=21); f = f"{DIR}/midnight.ics"; open(f, "wb").write(outlook("PUBLISH", uid, s, w4 + 2 * hour, w4 + 3 * hour, seq=1, rid=w4.replace(hour=0))); a.do("cmd go-calendar", "wait 600", f"drop 900 500 {f}", "wait 1200"); a.shot("midnight-file")
    same(lambda: [e["start"] for e in here(uid, epoch(w4))], [epoch(w4 + 2 * hour)], "the same out of a file", 20); check(len([e for e in here(uid) if e["rrule"]]) == 1 and not here(uid, epoch(w4.replace(hour=0))), "and no day at midnight beside it", here(uid)); a.do("cmd go-mail", "wait 300")

@test("proposer")
def who_proposes():
    """Several guests stand in the COUNTER, he who wrote it not first; and Undo"""
    a = app[0]; t = day(3, 8); hour = datetime.timedelta(hours=1); title, uid = "Three of us", "counter-3"; mine(title, uid, t, GIO, PETRA)
    s = f"New Time Proposed: {title}"; by_outlook(s, "COUNTER", outlook("COUNTER", uid, s, t + 2 * hour, t + 3 * hour, organiser=("Ana Test", ANA), who=(("Gio Lomidze", GIO), ("Petra Wyss", PETRA)), part="TENTATIVE")); look(s, "Petra Wyss"); a.shot("proposer"); check(seen("Petra Wyss proposes this instead."), "she who wrote it is named, not the first guest")
    a.do('click "Move the event there" button', "wait 500", 'click "Change and tell the guests" button', "wait 500"); same(lambda: [e["start"] for e in here(uid)], [epoch(t + 2 * hour)], "moved", 20)
    a.do("key ctrl+z", "wait 700"); a.shot("proposer-undo"); a.do('click "Undo and tell the guests" button', "wait 500"); same(lambda: [e["start"] for e in here(uid)], [epoch(t)], "Undo puts it back", 20); a.quiet(); check([e["start"] for e in here(uid)] == [epoch(t)], "and it stays there")

@test("unread")
def not_all_of_it():
    """There is more in winmail.dat than Fosta can read: the file stays, and that is said. And a file in it that is called like the one beside it, and as long"""
    import struct
    a = app[0]; t = day(18, 10); u = lambda x: of.when(x - datetime.timedelta(hours=4)); plan = {(None, 0x3707): of.text("beside.txt"), (None, 0x3701): of.data(b"Within it")}
    def parts(): return sorted((p.get_filename(), p.get_payload(decode=True)[:9]) for p in email.message_from_bytes(ana.blob(until(lambda: next((x for x in ana.emails() if x["subject"] == f"Fwd: {s}" and x["from"][0]["email"] == ANA and "$draft" not in x.get("keywords", {})), None), 40)["blobId"])).walk() if p.get_filename())
    def send_on(shut=False):
        a.do("cmd forward", "wait 1500", "type dato@example.net", "key enter", "wait 300"); a.shot(f"on-{s}")
        if shut: check(seen("dato@example.net has no key"), "what is in the rest nobody knows: it does not go in clear by itself"); a.do('click "More" button', "wait 300", 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "wait 300"); a.shot(f"off-{s}"); a.do('click "Turn it off" button', "wait 300");
        a.do('click "Send" button', "wait 1000"); a.shot(f"sent-{s}"); a.do("wait 4000")
    s = "Same name"; it = tnef_meeting("IPM.Note", 9, s, t, files=[plan]); winmail(s, of.tnef({k: v for k, v in it.items() if k == "files" or not k[0]})); look(s, "Petra Wyss"); becomes(lambda: not seen("winmail.dat"), "all of it was read", 15); a.shot("same-name"); send_on()
    got = parts(); check(got == [("beside.txt", b"Beside it"), ("beside.txt", b"Within it")], "passed on: both files, each with its own words", got)
    s = "Spoofed"; it = tnef_meeting("IPM.Note", 9, s, t, files=[plan]); dat = of.tnef({k: v for k, v in it.items() if k == "files" or not k[0]})
    deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: multipart/mixed; boundary="=_out_of_winmail"\r\n\r\n--=_out_of_winmail\r\nContent-Type: text/plain; name=decoy.txt\r\nContent-Disposition: attachment; filename=decoy.txt\r\n\r\nA decoy..\r\n--=_out_of_winmail--\r\n--m\r\nContent-Type: application/vnd.ms-tnef; name="details.dat"\r\nContent-Disposition: attachment; filename="details.dat"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(dat) + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); becomes(lambda: seen("beside.txt"), "winmail.dat under another name and kind is opened", 15); a.shot("spoofed"); send_on(); got = parts(); check(got == [("beside.txt", b"Within it"), ("decoy.txt", b"A decoy..")], "the sender has a part that is called as ours was: each file goes along, once", got)
    s = "By the moon"; moon = bytearray(weekly(t, 5)); moon[6:8] = struct.pack("<H", 0x0A); moon[4:6] = struct.pack("<H", 0x200C); it = tnef_meeting("IPM.Schedule.Meeting.Request", 80, s, t, rule=bytes(moon), files=[{(None, 0x3707): of.text("tides.txt"), (None, 0x3701): of.data(b"High low.")}]); dat = of.tnef(it); winmail(s, dat); look(s, "Petra Wyss")
    says = "Not everything in the file winmail.dat could be read. A meeting or a file may be missing here."; becomes(lambda: seen(says), "a meeting that cannot be told: it says so", 15); a.shot("not-all"); check(seen("winmail.dat") and seen("tides.txt") and seen("meeting.txt"), "winmail.dat stays, beside what was in it"); check(not seen("Yes", "button"), "and no half of a meeting"); send_on(True)
    got = parts(); check([x[0] for x in got] == ["beside.txt", "meeting.txt", "tides.txt", "winmail.dat"], "passed on: all of them", got)
    s = "Other words"; it = {(None, 0x1A): of.text("IPM.Note"), (None, 0x1000): of.text("The new room is number 9"), "files": [plan]}; winmail(s, of.tnef(it)); look(s, "Petra Wyss"); becomes(lambda: seen("message.txt"), "its words are others than those beside it: they are there as a file", 15); a.shot("other-words"); send_on(); got = parts(); check(got == [("beside.txt", b"Beside it"), ("beside.txt", b"Within it"), ("message.txt", b"The new r")], "passed on: with both", got)
    s = "No rule"; it = tnef_meeting("IPM.Schedule.Meeting.Request", 86, s, t); it[(of.APPOINTMENT, 0x8223)] = of.number(1, 0x0B); winmail(s, of.tnef(it)); look(s, "Petra Wyss"); becomes(lambda: seen(says) and seen("winmail.dat") and seen("meeting.txt"), "it repeats, and its rule is missing: said, and the file stays", 15); check(not seen("Yes", "button"), "and it is not called one meeting")
    s = "Cut off"; dat = of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 81, s, t, files=[plan])); winmail(s, dat[:-9]); look(s, "Petra Wyss"); becomes(lambda: seen(says) and seen("winmail.dat"), "cut off in its last file: the same", 15); a.shot("cut-off")
    s = "Both of them"; dat = b64(of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 82, "In winmail", t))); cal = b64(outlook("REQUEST", ms_uid(83), "Beside winmail", t + datetime.timedelta(hours=2), t + datetime.timedelta(hours=3)))
    deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: application/ms-tnef; name="winmail.dat"\r\nContent-Disposition: attachment; filename="winmail.dat"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + dat + b'--m\r\nContent-Type: text/calendar; charset=utf-8; method=REQUEST; name="beside.ics"\r\nContent-Disposition: attachment; filename="beside.ics"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + cal + b"--m--\r\n", mail_from=PETRA)
    look(s, "Petra Wyss"); a.do("wait 1500"); a.shot("both"); one = seen("Beside winmail", "heading"); check((one or seen("In winmail", "heading")) and seen("invitation.ics") == one and seen("beside.ics") != one, "a meeting in winmail.dat and another beside it: the card has one, and the other is still to be seen")
    s = "Twins"; cal = outlook("REQUEST", ms_uid(84), "The other one", t + datetime.timedelta(hours=5), t + datetime.timedelta(hours=6)); winmail(s, of.tnef(tnef_meeting("IPM.Schedule.Meeting.Request", 85, "The meeting itself", t, files=[{(None, 0x3707): of.text("invitation.ics"), (None, 0x370E): of.text("text/calendar"), (None, 0x3701): of.data(cal)}])))
    look(s, "Petra Wyss"); becomes(lambda: seen("The meeting itself", "heading"), "a meeting in winmail.dat", 15); a.shot("twins"); check(seen("invitation.ics"), "and another calendar file in it, which has the same name: it is still to be seen")
    s = "Private file"; winmail(s, of.tnef({(None, 0x1A): of.text("IPM.Note"), (None, 0x1000): of.text("Words"), "files": [{(None, 0x3707): of.text("private.gpg"), (None, 0x3701): of.data(b"\x85\x01")}]})); look(s, "Petra Wyss"); a.do("cmd reply", "wait 2500"); a.shot("private"); check(seen("Petra Wyss has no key"), "an encrypted file in winmail.dat: an answer does not go in clear by itself"); a.do("key esc", "wait 500"); seen("Discard", "button") and a.do('click "Discard" button', "wait 300")
    # Encrypted, six letters deep
    it = {(None, 0x1A): of.text("IPM.Note.SMIME"), (None, 0x37): of.text("Sealed"), "files": [{(None, 0x3707): of.text("smime.p7m"), (None, 0x3701): of.data(b"0\x80\x06\x09")}]}
    for depth in (6, 12):
        deep = it
        for k in range(depth): deep = {(None, 0x1A): of.text("IPM.Note"), (None, 0x37): of.text(f"Level {k}"), (None, 0x1000): of.text("Words"), "files": [{(None, 0x3001): of.text("Next"), "inside": deep}]}
        s = f"Deep {depth}"; deliver("ana", s, raw=head(ANA, "Petra Wyss <petra@example.net>", s) + b'Content-Type: multipart/mixed; boundary="m"\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nSee it.\r\n--m\r\nContent-Type: application/octet-stream; name="deep.msg"\r\nContent-Disposition: attachment; filename="deep.msg"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(of.msg(deep)) + b"--m--\r\n", mail_from=PETRA)
        look(s, "Petra Wyss"); a.do("cmd reply", "wait 2500"); a.shot(f"deep-{depth}"); check(seen("Petra Wyss has no key"), f"encrypted {depth} letters deep: an answer is not open without a word"); a.do("key esc", "wait 500"); seen("Discard", "button") and a.do('click "Discard" button', "wait 300")

@test("accounts")
def of_two_accounts():
    """One letter, one day for ana and one for beka, and one for a stranger; both accounts are in the program. One click is the word of one of them"""
    a = app[0]; beka = Server("beka"); hour = datetime.timedelta(hours=1); t = day(19, 10); week = lambda k: t + datetime.timedelta(days=7 * k)
    a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "beka"); becomes(lambda: seen("Open the inbox"), "beka is in as well", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) >= 2, "both have their calendar", 20)
    s, uid = "Shared days", ms_uid(90); mine = lambda k, who: outlook("REQUEST", uid, s, week(k) + hour, week(k) + 2 * hour, rid=week(k), who=((who.split("@")[0], who),))
    by_outlook(s, "REQUEST", together(mine(1, ANA), mine(2, "beka@example.org"), mine(3, "stranger@example.net"), mine(4, ANA))); look(s, "Petra Wyss"); a.shot("accounts"); check(seen("This letter also changes 1 other day"), "ana's other day"); check(seen("In the same letter, for beka@example.org:"), "beka's day by itself, with her name"); check(seen("In the same letter. Somebody else is invited that day, not you:"), "and the stranger's, without an answer")
    a.do('click "Yes" button', "wait 2000"); same(lambda: days_told(PETRA, s), [("Accepted", local(week(1))), ("Accepted", local(week(4)))], "yes: ana's two days", 20); time.sleep(3); by = (beka, "beka@example.org"); check(days_told(PETRA, s, by) == [], "and nothing from beka", days_told(PETRA, s, by)); a.shot("accounts-yes")
    a.do('click "No, beka@example.org" button', "wait 1500"); same(lambda: days_told(PETRA, s, by), [("Declined", local(week(2)))], "no: beka's, from her", 20); check(len(days_told(PETRA, s)) == 2, "and no more from ana", days_told(PETRA, s)); a.shot("accounts-no")

@test("nocal")
def without_a_calendar():
    """The same with an account that has none. The last one: it takes ana's away"""
    for c in ana.ask("Calendar/get", ids=None)["list"]: ana.ask("Calendar/set", destroy=[c["id"]], onDestroyRemoveEvents=True)
    app[0].do("cmd refresh", "wait 3000"); several_days(10, " without")

names = sys.argv[1:]
code = kit.run(["begins"] + names if names else [])
if app[0] and app[0].p.poll() is None: app[0].quit()
sys.exit(code)
