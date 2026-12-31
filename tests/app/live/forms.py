"""407: an event or a contact that is being filled in when nobody can be asked: the program is killed, or ended by SIGTERM as at a logout. It lies open again at
the next start, with every word and unsaved, and nothing of it is saved or sent by itself. Seen from the server: ana writes, beka and dato are the guests.
  RUN=forms.py tests/app/withdraw.sh [part of a test's name ...]      ENDS=kill,term   how it ends (both)"""
import sys
sys.dont_write_bytecode = True
import kit
from kit import *

ana, beka, dato = Server("ana"), Server("beka"), Server("dato")
app = [None]
ENDS = os.environ.get("ENDS", "kill,term").split(",")
SOON = time.time() + 4 * 3600 + 5 * 86400  # its days are those of Tbilisi
def stamp(hour, day=0): return time.strftime("%Y-%m-%d", time.gmtime(SOON + day * 86400)) + f"T{hour:02}:00:00"
def each(fn):
    def both():
        for how in ENDS: fn(how)
    both.__name__ = fn.__name__; both.__doc__ = fn.__doc__
    return test("407")(both)

def cal(s=ana): return s.ask("Calendar/get", ids=None)["list"][0]["id"]
def events(s=ana, title=None): return [e for e in s.ask("CalendarEvent/get", ids=None)["list"] if title is None or e.get("title") == title]
def cards(name=None): return [c for c in ana.ask("ContactCard/get", ids=None)["list"] if name is None or c.get("name", {}).get("full") == name or name in json.dumps(c.get("name") or {})]
def make(title, hour=9, **more):
    r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal(): True}, "title": title, "uid": f"form-{title.replace(' ', '-')}", "start": stamp(hour), "timeZone": "Asia/Tbilisi", "duration": "PT1H", **more}})
    assert r.get("created"), r
    return r["created"]["x"]["id"]
def change(i, **patch):
    r = ana.ask("CalendarEvent/set", update={i: patch}); assert i in (r.get("updated") or {}), r
def kept():
    d = app[0].home + "/data/fosta/letters"
    return [f for f in os.listdir(d) if "." not in f] if os.path.isdir(d) else []
def fields(): return app[0].json("fields")
FORM = ("Title", "Starts", "Ends", "Place", "Guests", "Link to a call or a page", "Name", "Company", "Address", "Phone", "Birthday", "Notes")
def form(): return {k: v for k, v in fields().items() if k in FORM}  # without what stands behind it
def field(name): return fields().get(name)
def seen(name, role=""): return app[0].tell(f'expect "{name}" {role}'.strip())[0]
def ready(): until(lambda: all(x["state"] == 0 for x in app[0].model("none")["accounts"]), 20)
def start():
    app[0] = App("one"); ready()
    return app[0]
def ends(how):
    """The program goes without a question"""
    p = app[0].p
    p.send_signal(signal.SIGKILL if how == "kill" else signal.SIGTERM)
    check(until(lambda: p.poll() is not None, 20), f"{how}: it ends")
def comes_back(what, name="Title"): return becomes(lambda: name in fields(), f"{what}: the form lies open again", 15) or app[0].shot("not-back-" + re.sub(r"\W+", "-", what))
def away(leave=True):
    """Whatever is open goes, and is not to come back"""
    a = app[0]
    for _ in range(4):
        if not any(x in fields() for x in ("Title", "Name", "What and when")): break
        a.tell("key esc"); a.tell("wait 300"); a.tell('click "Leave" button'); a.tell("wait 300")
    until(lambda: not kept(), 5)
def calendar_view(): app[0].do("cmd go-calendar", "wait 300", "key a", "wait 300")
def large(title):
    """The large form for a new event, through the small one"""
    calendar_view(); app[0].do("key c", "wait 200", f"type {title}", "wait 100", 'click "More details"', "wait 300")
def edit(title):
    becomes(lambda: any(e["title"] == title for e in app[0].json("calendar")["events"]), f"{title} is here", 20)
    calendar_view(); app[0].do(f'click "{title}" event', "wait 400", 'click "Edit" button', "wait 400")

@test("407")
def begins():
    app[0] = a = App("one")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana")
    becomes(lambda: seen("Open the inbox"), "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    until(lambda: a.json("calendar")["calendars"], 20)

@each
def new_event(how):
    """Every field, a guest, a time that is not finished: all of it is back, nobody was invited, and Enter alone does not invite"""
    a, t = app[0], f"Picnic {how}"
    large(f"{t} tomorrow 15:00")
    a.do('click "Place" text', "type Mtatsminda", 'click "Notes" text', "type Bring the kvali cheese", 'click "Guests" text', "type beka@example.org,", "wait 200", 'click "Guests" text', "type dato@exa", 'click "Ends" text', "key ctrl+a", "type 16:3x", "wait 900")
    was = form(); a.shot(f"forms-event-{how}-was")
    ends(how)
    check(not events(title=t), f"{how}: nothing was saved by itself")
    start(); comes_back(f"{how} event"); a = app[0]
    now = form(); a.shot(f"forms-event-{how}")
    check({k: now.get(k) for k in was} == was, f"{how}: every field is as it was", (was, now))
    check(seen("beka@example.org") or seen("Beka"), f"{how}: with its guest")
    check(seen("The event you were writing is back. It is not saved yet."), f"{how}: and it is said")
    a.do('click "Title" text', "key enter", "wait 1200")
    check("Title" in fields() and not events(title=t) and not [x for x in beka.emails() if t in x["subject"]], f"{how}: an Enter that was meant for something else does nothing")
    a.do("key esc", "wait 300", 'expect "Leave without saving?"', 'click "Keep editing" button', "wait 300")
    a.do('click "Ends" text', "key ctrl+a", "type 16:30", 'click "Guests" text', "key ctrl+a", "key delete", "wait 200", 'click "Send invitations" button')
    same(lambda: len(events(title=t)), 1, f"{how}: saved when it is asked for")
    same(lambda: len(events(beka, t)), 1, f"{how}: and beka is invited", 15)
    e = (events(title=t) or [{}])[0]
    check("Mtatsminda" in json.dumps(e) and "kvali cheese" in json.dumps(e) and e.get("start", "")[11:16] == "15:00", f"{how}: with all of it", e)
    until(lambda: not kept(), 8); a.quit(); start(); time.sleep(3)
    check("Title" not in fields() and len(events(title=t)) == 1, f"{how}: and that was all: no form, one event", fields())

@each
def small_form(how):
    """The small form has words of time: they mean the day on which they were written"""
    a, t = app[0], f"Tea {how}"
    calendar_view(); a.do("key c", "wait 200", f"type {t} tomorrow 11:15 at Leila", "wait 900")
    ends(how); start(); comes_back(f"{how} small"); f = fields()
    check(f.get("Title") == t and f.get("Place") == "Leila" and "11:15" in f.get("Starts", ""), f"{how}: the large form has what the small one said", f)
    app[0].shot(f"forms-small-{how}"); away(); check(not events(title=t), f"{how}: nothing saved")

@each
def changed_event(how):
    """An event is changed here, and by somebody else while the program is away: each keeps what they wrote"""
    t = f"Council {how}"; i = make(t, description="First words", locations={"1": {"@type": "Location", "name": "Room 1"}})
    edit(t); a = app[0]; a.do('click "Title" text', "key end", "type , moved", 'click "Notes" text', "key ctrl+a", "type Mine", "wait 900")
    ends(how); change(i, **{"locations": {"1": {"@type": "Location", "name": "Room 2"}}, "start": stamp(14)})
    start(); comes_back(f"{how} change"); a = app[0]; until(lambda: field("Place") == "Room 2", 20); f = fields(); a.shot(f"forms-change-{how}")
    check(f.get("Title") == f"{t}, moved" and f.get("Notes") == "Mine", f"{how}: what was written here", f)
    check(f.get("Place") == "Room 2" and "2:00" in f.get("Starts", "") + " " or "14:00" in f.get("Starts", ""), f"{how}: and what is new there", f)
    a.do('click "Save" button'); same(lambda: len(events(title=f"{t}, moved")), 1, f"{how}: saved")
    e = (events(title=f"{t}, moved") or [{}])[0]
    check("Room 2" in json.dumps(e) and e.get("start", "")[11:13] == "14" and e.get("description") == "Mine" and not events(title=t), f"{how}: both on the server, in one event", e)

@each
def deleted_event(how):
    """It is deleted meanwhile, once while the program is away and once under the open form"""
    for when in ("away", "open"):
        t = f"Rink {how} {when}"; i = make(t); edit(t); a = app[0]; a.do('click "Notes" text', "type Skates in the hall", "wait 900")
        if when == "away": ends(how)
        ana.ask("CalendarEvent/set", destroy=[i])
        if when == "away": start(); comes_back(f"{how} deleted"); a = app[0]
        becomes(lambda: seen("Create", "button"), f"{how} {when}: it is a new one now", 20); a.shot(f"forms-deleted-{how}-{when}")
        check(field("Notes") == "Skates in the hall" and field("Title") == t, f"{how} {when}: with every word", fields()); check(not events(title=t), f"{how} {when}: not saved by itself")
        a.do('click "Create" button'); same(lambda: len(events(title=t)), 1, f"{how} {when}: created again when it is asked for"); a.do("wait 500")

@each
def one_day(how):
    """One day of a series; then that day is gone"""
    t = f"Choir {how}"; i = make(t, recurrenceRule={"@type": "RecurrenceRule", "frequency": "daily", "count": 6}); edit(t); a = app[0]
    a.do('click "Place" text', "type The small hall", "wait 900"); ends(how); start(); comes_back(f"{how} series"); a = app[0]
    check(field("Place") == "The small hall" and field("Title") == t, f"{how}: the day of the series", fields()); check(not seen("Agenda"), f"{how}: over the inbox, where nobody has asked for the planner")
    a.do('click "Save" button', "wait 300", 'click "Only this one" button'); same(lambda: "small hall" in json.dumps((events(title=t)[0]).get("recurrenceOverrides") or {}), True, f"{how}: one day has its own place")
    check(len(events(title=t)) == 1 and "small hall" not in json.dumps({k: v for k, v in events(title=t)[0].items() if k != "recurrenceOverrides"}), f"{how}: the others do not", events(title=t))

@test("407")
def killed_after_save():
    """Killed at several moments after Save: there is one event, beka has one invitation, and no form comes back for what was saved"""
    for n, wait_ in enumerate((0, .02, .1, .3, 1, 2.5, 3.5, 5)):
        t = f"Late {n}"; large(f"{t} tomorrow {8 + n}:00"); a = app[0]
        a.do('click "Guests" text', "type beka@example.org,", "wait 700"); a.p.stdin.write(b'click "Send invitations" button\n'); a.line(20) if wait_ else time.sleep(.01)
        time.sleep(wait_); app[0].kill(); start(); time.sleep(2.5); f = fields()
        if "Title" in f: # killed before the press was seen: then nothing has been saved
            check(f["Title"] == t and not events(title=t), f"{wait_} s: the form is there because nothing was saved", (f, events(title=t))); note(f"{wait_} s: the form is back"); away(); continue
        same(lambda: len(events(title=t)), 1, f"{wait_} s: one event, and no form", 15)
        same(lambda: len(events(beka, t)), 1, f"{wait_} s: one invitation", 15)
    a = app[0]; t = "Edited late"; i = make(t)
    for n, wait_ in enumerate((0, .1, 1)):
        edit(t); app[0].do('click "Notes" text', "key ctrl+a", f"type Version {n}", "wait 700"); app[0].tell('click "Save" button'); time.sleep(wait_); app[0].kill(); start(); time.sleep(2.5)
        check("Title" not in fields(), f"a change, {wait_} s: no form for what was saved", fields()); same(lambda: (events(title=t) or [{}])[0].get("description"), f"Version {n}", f"a change, {wait_} s: it is on the server", 15)

@test("407")
def killed_while_typing():
    """Killed at several moments while somebody types: all but the last half second is there"""
    for n, wait_ in enumerate((.15, .5, 1.2)):
        large(f"Typed {n} tomorrow 10:00"); a = app[0]; a.do('click "Notes" text')
        words = " ".join(f"word{k:03d}" for k in range(40)); a.do(*(f"type {w} " for w in words.split())); time.sleep(wait_); a.kill(); start(); comes_back(f"typed {wait_}")
        got = (field("Notes") or "").split(); check(got[:-1] == words.split()[:max(len(got) - 1, 0)] and (not got or words.split()[len(got) - 1].startswith(got[-1])) and (wait_ < 1 or got == words.split()), f"killed {wait_} s after the last word: {len(got)} of 40 are there", got); away()

@test("407")
def let_go():
    """Leave means leave: after Esc and after Quit with 'Leave' nothing comes back, and neither does a form in which nothing was changed"""
    large("Not this one tomorrow 9:00"); a = app[0]; a.do("wait 700"); check(len(kept()) == 1, "it is kept while it is open", kept())
    a.do("key esc", "wait 300", 'click "Leave" button'); same(kept, [], "Leave: the file goes"); a.kill(); start(); time.sleep(3); check("Title" not in fields(), "and it does not come back")
    large("Nor this one tomorrow 9:00"); a = app[0]; a.do("wait 700"); a.tell("cmd quit"); a.do("wait 300", 'expect "Leave without saving?"')
    try: a.tell('click "Leave" button'); a.tell("wait 3000")
    except (EOFError, BrokenPipeError, TimeoutError): pass
    check(until(lambda: a.p.poll() is not None, 15), "it ends"); check(not kept(), "Quit and Leave: no file is left", kept()); start(); time.sleep(3); check("Title" not in fields(), "nor does that one come back", fields())
    make("Looked at"); edit("Looked at"); app[0].do("wait 900"); check(not kept(), "a form without a change leaves nothing", kept()); app[0].kill(); start(); time.sleep(3); check("Title" not in fields(), "and does not come back")

@test("407")
def sealed():
    """Nothing of it can be read on the disk; twice the same form is one; a damaged file takes nothing with it"""
    large("Unmistakable zebra quartz tomorrow 9:00"); a = app[0]; a.do("wait 900"); readable = []
    for d, _, names in os.walk(a.home):
        for f in names:
            if f.startswith("log-"): continue
            with open(os.path.join(d, f), "rb") as h:
                if b"zebra quartz" in h.read(): readable.append(f)
    check(not readable and kept(), "sealed on the disk", readable); a.kill()
    d = a.home + "/data/fosta/letters/"; f = kept()[0]; whole = open(d + f, "rb").read()
    open(d + "0badcafe-16777217", "wb").write(whole); open(d + "0badcaff-16777218", "wb").write(whole[:-9] + b"\0" * 9)
    start(); comes_back("twice"); time.sleep(1); check(len(kept()) == 1, "one form, one file", os.listdir(d)); check(any("unreadable" in x for x in os.listdir(d)), "the damaged one is set aside", os.listdir(d))
    away(); time.sleep(1.5); check("Title" not in fields(), "and not once more"); [os.unlink(d + x) for x in os.listdir(d) if "unreadable" in x]

@each
def contacts(how):
    """A new contact, a changed one that somebody else changes meanwhile, and one that is deleted; with an address that is not finished"""
    a = app[0]; a.do("cmd new-contact", "wait 300", 'click "Name" text', f"type Eka {how}", 'click "Company" text', "type Mill", 'click "Notes" text', "type Tall", "wait 900")
    was = form(); ends(how); start(); comes_back(f"{how} contact", "Name"); a = app[0]; now = form(); a.shot(f"forms-contact-{how}"); check({k: now.get(k) for k in was} == was, f"{how}: every field", (was, now))
    check(not cards(f"Eka {how}"), f"{how}: not saved by itself"); a.do('click "Add contact" button'); same(lambda: len(cards(f"Eka {how}")), 1, f"{how}: added when it is asked for"); a.do("wait 3600")  # for 3 s after Save the form is still kept, until it is certainly written down
    c = cards(f"Eka {how}")[0]; a.do("cmd go-contacts", "wait 300", f'dclick "Eka {how}" listitem', "wait 400", 'click "Notes" text', "key ctrl+a", "type Very tall", "wait 900"); ends(how)
    ana.ask("ContactCard/set", update={c["id"]: {"phones": {"p": {"@type": "Phone", "number": "+995 599 1"}}}}); start(); comes_back(f"{how} contact changed", "Name"); a = app[0]
    until(lambda: any("599" in str(v) for v in fields().values()), 15); f = fields(); check(f.get("Notes") == "Very tall" and any("599" in str(v) for v in f.values()), f"{how}: mine and theirs", f)
    ends(how); ana.ask("ContactCard/set", destroy=[c["id"]]); start(); comes_back(f"{how} contact deleted", "Name"); a = app[0]; becomes(lambda: seen("Add contact", "button"), f"{how}: a new one now", 20); check(field("Notes") == "Very tall", f"{how}: with every word", fields()); away()

@each
def photo(how):
    """A photo that was fitted into the stamp, and not saved"""
    import struct, zlib
    w, h = 400, 480; part = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b)); f = DIR + "/face.png"
    open(f, "wb").write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(b"".join(b"\0" + bytes((x * 5 + y * k) & 255 for x in range(w) for k in (1, 2, 3)) for y in range(h)))) + part(b"IEND", b""))
    a = app[0]; a.do("cmd new-contact", "wait 300", 'click "Name" text', f"type Photo {how}", f'drop "Choose a photo" {f}'); becomes(lambda: seen("Fit the photo into the stamp"), "the photo is read", 20)
    a.do('click "Use this photo" button', "wait 900"); a.shot(f"forms-photo-{how}-was"); ends(how); start(); comes_back(f"{how} photo", "Name"); a = app[0]; a.do("wait 400"); a.shot(f"forms-photo-{how}")
    check(field("Name") == f"Photo {how}" and seen("Remove photo", "button"), f"{how}: with the photo", fields()); away()  # that it can be saved with it is another matter: defect 502

@each
def both_at_once(how):
    """An event and a contact, each left open in one of two runs: one after the other they come back"""
    large(f"First {how} tomorrow 9:00"); a = app[0]; a.do("wait 900"); d = a.home + "/data/fosta/letters/"; f = kept()[0]; whole = open(d + f, "rb").read(); away()
    a.do("cmd new-contact", "wait 300", 'click "Name" text', "type Second", "wait 900"); ends(how); open(d + "0badcafe-16777299", "wb").write(whole)
    start(); becomes(lambda: "Title" in fields() or "Name" in fields(), f"{how}: one of them"); time.sleep(1); f = fields(); check(("Title" in f) != ("Name" in f), f"{how}: not both on top of each other", f)
    ends(how); start(); until(lambda: "Title" in fields() or "Name" in fields(), 15); first = "Title" if "Title" in fields() else "Name"; check(len(kept()) == 2, f"{how}: ended once more, both are still kept", kept()); app[0].do("key esc", "wait 300", 'click "Leave" button')
    becomes(lambda: ("Name" if first == "Title" else "Title") in fields(), f"{how}: then the other", 10); away()

@test("407")
def without_the_server():
    """No connection at the start: it is back all the same, and saving waits like everything else"""
    large("Offline tomorrow 9:00"); app[0].do("wait 900"); app[0].kill(); server("stop"); app[0] = App("one"); comes_back("offline"); app[0].do('click "Create" button', "wait 500"); server("start")
    same(lambda: len(events(title="Offline")), 1, "saved when the server is there again", 60)
    i = make("Offline old"); edit("Offline old"); app[0].do('click "Notes" text', "type Kept", "wait 900"); app[0].kill(); server("stop"); app[0] = App("one"); comes_back("offline, an old one"); check(field("Notes") == "Kept" and seen("Save", "button"), "a change to one that is here", fields()); server("start"); ready(); away()

@test("407")
def the_same_name_and_time():
    """Beside one that has the same name, and for an event the same time: what was written comes back all the same"""
    t = "Lunch"; large(f"{t} tomorrow 13:00"); app[0].do('click "Create" button', "wait 700"); same(lambda: len(events(title=t)), 1, "one is there"); app[0].do("wait 3600")
    for mine in ("words", "nothing else"):
        large(f"{t} tomorrow 13:00"); a = app[0]
        if mine == "words": a.do('click "Place" text', "type Mtatsminda", 'click "Notes" text', "type Ask him for the seventeen signatures")
        a.do("wait 1200"); was = form(); ends("kill"); start(); comes_back(f"an event, {mine}"); check(form() == was, f"with {mine}", (was, form())); away()
    a = app[0]; a.do("cmd new-contact", "wait 300", 'click "Name" text', "type Nino Same", 'click "Notes" text', "type Tall", "wait 300", 'click "Add contact" button'); same(lambda: len(cards("Nino Same")), 1, "one of that name is there"); a.do("wait 3600")
    for mine in ("another company", "only the name"):
        a = app[0]; a.do("cmd new-contact", "wait 300", 'click "Name" text', "type Nino Same", *(['click "Company" text', "type Mill"] if mine == "another company" else []), "wait 1200")
        was = form(); ends("kill"); start(); comes_back(f"a contact, {mine}", "Name"); check(form() == was, f"with {mine}", (was, form())); away()

BACK = {"event": "The event you were writing is back. It is not saved yet.", "contact": "The contact you were writing is back. It is not saved yet."}
def guests_heard(t): return [x["subject"] for x in beka.emails() if t in x["subject"]]
def left_open(t):
    """The form of an event with a guest, and the program ends"""
    large(f"{t} tomorrow 15:00"); app[0].do('click "Guests" text', "type beka@example.org,", "wait 1200"); ends("kill"); app[0] = App("one"); return app[0]
def left_contact(name):
    app[0].do("cmd new-contact", "wait 300", 'click "Name" text', f"type {name}", "wait 1200"); ends("kill"); app[0] = App("one"); return app[0]

@test("407")
def not_over_a_letter():
    """Who has begun a letter by the time it comes back writes on; the Ctrl+Enter that sends the letter sends the letter, and only that. A message says what is there, and 'Open' brings it"""
    t = "Council"; a = left_open(t); a.do("cmd compose", "wait 100", "type dato@example.org", "key enter", 'click "Subject"', "type A letter", 'click "Letter" text', "type words"); becomes(lambda: seen(BACK["event"]), "a message says that it is there", 15); a.shot("forms-waits")
    a.do("wait 2500", "type and more"); check("Title" not in fields(), "it does not open over the letter", fields()); a.do("key ctrl+enter"); same(lambda: [x["subject"] for x in dato.emails() if x["subject"] == "A letter"], ["A letter"], "the letter is sent", 20)
    comes_back("when all is still"); a.do("key ctrl+enter", "wait 100", "key enter", "wait 100", "key space", "wait 100", "type xyz", "wait 100", "key delete", "wait 700"); check(field("Title") == t, "no key gets into it", fields()); time.sleep(4)
    check(not events(title=t) and not guests_heard(t), "nobody is invited by a key that was pressed for something else", guests_heard(t)); a.do("wait 1200", "key tab", "wait 200", 'click "Title" text', "key end", "type -two", "wait 1200"); check(field("Title") == t + "-two", "after Tab, or a click, it takes them", fields())
    ends("kill"); a = app[0] = App("one"); a.do("cmd compose", "wait 100", "type da"); becomes(lambda: seen(BACK["event"]), "said again at the next start", 15); a.do('click "Open" button'); comes_back("with Open"); a.do("key ctrl+enter"); same(lambda: len(events(title=t + "-two")), 1, "opened on purpose it takes every key"); a.do("wait 3500", 'click "Throw away" button', "wait 700")

@test("407")
def not_under_the_fingers():
    """While somebody types into the search, with the settings open, and in the middle of shortcuts; the same for a contact"""
    for kind, leave, name, title in (("event", left_open, "Quarry", "Title"), ("contact", left_contact, "Zaza Quarry", "Name")):
        a = leave(name); a.do("cmd search", "wait 100", "type qu"); becomes(lambda: seen(BACK[kind]), f"{kind}: said while somebody is searching", 15); a.do("wait 2500"); check(title not in fields(), f"{kind}: not over the search"); a.do("key esc", "wait 100", "key esc")
        comes_back(f"{kind} after the search", title); a.do("key ctrl+enter", "wait 200", "key enter", "wait 1500"); time.sleep(2); check(field(title) == name and not events(title=name) and not cards(name), f"{kind}: still open, not saved"); ends("kill")
        a = app[0] = App("one"); a.do("cmd settings"); time.sleep(4); check(title not in fields(), f"{kind}: not over the settings"); a.do("key esc"); comes_back(f"{kind} after the settings", title); a.do("cmd settings", "wait 500"); check(title not in fields(), f"{kind}: nobody had turned to it: it steps back for the settings"); check(len(kept()) == 1, f"{kind}: and stays on the disk", kept()); a.do("key esc"); comes_back(f"{kind} once more", title); ends("kill")
        a = app[0] = App("one")
        for _ in range(30): a.do("key j", "wait 150")
        check(title not in fields(), f"{kind}: not between two keys"); comes_back(f"{kind} after the keys", title); away()

@test("407")
def two_and_the_lock():
    """An event and a contact wait at once, and the lock is on"""
    t = "Both"; large(f"{t} tomorrow 9:00"); a = app[0]; a.do("wait 900"); d = a.home + "/data/fosta/letters/"; f = kept()[0]; whole = open(d + f, "rb").read(); away()
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Set a passphrase"', "type correct horse", "key tab", "type correct horse", "key enter", "wait 1500", "key esc", "wait 300")
    a.do("cmd new-contact", "wait 300", 'click "Name" text', "type Second", "wait 900"); ends("kill"); open(d + "0badcafe-16777299", "wb").write(whole)
    a = app[0] = App("one"); check(until(lambda: seen("Unlock"), 20), "it starts locked"); time.sleep(3); check(not seen(BACK["event"]) and not seen(BACK["contact"]), "nothing is said of them before the lock"); a.do("type correct horse", "key enter", "key ctrl+enter", "wait 100", "key enter")
    becomes(lambda: "Title" in fields() or "Name" in fields(), "one of them", 20); a.do("key ctrl+enter", "wait 100", "key enter", "wait 1500"); f = fields(); check(("Title" in f) != ("Name" in f), "not both", f); check(not events(title=t) and not cards("Second"), "nothing is saved"); first = "Title" if "Title" in f else "Name"
    a.do("key esc", "wait 300", 'click "Leave" button', "key ctrl+enter"); second = "Name" if first == "Title" else "Title"; comes_back("then the other", second); a.do("key ctrl+enter", "wait 1500"); time.sleep(2); check(second in fields() and not events(title=t) and not cards("Second"), "it is not saved by the keys that closed the first"); away()
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Change" button', "wait 300", "type correct horse", "key enter", "wait 1500"); check(not os.path.exists(a.home + "/data/fosta/lock"), "the lock is off again"); a.tell("key esc"); a.tell("wait 300")

@test("407")
def account_gone():
    """The account is taken away while the form lies on the disk: without any account it waits, and with another one it is a new event there"""
    large("Homeless tomorrow 9:00"); app[0].do("wait 900"); app[0].kill(); d = app[0].home + "/data/fosta/letters/"; f = kept()[0]; whole = open(d + f, "rb").read(); os.unlink(d + f)
    app[0] = a = App("one"); ready(); a.do("forget all", "wait 1500"); check(not a.model("none")["accounts"], "no account"); a.quit(); open(d + f, "wb").write(whole)
    app[0] = a = App("one"); time.sleep(3); check(kept() == [f], "it waits on the disk", kept()); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); becomes(lambda: seen("Open the inbox"), "beka is in", 20); a.do("wait 300"); a.tell('click "Open the inbox"')
    comes_back("another account"); a.shot("forms-homeless"); check(field("Title") == "Homeless", "with its words", fields()); check(not events(beka, "Homeless"), "and unsaved"); away()

names = sys.argv[1:]
code = kit.run(["begins"] + names if names else [])
if app[0] and app[0].p.poll() is None: app[0].quit()
sys.exit(code)
