"""1080: meetings by chance. From a seed ana, at two computers, changes a few meetings in any order, and undoes it; beka answers in Fosta, dato over JMAP, big by letters as Google
and Outlook write them. Beside it stands a plain list of what is true. Whenever it is quiet every guest knows from his letters alone, read by their numbers, what is true, had no letter
that says nothing new, the program has promised a letter exactly when one came, and the server and both computers show the same.
  RUN=meetings.py tests/app/withdraw.sh [seed:FIRST[:HOW MANY[:ROUNDS[:MEETINGS]]]] [only:N of the meetings] [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
args = sys.argv[1:]
import copy, itertools, random, uuid
import desks, kit
from kit import *
from desks import Desk, ana

beka, dato, big = Server("beka"), Server("dato"), Server("big")
ONE = os.environ.get("STALWART_IS") == "1"
HERE_, DAY = 4 * 3600, 86400  # Tbilisi, where the clocks never change
ALL = {"beka": beka, "dato": dato, "big": big}
VERBOSE = bool(os.environ.get("VERBOSE"))
mail = lambda who: f"{who}@example.org"
def wall(t): return time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(t + HERE_))
def at(s): return int(time.mktime(time.strptime(s[:19], "%Y-%m-%dT%H:%M:%S")) - time.timezone) - HERE_
def compact(t): return time.strftime("%Y%m%dT%H%M%S", time.gmtime(t + HERE_))
def say(t): return time.strftime("%d %H:%M", time.gmtime(t + HERE_))

# ── iCalendar, as a guest's program reads it ────────────────────
class Ev: pass
def stamp_of(params, v):
    t = [int(x) for x in re.match(r"(\d{4})(\d\d)(\d\d)(?:T(\d\d)(\d\d)(\d\d))?", v).groups(default=0)]
    import calendar
    return calendar.timegm((*t, 0, 0, 0)) - (0 if v.endswith("Z") else HERE_)  # the only zone there is in here; one without a zone would show as wrong
def ics(text):
    text = re.sub(r"\r?\n[ \t]", "", text); out, method, e, inside = [], "", None, []
    for line in text.splitlines():
        m = re.match(r'([A-Z0-9-]+)((?:;[^=:;]+=(?:"[^"]*"|[^:;"]*))*):(.*)$', line, re.I)
        if not m: continue
        name, params, v = m[1].upper(), dict(p.split("=", 1) for p in re.findall(r';([^=:;]+=(?:"[^"]*"|[^:;"]*))', m[2])), m[3]
        if name == "BEGIN":
            inside.append(v)
            if v == "VEVENT": e = Ev(); e.__dict__.update(uid="", seq=0, stamp=0, rid=None, start=0, end=0, title="", place="", rule="", out=set(), people={}, off=False, more=set()); out.append(e)
            continue
        if name == "END": inside.pop(); continue
        if name == "METHOD": method = v.upper()
        if not inside or inside[-1] != "VEVENT": continue
        words = v.replace("\\,", ",").replace("\\;", ";").replace("\\n", "\n").replace("\\\\", "\\")
        if name == "UID": e.uid = v
        elif name == "SEQUENCE": e.seq = int(v)
        elif name == "DTSTAMP": e.stamp = stamp_of(params, v)
        elif name == "DTSTART": e.start = stamp_of(params, v)
        elif name == "DTEND": e.end = stamp_of(params, v)
        elif name == "DURATION": h = re.match(r"P(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?)?", v); e.end = -(int(h[1] or 0) * DAY + int(h[2] or 0) * 3600 + int(h[3] or 0) * 60)
        elif name == "RECURRENCE-ID": e.rid = stamp_of(params, v)
        elif name == "SUMMARY": e.title = words
        elif name == "LOCATION": e.place = words
        elif name == "RRULE": e.rule = v
        elif name == "EXDATE": e.out |= {stamp_of(params, x) for x in v.split(",")}
        elif name == "RDATE": e.more |= {stamp_of(params, x) for x in v.split(",")}
        elif name == "STATUS": e.off = v.upper() == "CANCELLED"
        elif name == "ATTENDEE": e.people[v.lower().replace("mailto:", "").split("@")[0]] = params.get("PARTSTAT", "NEEDS-ACTION").upper()
        elif name == "ORGANIZER": e.organiser = v.lower().replace("mailto:", "").split("@")[0]
    for e in out: e.dur = -e.end if e.end < 0 else e.end - e.start
    return method, out
DAYS = ["MO", "TU", "WE", "TH", "FR", "SA", "SU"]
def expand(start, rule):  # what the rules of these tests give, by the clock of Tbilisi
    if not rule: return [start]
    r = dict(x.split("=", 1) for x in rule.split(";")); step = int(r.get("INTERVAL", 1)); count = int(r.get("COUNT", 0)); by = r.get("BYDAY", "").split(",") if r.get("BYDAY") else []
    until = stamp_of({}, r["UNTIL"]) if "UNTIL" in r else None
    if until and "T" not in r["UNTIL"]: until += DAY - 1
    out, d = [], start; first = (start + HERE_) // DAY; week = first - (first + 3) % 7
    for n in range(800):
        t = start + n * DAY; day = first + n; name = DAYS[(day + 3) % 7]
        if r["FREQ"] == "DAILY": fits = n % step == 0 and (not by or name in by)
        else: fits = (day - week) // 7 % step == 0 and (name in by if by else n % 7 == 0)
        if until and t > until: break
        if fits: out.append(t)
        if count and len(out) >= count: break
    return out
class Known:
    """What somebody knows who has only his letters: a series, and days of it that are different"""
    def __init__(self): self.head, self.days, self.seq = None, {}, -1
    def take(self, method, events):
        for e in sorted(events, key=lambda e: e.rid is not None):
            if method == "CANCEL" or e.off:
                if e.rid is None: self.head, self.days = None, {}
                else: self.days[e.rid] = None
            elif method == "REQUEST":
                if e.rid is None: self.head = e; self.days = {r: d for r, d in self.days.items() if d is None and r not in expand(e.start, e.rule)}
                else: self.days[e.rid] = e
    def view(self): return {x[:4]: x[4:] for x in self.all()}  # (start, minutes, title, place) -> (the day it is of, who else is asked)
    def all(self):  # each of them: two may lie at the same hour
        out, names = [], lambda e: tuple(sorted(set(e.people) - {"ana"}))
        if self.head:
            for t in {*expand(self.head.start, self.head.rule), *self.head.more} - self.head.out:
                if t not in self.days: out.append((t, self.head.dur // 60, self.head.title, self.head.place, t if self.head.rule else None, names(self.head)))
        for r, d in self.days.items():
            if d: out.append((d.start, d.dur // 60, d.title, d.place, r, names(d)))
        return out

# ── What is true ────────────────────────────────────────────────
class Day:
    def __init__(self, start, dur, title, place, who): self.start, self.dur, self.title, self.place, self.who = start, dur, title, place, who  # who: guest -> what he has said
    def says(self): return (self.start, self.dur, self.title, self.place)
    def tells(self): return (*self.says(), tuple(sorted(self.who)))
class Series:
    """One uid: its days by their number, and what they have in common"""
    def __init__(self, uid, base, days): self.uid, self.base, self.days, self.many = uid, base, days, len(days) > 1
class Meeting:
    """One, and what is split off it"""
    def __init__(self, n, seed):
        self.n, self.r, self.series, self.mark, self.uids = n, random.Random(f"{seed}/{n}"), [], 0, []
        self.said = {}       # (uid, number of the day, guest) -> {(start, dur): what he said last to that}
        self.left = set()    # (uid, guest): was taken out, or it was called off, after he had said no: nobody writes to him
        self.to_all = {}     # (uid, guest): what he said last to all of them, also to a day that was deleted then and is brought back
        self.no = set()      # (uid, guest): has said no to all of them, and was not asked anew since
        self.touched = set() # (uid, number, guest): asked anew since, or a change after which his answer may have gone
        self.single, self.log, self.ever, self.wrote, self.crossed, self.adopt, self.dead, self.series_too, self.round, self.race = set(), [], set(), {}, set(), False, False, True, 0, False
    def whole(self): return (copy.deepcopy(self.series), self.mark)

STATUS = {"NEEDS-ACTION": 0, "ACCEPTED": 1, "DECLINED": 2, "TENTATIVE": 3}
post = {}  # guest -> his letters
class World:
    def __init__(self, seed, rounds, count, only=None):
        self.r, self.m = random.Random(seed), [Meeting(i, seed) for i in range(count)]
        self.rounds, self.only, self.stack, self.back, self.marks = rounds, only, {A: [], B: []}, {A: [], B: []}, itertools.count(1)
        self.read = {}       # (guest, uid) -> ids of the letters read
        self.bad = self.torn = 0
W = None
A = B = C = None
broken = []

def deliver_reply(who, uid, seq, d, rid, status, style, title, place):
    """big's program writes: Google's way, or Outlook's"""
    s = ALL[who]; word = {1: "ACCEPTED", 2: "DECLINED", 3: "TENTATIVE"}[status]; u = lambda t: time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(t)); now = u(time.time())
    if style == "google":
        zone = ";TZID=Asia/Tbilisi:" if rid else ":"; when = compact if rid else u
        cal = ["BEGIN:VCALENDAR", "PRODID:-//Google Inc//Google Calendar 70.9054//EN", "VERSION:2.0", "CALSCALE:GREGORIAN", "METHOD:REPLY", "BEGIN:VEVENT", f"DTSTART{zone}{when(d[0])}", f"DTEND{zone}{when(d[0] + d[1] * 60)}", f"DTSTAMP:{now}",
               "ORGANIZER;CN=Ana Test:mailto:ana@example.org", f"UID:{uid}", f"ATTENDEE;CUTYPE=INDIVIDUAL;ROLE=REQ-PARTICIPANT;PARTSTAT={word};CN={mail(who)};X-NUM-GUESTS=0:mailto:{mail(who)}", *([f"RECURRENCE-ID;TZID=Asia/Tbilisi:{compact(rid)}"] if rid else []),
               f"CREATED:{now}", f"LAST-MODIFIED:{now}", f"LOCATION:{place}", f"SEQUENCE:{seq}", "STATUS:CONFIRMED", f"SUMMARY:{title}", "TRANSP:OPAQUE", "END:VEVENT", "END:VCALENDAR"]
    else:
        zone = ";TZID=Georgian Standard Time:"
        cal = ["BEGIN:VCALENDAR", "METHOD:REPLY", "PRODID:Microsoft Exchange Server 2010", "VERSION:2.0", "BEGIN:VTIMEZONE", "TZID:Georgian Standard Time", "BEGIN:STANDARD", "DTSTART:16010101T000000", "TZOFFSETFROM:+0400", "TZOFFSETTO:+0400", "END:STANDARD", "END:VTIMEZONE",
               "BEGIN:VEVENT", f"ATTENDEE;PARTSTAT={word};CN=Big Test:mailto:{mail(who)}", "COMMENT;LANGUAGE=en-US:\\n", f"UID:{uid}", *([f"RECURRENCE-ID{zone}{compact(rid)}"] if rid else []), f"SUMMARY;LANGUAGE=en-US:Re: {title}", f"DTSTART{zone}{compact(d[0])}", f"DTEND{zone}{compact(d[0] + d[1] * 60)}",
               "CLASS:PUBLIC", "PRIORITY:5", f"DTSTAMP:{now}", "TRANSP:OPAQUE", "STATUS:CONFIRMED", f"SEQUENCE:{seq}", f"LOCATION;LANGUAGE=en-US:{place}", "X-MICROSOFT-CDO-APPT-SEQUENCE:0", "X-MICROSOFT-CDO-BUSYSTATUS:BUSY", "X-MICROSOFT-CDO-INTENDEDSTATUS:BUSY", "END:VEVENT", "END:VCALENDAR"]
    body = "\r\n".join(cal) + "\r\n"
    raw = (f"From: Big Test <{mail(who)}>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {word.capitalize()}: {title}\r\nMessage-ID: <{uuid.uuid4()}@example.org>\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMIME-Version: 1.0\r\n"
           f"Content-Type: multipart/alternative; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{who} has answered.\r\n--b\r\nContent-Type: text/calendar; charset=utf-8; method=REPLY\r\nContent-Transfer-Encoding: 7bit\r\n\r\n{body}--b--\r\n")
    up = json.loads(s.http(s.session["uploadUrl"].replace("{accountId}", s.id), raw.encode(), "message/rfc822"))
    e = s.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {s.box(role="sent")["id"]: True}, "keywords": {"$seen": True}}})["created"]["i"]["id"]
    r = s.ask("EmailSubmission/set", create={"s": {"identityId": s.ask("Identity/get", ids=None)["list"][0]["id"], "emailId": e, "envelope": {"mailFrom": {"email": mail(who)}, "rcptTo": [{"email": "ana@example.org"}]}}})
    assert r.get("created"), r

# ── The server, day by day ──────────────────────────────────────
def on_day(e, t, v):  # the event e as it is on the day of t, with what is different then
    one = copy.deepcopy(e); one["start"] = wall(t)
    for k, x in v.items():
        *path, last = [p.replace("~1", "/").replace("~0", "~") for p in k.split("/")]; o = one
        for p in path: o = o.setdefault(p, {})
        if x is None: o.pop(last, None)
        else: o[last] = x
    who = {(p.get("calendarAddress") or "").lower().replace("mailto:", "").split("@")[0]: STATUS.get((p.get("participationStatus") or "needs-action").upper(), 0) for p in (one.get("participants") or {}).values()}
    h = re.match(r"P(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?)?", one.get("duration") or "PT0M"); minutes = int(h[1] or 0) * 1440 + int(h[2] or 0) * 60 + int(h[3] or 0)
    return None if one.get("status") == "cancelled" else (at(one["start"]), minutes, one.get("title") or "", " ".join(p.get("name") or "" for p in (one.get("locations") or {}).values()), {k: v for k, v in who.items() if k != "ana"})
def by_time(d): return (*d[:4], sorted(d[4].items()))  # two days can lie at the same hour
def on_server(s, uids):
    """What the server has: uid -> [(start, minutes, title, place, {guest: answer})], and the event itself. uids None: all"""
    out = {}
    for e in s.ask("CalendarEvent/get", ids=None)["list"]:
        if uids is not None and e.get("uid") not in uids: continue
        rule = e.get("recurrenceRule") or (e.get("recurrenceRules") or [None])[0]; text = ""
        if rule:
            text = f"FREQ={rule['frequency'].upper()};INTERVAL={rule.get('interval', 1)}" + (f";COUNT={rule['count']}" if rule.get("count") else "") + (f";BYDAY={','.join(d['day'].upper() for d in rule['byDay'])}" if rule.get("byDay") else "")
            if rule.get("until"): u = rule["until"]; text += ";UNTIL=" + (compact(at(u)) if not u.endswith("Z") else time.strftime("%Y%m%dT%H%M%SZ", time.strptime(u[:19], "%Y-%m-%dT%H:%M:%S")))
        over = {at(k): v for k, v in (e.get("recurrenceOverrides") or {}).items()}; days = []
        for t in sorted({*expand(at(e["start"]), text), *(k for k, v in over.items() if not v.get("excluded"))}):
            v = over.get(t, {})
            if v.get("excluded"): continue
            one = on_day(e, t, v)
            if one: days.append(one)
        out[e["uid"]] = (sorted(days, key=by_time), e)
    return out
def in_program(app, uid):
    ok, said = app.tell(f'do event-days "{uid}" {int(time.time()) - 5 * DAY} {int(time.time()) + 200 * DAY}')
    if not ok: raise RuntimeError(said)
    return sorted(((d["start"], (d["end"] - d["start"]) // 60, d["title"], d["place"], {k.split("@")[0]: v for k, v in d["guests"].items() if not k.startswith("ana@")}) for d in json.loads(said) if not d["off"]), key=by_time)

# ── The letters ─────────────────────────────────────────────────
class Letters:
    def __init__(self, who): self.s, self.seen, self.by = ALL[who], set(), {}
    def fetch(self):
        """What has come since: [(uid, method, sequence, events, id)]"""
        ids = [i for i in self.s.ask("Email/query", sort=[{"property": "receivedAt", "isAscending": True}], limit=5000)["ids"] if i not in self.seen]; new = []
        for i in range(0, len(ids), 50):
            for e in self.s.ask("Email/get", ids=ids[i:i + 50], properties=["id", "subject", "attachments", "from", "receivedAt", "mailboxIds"])["list"]:
                self.seen.add(e["id"])
                part = next((p for p in e["attachments"] if "calendar" in p["type"]), None)
                if not part or (e["from"] or [{}])[0].get("email") != "ana@example.org": continue
                method, events = ics(self.s.blob(part["blobId"]).decode())
                if not events: continue
                l = (events[0].uid, method, max(x.seq for x in events), events, e["id"], e["subject"]); self.by.setdefault(l[0], []).append(l); new.append(l)
        return new
# Of two with the same number and the same second, which left together, the one that calls something off counts as the last: they may come in any order, and that is the worst (1088)
def known(letters, who=None):  # useless: a letter that says nothing new. Not to one who is asked for single days only: to him Stalwart writes with every change of the series
    k = Known(); order = sorted(enumerate(letters), key=lambda x: (x[1][2], max(e.stamp for e in x[1][3]), x[1][1] == "CANCEL", x[0]))
    useless = []
    for _, l in order:
        had = k.view(); off = {e.rid for e in l[3] if not ONE and who and e.rid in k.days and k.days[e.rid] is None and who not in e.people}
        k.take(l[1], l[3])
        for r in off: k.days[r] = None  # he has heard that he is off that day, and 0.15 names it to him all the same, without him, when it writes about all of them (plain.py, a_day_that_he_is_off)
        if k.view() == had and k.head: useless.append(l)
    return k, useless
def words(l): return f"{l[1]} seq {l[2]} {l[5]!r} " + "; ".join(f"{'day ' + say(e.rid) + ' ' if e.rid else ''}{say(e.start)}+{e.dur // 60} {e.title!r} {e.place!r} {e.rule}{' without ' + ','.join(map(say, e.out)) if e.out else ''} {'OFF ' if e.off else ''}{e.people}" for e in l[3])
# ── What is done, in the program and in the list of the truth ───
# A step is a tuple, so that a play that went wrong can be read, played again, cut shorter and kept (STORIES):
#   (desk, "new", days from today, minutes after midnight, minutes, title, place, rule, guests)   (desk, "undo")   (desk, "redo")
#   (desk, "edit", series, day, scope, {title, place, by: seconds, minutes, add, drop})           (desk, "drop", series, day, scope)
#   (guest, "says", series, day or None, status, how)
#   (beka, "reads", series, status): answers the last invitation, whatever has come since           (desk, "race"): what follows is done by both at once
#   (desk, "torn", n): the n-th thing that is asked of the server from now on arrives and its answer does not, and then the line breaks, until the end of the round
#   (desk, "slow"): all that is said on the line takes .4 s longer, until the end of the round
#   (desk, "cut"): without a line until the end of the round     (desk, "quit"), (desk, "kill"): and started again
# scope 0: all, 1: only this one, 2: this and later ones; series: which of those that were split off, in their order
PLACES, NAMES = ["Hall", "Attic", "Room 5; left", "Garden, by the gate"], ["Regatta", "Choir", "Budget", "Reading", "Harvest"]
SCOPE = {1: "Only this one", 2: "This and later ones", 0: "All of them"}
def told(m, step, text):
    m.log.append((m.round, step, text))
    if VERBOSE: print(f"      M{m.n}  {step}  {text}", flush=True)
def pick(X, scope, asked):
    if asked: X.do(f'click "{SCOPE[scope]}" button', "wait 60")
class Gone(Exception): pass
def ask(X, command):
    ok, said = X.tell(command)
    if not ok: raise Gone(said)
    return said.split(" ")
def desk(name): return A if name == A.name else B
def new(m, step):
    name, _, days, minute, dur, title, place, rule, who = step; X = desk(name); start = (int(time.time() + HERE_) // DAY + days) * DAY + minute * 60 - HERE_
    rule = rule.replace("BYDAY=?", f"BYDAY={DAYS[((start + HERE_) // DAY + 3) % 7]}")
    said = X.do(f'do event-form "new" {start} ' + json.dumps({"title": title, **({"place": place} if place else {}), "minutes": dur, **({"rrule": rule} if rule else {}), "add": [mail(w) for w in who]})).split(" ")
    uid = said[3]; day = lambda t: Day(t, dur, title, place, {w: 0 for w in who})
    m.uids.append(uid); m.series.append(Series(uid, day(start), {i: day(t) for i, t in enumerate(expand(start, rule))}))
    told(m, step, f"from {say(start)}"); return int(said[0])
def deaf(m, s, k, d):  # who has said no hears nothing of what changes
    for g, st in d.who.items():
        if st == 2: m.left.add((s.uid, g))
def moved(m, s, k, d):  # another time: everybody is asked anew, and hears of it
    for g in d.who:
        d.who[g] = 0; m.touched.add((s.uid, k, g))
        if not any(x.who.get(g) == 2 for x in (s.base, *s.days.values())): m.left.discard((s.uid, g))
def edit(m, step):
    name, _, which, k, scope, ch = step; X = desk(name); s = m.series[which]; d = s.days[k]; add, drop = ch.get("add", []), ch.get("drop", [])
    form = {"scope": scope, **{x: ch[x] for x in ("title", "place", "minutes") if x in ch}, **({"start": d.start + ch["by"]} if "by" in ch else {}), "add": [mail(x) for x in add], "drop": [mail(x) for x in drop]}
    said = ask(X, f'do event-form "{s.uid}" {d.start} ' + json.dumps(form)); hears, asked, own = int(said[0]), said[1] == "1", said[2] == "1"
    if own: scope = 1
    pick(X, scope, asked); told(m, step, f"at {say(d.start)}{', a day of its own' if own else ''}, tells {hears}")
    base = d if own else s.base; to = {"title": ch.get("title", base.title), "place": ch.get("place", base.place), "dur": ch.get("minutes", base.dur)}; by = ch.get("by", 0); other = by or to["dur"] != base.dur
    if scope == 1:
        if not other: deaf(m, s, k, d)
        no = {g for g in drop if d.who.get(g) == 2}
        for g in d.who: m.touched.add((s.uid, k, g))
        d.start += by; d.title, d.place, d.dur = to["title"], to["place"], to["dur"]
        if other: moved(m, s, k, d)
        for g in add: d.who[g] = 0; m.touched.add((s.uid, k, g)); m.left.discard((s.uid, g))
        for g in drop: d.who.pop(g, None)
        for g in no: m.left.add((s.uid, g))
        s.many = s.many or not own
        return hears
    cut = scope == 2 and any(i < k for i in s.days)
    if cut:  # a series of its own from here on
        late = {i: x for i, x in s.days.items() if i >= k}; s.days = {i: x for i, x in s.days.items() if i < k}
        for x in late.values(): deaf(m, s, 0, x)
        n = Series(X.do('do event-last "-"'), copy.deepcopy(s.base), late); n.many = s.many; m.series.append(n); m.uids.append(n.uid); s = n
        for i, x in late.items():
            for g in x.who: m.touched.add((s.uid, i, g))
    was_no = {g for g in drop for x in s.days.values() if x.who.get(g) == 2}
    if other or cut: m.no -= {(s.uid, g) for g in ALL}
    old = s.base; s.base = Day(old.start + by, to["dur"], to["title"], to["place"], {g: 0 if other or cut else st for g, st in old.who.items()})
    for i, x in s.days.items():
        if not other: deaf(m, s, i, x)
        x.start += by
        x.title, x.place = (to["title"] if x.title == old.title else x.title), (to["place"] if x.place == old.place else x.place)
        longer = to["dur"] != old.dur and x.dur == old.dur
        if longer: x.dur = to["dur"]
        if by or longer or cut: moved(m, s, i, x)
    for x in (s.base, *s.days.values()):
        for g in add: x.who.setdefault(g, 0); m.left.discard((s.uid, g))
        for g in drop: x.who.pop(g, None)
    for g in was_no: m.left.add((s.uid, g))
    for i in s.days:
        for g in add: m.touched.add((s.uid, i, g))
    return hears
def drop(m, step):
    name, _, which, k, scope = step; X = desk(name); s = m.series[which]; d = s.days[k]
    hears, asked, series = ask(X, f'do event-drop "{s.uid}" {d.start} {scope}')
    if series == "1": pick(X, scope, asked == "1")
    elif asked == "1": X.do('click "Delete and tell the guests" button', "wait 60")
    told(m, step, f"at {say(d.start)}, tells {hears}")
    m.maybe |= ONE and scope == 1 and all(st == 2 for st in d.who.values())
    for i in [i for i in s.days if scope == 0 or i == k or (scope == 2 and i > k)]: deaf(m, s, i, s.days.pop(i))
    return int(hears)
def turn(w, step):
    """Undo, or Redo: of the last thing done here, whichever meeting it was about"""
    X, back = desk(step[0]), step[1] == "undo"; m, before, after = (w.stack if back else w.back)[X][-1]; is_, to = (after, before) if back else (before, after)
    hears, name = X.do(f'do undo-hears "{"back" if back else "again"}"').split(" ", 1)
    X.do("key ctrl+z" if back else "cmd redo", "wait 60")
    if hears != "0": X.do(f'click "{"Undo" if back else "Redo"} and tell the guests" button', "wait 60")
    (w.stack if back else w.back)[X].pop(); (w.back if back else w.stack)[X].append((m, before, after))
    if m.mark != is_[1]: m.adopt = True
    told(m, step, f"of {name!r}, tells {hears}" + (". It was changed elsewhere since: whatever comes of that is right, if all know it" if m.adopt else ""))
    now = {(s.uid, k): d for s in m.series for k, d in s.days.items()}
    m.series, m.mark = copy.deepcopy(to[0]), to[1]
    for s in m.series:
        for k, d in s.days.items():
            was = now.pop((s.uid, k), None)
            if was and was.says() != d.says() and was.says()[:2] == d.says()[:2]: deaf(m, s, k, was)
            for g in d.who:
                m.touched.add((s.uid, k, g))
                if not was and (s.uid, g) in m.no: m.left.add((s.uid, g)); continue  # a day comes back, and his no to all of them counts for it, too: Stalwart 1 does not write to him
                if was and was.start == d.start and was.dur == d.dur and g in was.who: d.who[g] = was.who[g]
                if (not was or was.start != d.start) and not (d.who[g] == 2 and not (was and g in was.who)): m.left.discard((s.uid, g))  # who had said no and was taken out has heard of neither
    for (uid, k), d in now.items():
        for g, st in d.who.items():
            if st == 2: m.left.add((uid, g))
    return int(hears)
def organise(w, m, step):
    before = m.whole(); X = desk(step[0])
    hears = {"new": new, "edit": edit, "drop": drop}[step[1]](m, step)
    m.series = [s for s in m.series if s.days]
    m.mark = next(w.marks); w.stack[X].append((m, before, m.whole())); w.back[X].clear()
    return hears
def knows(m, s, who):
    """What this guest has from his letters, if it is all that is true: only then he answers here"""
    k = known(post[who].by.get(s.uid, []), who)[0]
    return k if (s.uid, who) not in m.left and set(k.view()) == {d.says() for d in s.days.values() if who in d.who} else None
def answer(m, step):
    who, _, which, day, st, how = step; s = m.series[which]; ls = post[who].by[s.uid]; k = known(ls, who)[0]; d = s.days[day] if day is not None else None; rid = k.view()[d.says()][0] if d else None; hit = None if day is None else [day]; said = ""
    if how == "letter":
        l = ls[-1]; days = {e.rid for e in l[3]}; hit = None if None in days else [i for i, x in s.days.items() if who in x.who and k.view()[x.says()][0] in days]
        said = C.do(f'do letter-says "{l[4]}" {st}')
    elif how == "calendar":
        d = d or next(x for x in s.days.values() if who in x.who); rid = k.view()[d.says()][0]; hit = [i for i, x in s.days.items() if x is d] if rid in k.days else None
        ok, said = C.tell(f'do event-says "{s.uid}" {d.start} {st}')
        if not ok and m.race and "no such day" in said: return told(m, step, "it has moved in this very moment, and she knows: she says nothing")
        if not ok: raise RuntimeError(f"event-says {s.uid} {d.start}: {said}")
    elif how == "jmap":
        before = replies(who, s.uid)
        e = on_server(dato, {s.uid})[s.uid][1]; name = lambda ps: next((x for x, p in (ps or {}).items() if "dato@" in (p.get("calendarAddress") or "")), None)
        over = e.get("recurrenceOverrides") or {}; there = name(over.get(wall(rid), {}).get("participants")) if d and rid else None; path = f"participants/{there or name(e['participants'])}/participationStatus"; word = {1: "accepted", 2: "declined", 3: "tentative"}[st]
        change = {path: word} if not d or rid is None else {f"recurrenceOverrides/{wall(rid)}/{path if there else path.replace('/', '~1')}": word} if wall(rid) in over else {f"recurrenceOverrides/{wall(rid)}": {path: word}} if over else {"recurrenceOverrides": {wall(rid): {path: word}}}
        said = dato.ask("CalendarEvent/set", update={e["id"]: change}, sendSchedulingMessages=True).get("notUpdated") or ""
    else:
        head = k.head or next(e for e in k.days.values() if e)
        deliver_reply(who, s.uid, max(l[2] for l in ls), d.says() if d else (head.start, head.dur // 60), rid, st, how, d.title if d else head.title, d.place if d else head.place)
    told(m, step, said)
    if how == "jmap" and said: return
    if how == "jmap": m.wrote.update({(s.uid, i, who): before for i in s.days})
    if hit is None: m.to_all[(s.uid, who)] = st; (m.no.add if st == 2 else m.no.discard)((s.uid, who))
    for i, x in s.days.items():
        if who not in x.who or (hit is not None and i not in hit): continue
        me = (s.uid, i, who); had = m.said.setdefault(me, {}); own = k.view()[x.says()][0] in k.days or me in m.touched | m.single
        if hit: m.single.add(me)
        if own and hit is None: had[(x.start, x.dur)] = had.get((x.start, x.dur), set()) | {st}; m.touched.add(me)  # a day that stands for itself may go on standing so
        else: had[(x.start, x.dur)] = {st}; m.touched.discard(me)

# ── Any of it, by chance ────────────────────────────────────────
def alone(s): return [i for i, d in s.days.items() if sum(x.start == d.start for x in s.days.values()) == 1] or list(s.days)  # two at the same hour cannot be told apart from here
def any_change(m, X):
    r = m.r; there = [i for i, s in enumerate(m.series) if s.days]
    if not there:
        rule = r.choice(["", "", "FREQ=DAILY;COUNT=4", "FREQ=WEEKLY;COUNT=4", "FREQ=WEEKLY;BYDAY=?;COUNT=3", "FREQ=DAILY;INTERVAL=2;COUNT=3"]) if m.series_too else ""
        return (X.name, "new", r.randint(2, 6), r.randint(8, 18) * 60, r.choice([30, 60, 90]), f"{r.choice(NAMES)} {m.n}-{len(m.uids)}", r.choice(["", *PLACES]), rule, r.sample(list(ALL), r.choice([1, 1, 2, 3])))
    which = r.choice(there); s = m.series[which]; k = r.choice(alone(s)); d = s.days[k]; many = len(s.days) > 1 or s.many
    if r.random() < .15: return (X.name, "drop", which, k, r.choice([0, 1, 1, 2]) if many else 0)
    scope = r.choice([0, 0, 1, 1, 2]) if many else 0; ch = {}
    for what in r.sample(["title", "place", "by", "by", "minutes", "add", "drop"], r.choice([1, 1, 1, 2, 3])):
        if what == "place": ch["place"] = r.choice([p for p in PLACES if p != d.place])
        if what == "by": ch["by"] = r.choice([-3600, 3600, 5400, 7200] + [DAY, -DAY + 1800] * (scope != 1))
        if what == "minutes": ch["minutes"] = r.choice([x for x in (30, 45, 60, 90) if x != d.dur])
        if what == "add" and len(d.who) < 3: ch["add"] = [r.choice([g for g in ALL if g not in d.who])]
        if what == "drop" and d.who and (len(d.who) > 1 or r.random() < .4): ch["drop"] = [r.choice(sorted(d.who))]
    return (X.name, "edit", which, k, scope, ch or {"title": f"{r.choice(NAMES)} {m.n}-{r.randint(10, 99)}"})
def any_answer(m):
    r = m.r; which = r.choice([i for i, s in enumerate(m.series) if s.days]); s = m.series[which]; all_ = sorted({g for d in s.days.values() for g in d.who})
    who = r.choice(all_) if all_ else None; k = knows(m, s, who) if who else None
    if not k: return None
    st, day = r.choice([1, 1, 1, 2, 3]), r.choice([i for i in alone(s) if who in s.days[i].who] or [None])
    if day is None: return None
    one = k.head is None or (k.head.rule and r.random() < .5)
    if who == "dato" and not one and any(k.days.values()): return None  # his own Stalwart 1 then says no for a day of his that stands for itself: nothing that ana could do (plain.py, yes_to_all)
    if who == "dato" and (st == s.base.who.get(who) if one else any(x[0] == s.uid and x[2] == who for x in m.single)): return None  # a day of his that says the same as all others is forgotten by Stalwart, and it writes that he declines it
    how = {"beka": r.choice(["letter", "calendar"]), "dato": "jmap", "big": r.choice(["google", "outlook"])}[who]
    if who == "beka":
        if not k.head: how = "letter"
        if how == "letter" and post[who].by[s.uid][-1][1] != "REQUEST":
            if not k.head: return None
            how = "calendar"
    return (who, "says", which, None if how == "letter" or (how != "calendar" and not one) else day, st, how)

# ── Is it so ────────────────────────────────────────────────────
def shows(days): return "; ".join(f"{say(d[0])}+{d[1]} {d[2]!r} {d[3]!r} {d[4] if len(d) > 4 else ''}" for d in days)
def truth(m): return {(s.uid, g): sorted(d.tells() for d in s.days.values() if g in d.who) for s in m.series for g in ALL if any(g in d.who for d in s.days.values())}
def look(w, m, server, claims):
    """What does not fit, as words; nothing when all is well"""

    if m.race: m.ever |= {(u, g) for u in m.uids for g in ALL}; m.crossed |= set(m.uids)  # of two who change the same one says nothing new; and the letters of two computers may overtake each other on their way into beka's calendar
    m.ever |= m.left  # who has said no has not heard that it was called off, and hears again when it is back
    bad = []; A_, B_ = [{u: in_program(X, u) for u in m.uids} for X in (A, B)]
    for u in m.uids:
        there = server.get(u, ([], None))[0]
        for X, has in ((A, A_), (B, B_)):
            if has[u] != there: bad.append(f"{X.name} shows other than the server {u[:4]}: {shows(has[u])}  ·  server: {shows(there)}")
    if m.adopt or m.race:
        if bad or w.busy: return bad or ["it is not over yet"]
        adopt(m, server)
    for s in m.series:
        there = server.get(s.uid, ([], None))[0]; want = sorted(s.days.items(), key=lambda x: x[1].tells())
        if [d[:4] for d in there] != [d.says() for _, d in want] or [set(d[4]) for d in there] != [set(d.who) for _, d in want]: bad.append(f"the server has other than was done {s.uid[:4]}: {shows(there)}  ·  true: {shows([(*d.says(), d.who) for _, d in want])}  ·  days there: {json.dumps(((server.get(s.uid) or (0, {}))[1] or {}).get('recurrenceOverrides'))}"); continue
        def wrong(d, k):
            out = []
            for g, st in d[4].items():
                may = m.said.get((s.uid, k, g), {}).get(d[:2], set())
                if st and st not in may and not m.race and not ((s.uid, k, g) not in m.said and m.to_all.get((s.uid, g)) == st): out.append(f"{g} stands on {st} at {say(d[0])} {s.uid[:4]}, which he never said to that time (last {may or 'nothing'})")
                if not st and may and (s.uid, k, g) not in m.touched and not (g == "dato" and replies(g, s.uid) <= m.wrote.get((s.uid, k, g), 0)): out.append(f"the answer {may} of {g} to {say(d[0])} {s.uid[:4]} is not there")
            return out
        for _, group in itertools.groupby(zip(there, want), key=lambda p: p[1][1].tells()):  # days that lie at the same hour and say the same: one of them each, in whichever order
            days, keys = zip(*group); bad += min(([w for d, (k, _) in zip(days, order) for w in wrong(d, k)] for order in itertools.permutations(keys)), key=len)
    gone = [u for u in m.uids if u not in [s.uid for s in m.series]]
    for u in gone:
        if server.get(u, ([],))[0]: bad.append(f"{u[:4]} is gone and still on the server: {shows(server[u][0])}")
    for g in ALL:
        for u in m.uids:
            s = next((s for s in m.series if s.uid == u), None); true = sorted(d.tells() for d in s.days.values() if g in d.who) if s else []
            k, useless = known(post[g].by.get(u, []), g); single = not k.head and any(k.days.values())  # as his server Stalwart keeps the first of them only, and does not hear that all is off
            refused = {t for (x, _, w), said in m.said.items() if (x, w) == (u, g) for t, st in said.items() if 2 in st}  # a day to which he alone was asked, and said no: when it moves he hears of the new one only, and that he does not come to the old one he knows
            has = sorted(d for x in k.all() if (d := (*x[:4], x[5])) in true or x[:2] not in refused)
            if has != true and (u, g) not in m.left: bad.append(f"{g} knows from his letters {u[:4]}: {shows(has) or 'nothing'}  ·  true: {shows(true) or 'nothing'}")
            for l in useless:
                if (u, g) not in m.ever: bad.append(f"{g} got a letter that says nothing new {u[:4]}: {words(l)}")
            if g == "beka" and u not in m.crossed and (u, g) not in m.left and not single and (k.head or not any(e.rid for x in post[g].by.get(u, []) for e in x[3])):
                has = sorted((*d[:4], tuple(sorted(d[4]))) for d in in_program(C, u))
                if has != true: bad.append(f"beka's Fosta shows {u[:4]}: {shows(has) or 'nothing'}  ·  true: {shows(true) or 'nothing'}")
    # Changed and changed back while it waited: that goes as one, and nobody has anything to hear of (988). A day goes to which all have said no: 0.15 tells them, and 1 does not (1095)
    if claims is not None and claims[0] != claims[1] and not (claims[0] and (truth(m) == m.began or m.maybe)):
        bad.append(f"the program {'promised a letter, and none came' if claims[0] else 'promised no letter, and one came'}")
    return bad
def replies(who, uid):
    """How many answers of his ana has got: now and then Stalwart writes none for dato"""
    return sum(1 for e in ana.emails(full=True) if (e["from"] or [{}])[0].get("email") == mail(who) for p in e["attachments"] if "calendar" in p["type"] and f"UID:{uid}".encode() in ana.blob(p["blobId"]).replace(b"\r\n ", b""))
def adopt(m, server):
    """What came of it is from now on what is true"""
    m.adopt = False; m.series, m.mark, m.uids = [], next(W.marks), list(dict.fromkeys(m.uids))  # "this and later ones" of what has just moved can mean all of them: then it is the same one
    m.left |= {(u, g) for (u, i, g), said in m.said.items() if any(2 in x for x in said.values())}  # who may have said no in between has heard nothing of what came after it
    for u in m.uids:
        days, e = server.get(u, ([], None))
        if not days: continue
        rule = bool(e.get("recurrenceRule") or e.get("recurrenceRules")); whole = on_day(e, at(e["start"]), {}); s = Series(u, Day(*whole[:4], dict(whole[4])), {i: Day(*d[:4], dict(d[4])) for i, d in enumerate(days)}); s.many = rule; m.series.append(s)
        for i, d in enumerate(days):
            for g, st in d[4].items(): m.said[(u, i, g)] = {d[:2]: {st}} if st else {}; m.touched.add((u, i, g))

# ── The play ────────────────────────────────────────────────────
def restart(w, step):
    X = desk(step[0])
    getattr(X, step[1])(); X.start(X.line.how == "on"); w.stack[X].clear(); w.back[X].clear()
def by_seed(w, n):
    """One round of it: everything that is done before it is quiet again"""
    cut = w.r.choice((A, B)) if w.r.random() < .15 else None; busy = set()
    if cut: yield None, (cut.name, "cut")
    for X in (A, B):
        for step, l, chance in (("undo", w.stack, .35), ("redo", w.back, .5)):
            if w.r.random() < chance and l[X] and not l[X][-1][0].dead and l[X][-1][0].n not in busy: m = l[X][-1][0]; busy.add(m.n); yield m, (X.name, step)
    for m in w.r.sample(w.m, len(w.m)):
        if m.n in busy or m.dead or (w.only is not None and m.n != w.only) or m.r.random() < .1: continue
        if any(s.days for s in m.series) and m.r.random() < .4:
            step = any_answer(m)
            if step: yield m, step
            continue
        if any(s.days for s in m.series) and m.r.random() < .12:
            steps = [any_change(m, X) for X in m.r.sample((A, B), 2)]
            if m.r.random() < .5: steps.insert(m.r.randrange(3), any_answer(m))
            yield m, (A.name, "race")
            for step in steps:
                if step: yield m, step
            continue
        X = m.r.choice((A, B)); yield m, any_change(m, X)
        while m.r.random() < .15: yield m, any_change(m, X)
    for X in (A, B):
        if w.r.random() < .08: yield None, (X.name, w.r.choice(("quit", "kill")))
def by_story(stories): # each its own meeting, a list of rounds; what a round asks of one is done without a pause, so that Undo finds it
    def moves(w, n):
        for m, (_, story) in zip(w.m, stories):
            for step in story[n] if n < len(story) and not m.dead else (): yield (m if step[1] not in ("cut", "slow", "torn", "quit", "kill") else None), step
    return moves
def quiet(w, hears):
    """Until all is as it should be, and stays so for two seconds; else what is wrong with each meeting"""
    came, end, calm = {}, time.time() + 60 * SLOW, 0
    while True:
        for g in ALL:
            for l in post[g].fetch(): came.setdefault(l[0], []).append((g, l))
        server, what, still = on_server(ana, None), {}, [X.name for X in (A, B) if X.a.pending()]; w.busy = bool(still)
        for m in w.m:
            if m.dead or not m.uids: continue
            bad = look(w, m, server, None if m.race else (bool(hears.get(m.n)), any(u in came for u in m.uids)))
            if bad: what[m.n] = bad
        calm = 0 if what or still else calm + 1
        if calm >= 3 or time.time() > end: break
        time.sleep(.6)
    if VERBOSE: [print(f"      M{m.n}    {g} < {words(l)}", flush=True) for m in w.m for u in m.uids for g, l in came.get(u, [])]
    if still: what[-1] = [f"{still} still has something to send"]
    for m in w.m:  # what a guest has said is what stands there now
        if m.race and m.n not in what: adopt(m, server)  # an answer to what it was before may have come later still, and counts (990)
        for s in m.series:
            days, e = server.get(s.uid, ([], {})); at_ = {(p.get("calendarAddress") or "").lower().replace("mailto:", "").split("@")[0]: STATUS.get((p.get("participationStatus") or "").upper(), 0) for p in (e.get("participants") or {}).values()}
            s.base.who = {g: at_.get(g, 0) for g in s.base.who}
            for d, x in zip(sorted(days, key=by_time), sorted(s.days.values(), key=lambda d: d.tells())): x.who = {g: d[4].get(g, 0) for g in x.who}
    return what
def report(m, what):
    print(f"    meeting {m.n} went wrong, round {m.round}: [" + ", ".join(f"[{', '.join(str(x[1]) for x in some)}]" for _, some in itertools.groupby(m.log, lambda x: x[0])) + "]", flush=True)
    for n, step, text in m.log: print(f"      {n}  {step}  {text}")
    for g in ALL:
        for l in [l for u in m.uids for l in post[g].by.get(u, [])]: print(f"      {g} < {words(l)}")
    for e in ana.emails(full=True):  # the answers, as they came
        for part in e["attachments"]:
            method, events = ics(ana.blob(part["blobId"]).decode()) if "calendar" in part["type"] else ("", [])
            if method == "REPLY" and events and events[0].uid in m.uids: print(f"      ana < {e['from'][0]['email']} {words((events[0].uid, method, events[0].seq, events, 0, e['subject']))}")
    for b in what: print(f"      !! {b[:900]}", flush=True)
    if any("shows other than the server" in b for b in what):
        for X in (A, B): print(f"      {X.name} has", json.dumps([e for e in X.a.json("calendar")["events"] if e["uid"] in m.uids]))
        print("      the server has", json.dumps([{k: v for k, v in e.items() if k in ("uid", "id", "start", "timeZone", "recurrenceRule", "recurrenceRules", "recurrenceOverrides", "participants")} for _, e in on_server(ana, m.uids).values()]))
def play(name, rounds, count, moves, only=None, series=True):
    global W
    w = W = World(name, rounds, count, only); wrong = []
    for m in w.m: m.series_too = series
    for n in range(rounds):
        hears = {}
        if VERBOSE: print(f"    round {n}", flush=True)
        for m in w.m: m.round, m.race, m.maybe, m.began = n, False, False, truth(m)
        for m, step in moves(w, n):
            if m is None:
                if VERBOSE: print(f"      {step}", flush=True)
                for x in w.m: x.log.append((n, step, ""))
                if step[1] == "cut": desk(step[0]).line.set("cut")
                elif step[1] == "slow": desk(step[0]).line.set(.4)
                elif step[1] == "torn": desk(step[0]).line.set((step[2], .5, True)); desk(step[0]).torn = True
                else: restart(w, step)
            elif step[1] == "race": m.adopt = m.race = True; m.before = m.whole()[0]; told(m, step, "both computers at once, and a guest: what comes of it nobody knows, but all have to know the same")
            elif step[1] == "says" and not m.race: answer(m, step)
            elif step[1] == "reads": l = [l for l in post[step[0]].by[m.uids[step[2]]] if l[1] == "REQUEST"][-1]; told(m, step, C.do(f'do letter-says "{l[4]}" {step[3]}'))
            elif m.race:
                m.series = copy.deepcopy(m.before)  # each knows only what was there before
                try: (answer if step[1] == "says" else lambda m, step: organise(w, m, step))(m, step)
                except (Gone, KeyError, StopIteration) as e: told(m, step, f"{e}")
            else: hears[m.n] = hears.get(m.n, 0) | (turn(w, step) if step[1] in ("undo", "redo") else organise(w, m, step))
        for X in (A, B):
            if getattr(X, "torn", False):
                X.torn = False
                until(lambda: X.line.how == "cut" or not X.a.pending(), 8); w.torn += X.line.how == "cut"  # else so many things were not asked for, and nothing broke
            if X.line.how != "on": time.sleep(.5); X.line.set("on")
        what = quiet(w, hears)
        for m in w.m:
            if m.n in what: m.dead = True; report(m, what[m.n]); wrong.append((name, n, m.n, what[m.n][0]))
        if -1 in what: print("    " + what[-1][0], flush=True)
    broken.extend(wrong)
    check(not wrong, f"{name}: {rounds} rounds with {count} meetings", wrong)

@test("1080")
def begins():
    global A, B, C
    A, B = Desk("left"), Desk("right"); desks.A, desks.B = A, B
    C = App("beka", size="1300x1100"); C.do('expect "Welcome to Fosta"'); sign_in(C, "beka"); becomes(lambda: C.tell('expect "Open the inbox"')[0], "beka is in", 20); C.do("wait 300", 'click "Open the inbox"', "wait 500")
    for X in (A, B): X.do("cmd go-calendar", "wait 300"); until(lambda: X.a.json("calendar")["calendars"], 20)
    for g in ALL: post[g] = Letters(g)

DAILY, BOTH = "FREQ=DAILY;COUNT=4", ["dato", "big"]
def first(who, rule="", place="Hall"): return [("left", "new", 3, 600, 60, "Story", place, rule, who)]
ALONE = True  # a play for itself: Undo in a later round takes back what was done last, whichever meeting it was about
STORIES = [
    ("1080: changed and called off at once: beka's server puts in last what comes last", [first(["beka"]), [("right", "cut"), ("right", "edit", 0, 0, 0, {"title": "Tale"}), ("right", "edit", 0, 0, 0, {"place": "Attic"}), ("right", "drop", 0, 0, 0)]]),
    ("1081: big has said no; it moves, and is moved back by Undo", [first(["big"]), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 0, 0, {"by": 86400}), ("left", "undo")]]),
    ("1082: taken off one day of a series", [first(BOTH, DAILY), [("left", "edit", 0, 1, 1, {"drop": ["big"], "by": 5400})]]),
    ("1082: the only guest is taken off one day", [first(["dato"], DAILY), [("right", "edit", 0, 2, 1, {"drop": ["dato"]})]]),
    ("1083: without a line it is changed, called off and brought back", [first(BOTH), [("right", "cut"), ("right", "edit", 0, 0, 0, {"title": "Tale"}), ("right", "edit", 0, 0, 0, {"by": 3600}), ("right", "edit", 0, 0, 0, {"minutes": 30}), ("right", "drop", 0, 0, 0), ("right", "undo")]]),
    ("1084: yes to one day, then to all; another day goes", [first(BOTH, DAILY), [("big", "says", 0, 2, 1, "google")], [("big", "says", 0, None, 1, "outlook")], [("left", "drop", 0, 1, 1)]]),
    ("1085: this and later ones, from the first day that is left", [first(BOTH, DAILY), [("left", "drop", 0, 0, 1)], [("left", "edit", 0, 1, 2, {"by": 3600})]]),
    ("1086: a day to which nobody is asked any more moves", [first(["big"], DAILY), [("left", "edit", 0, 0, 1, {"drop": ["big"]})], [("right", "edit", 0, 0, 1, {"by": 3600})]]),
    ("1087: dato is asked to one day only, and all of them move", [first(["big"], DAILY), [("left", "edit", 0, 2, 1, {"add": ["dato"]})], [("right", "edit", 0, 0, 0, {"by": 3600})]]),
    ("1087: a new series begins before the only day of dato's", [first(["big"], DAILY), [("left", "edit", 0, 2, 1, {"add": ["dato"]})], [("right", "edit", 0, 1, 2, {"place": "Attic"})]]),
    ("1091: beka has said no to all, and was asked anew for one day; another day goes", [first(["beka"], DAILY), [("beka", "says", 0, None, 2, "letter")], [("left", "edit", 0, 0, 1, {"minutes": 30})], [("left", "drop", 0, 1, 1)]]),
    ("1089: beka says yes to the invitation when it has been called off already", [first(["beka"]), [("right", "drop", 0, 0, 0)], [("beka", "reads", 0, 1)]]),
    ("1099: nobody is asked to a series, one day is another, and big is asked to that", [first([], DAILY), [("left", "edit", 0, 1, 1, {"by": 5400})], [("right", "edit", 0, 1, 1, {"add": ["big"]})], [("right", "edit", 0, 1, 1, {"place": "Attic"})]]),
    ("1105: one day moves, gets another place, and all of them another name", [first(BOTH, DAILY), [("left", "edit", 0, 1, 1, {"by": 5400})], [("right", "edit", 0, 1, 1, {"place": "Attic"}), ("right", "edit", 0, 2, 1, {"minutes": 30})], [("left", "edit", 0, 0, 0, {"title": "Tale"})]]),
    ("1092: big has said no to all, then one day gets another place", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 1, 1, {"place": "Attic"})]]),
    ("1092: and a new series begins", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 2, 2, {"place": "Attic"})]]),
    ("1092: and it is called off, and brought back", [first(["big"]), [("big", "says", 0, None, 2, "google")], [("left", "drop", 0, 0, 0)], [("left", "undo")]], ALONE),
    ("1092: and one day is, too", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "drop", 0, 1, 1)], [("left", "undo")]], ALONE),
    ("1095: the only guest has said no to one day, and that day goes", [first(["big"], DAILY), [("big", "says", 0, 1, 2, "google")], [("left", "drop", 0, 1, 1)]]),
    ("1095: he and somebody else", [first(["big", "beka"], DAILY), [("big", "says", 0, 1, 2, "google")], [("left", "drop", 0, 1, 1)]]),
    ("1092: and Undo of that", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 1, 1, {"place": "Attic"})], [("left", "undo")]], ALONE),
    ("1097: big has said yes, is taken off one day, and Undo", [first(BOTH, DAILY), [("big", "says", 0, None, 1, "google")], [("left", "edit", 0, 1, 1, {"drop": ["big"]})], [("left", "undo")]], ALONE),
    ("1097: big has said no to all; one day moves, and is moved back by Undo", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 1, 1, {"by": 5400})], [("left", "undo")]], ALONE),
    ("1097: and has said no to that hour, too", [first(["big"], DAILY), [("big", "says", 0, None, 2, "google")], [("left", "edit", 0, 1, 1, {"by": 5400})], [("big", "says", 0, 1, 2, "google")], [("left", "undo")]], ALONE),
    ("1104: another computer calls off what was just made here; Undo, and Redo", [first(["beka", "big"]), [("right", "drop", 0, 0, 0)], [("left", "undo")], [("left", "redo")]], ALONE),
    ("1088: dato is asked to one day, then to all, and Undo", [first(["big"], DAILY), [("left", "edit", 0, 2, 1, {"add": ["dato"]})], [("left", "edit", 0, 0, 0, {"add": ["dato"]})], [("left", "undo")]], ALONE),
    ("1088: and beka", [first(["big"], DAILY), [("left", "edit", 0, 2, 1, {"add": ["beka"]})], [("left", "edit", 0, 0, 0, {"add": ["beka"]})], [("left", "undo")]], ALONE),
    ("7006: a day to which nobody is asked any more goes, and comes back", [first(["big"], DAILY), [("left", "edit", 0, 1, 1, {"drop": ["big"]})], [("left", "drop", 0, 1, 1)], [("left", "undo")]], ALONE),
    ("988: a day moves and is moved back without a line, another goes and comes back", [first(["big", "beka"], DAILY), [("big", "says", 0, None, 1, "google")], [("right", "cut"), ("right", "edit", 0, 1, 1, {"by": 5400}), ("right", "undo"), ("right", "drop", 0, 2, 1), ("right", "undo")]], ALONE),
    ("53004: beka has said no to all; a day goes, and comes back", [first(["beka", "big"], DAILY), [("left", "drop", 0, 3, 1)], [("beka", "says", 0, 0, 2, "calendar")], [("left", "undo")]], ALONE),
    ("5304: beka has said no to all, dato is taken off one day, and says yes to all", [first(["dato", "big", "beka"], DAILY), [("beka", "says", 0, 0, 2, "calendar")], [("right", "edit", 0, 1, 1, {"drop": ["dato"]})], [("dato", "says", 0, None, 1, "jmap")]]),
    ("53013: a day moves while nobody is asked, and somebody is asked again", [first(["big"], DAILY), [("right", "edit", 0, 0, 0, {"drop": ["big"]})], [("left", "edit", 0, 3, 1, {"by": 3600})], [("right", "edit", 0, 0, 0, {"add": ["big"]})]]),
    ("3118: big says yes to all, beka too, when a day has moved, and Undo of that", [first(["big", "beka"], DAILY), [("big", "says", 0, None, 1, "google")], [("right", "edit", 0, 1, 1, {"by": 7200})], [("beka", "says", 0, 0, 1, "calendar")], [("right", "undo")]], ALONE),
    ("3118: beka is asked to one day only; all of them get another place, and dato", [first(["big"], DAILY), [("right", "edit", 0, 2, 1, {"add": ["beka"]})], [("left", "edit", 0, 0, 0, {"place": "Attic"}), ("left", "edit", 0, 0, 0, {"add": ["dato"]}), ("left", "kill")]]),
    ("1108: beka is taken off a day, dato asked to it, and big answers for it", [first(["beka", "big"], DAILY), [("left", "edit", 0, 1, 1, {"drop": ["beka"]})], [("left", "edit", 0, 1, 1, {"add": ["dato"]})], [("big", "says", 0, 1, 1, "google")], [("left", "edit", 0, 1, 1, {"place": "Attic"})]]),
    ("53013: all of them move a day on, and elsewhere a new series begins with the second", [first(["big"], DAILY), [("left", "cut"), ("left", "race"), ("right", "edit", 0, 1, 0, {"place": "Attic", "by": 86400}), ("left", "edit", 0, 1, 2, {"add": ["dato"]})]]),
    ("53012: a day changes without a line, and the series is called off elsewhere", [first(BOTH, DAILY), [("right", "cut"), ("left", "race"), ("left", "drop", 0, 0, 0), ("right", "edit", 0, 1, 1, {"place": "Attic"})]]),
    ("3104: beka says no to all, big answers for one day, beka says maybe to all", [first(["beka", "big"], DAILY), [("beka", "says", 0, 2, 2, "calendar")], [("big", "says", 0, 3, 3, "google")], [("beka", "says", 0, 1, 3, "calendar")]]),
    ("3104: beka is taken off all of them, and elsewhere a day gets another place", [first(["beka", "big"], DAILY), [("left", "cut"), ("left", "race"), ("right", "edit", 0, 2, 0, {"drop": ["beka"]}), ("left", "edit", 0, 1, 1, {"minutes": 45, "place": "Attic"})]]),
    ("3104: the other way round", [first(["beka", "big"], DAILY), [("right", "cut"), ("left", "race"), ("right", "edit", 0, 2, 0, {"drop": ["beka"]}), ("left", "edit", 0, 1, 1, {"minutes": 45, "place": "Attic"})]]),
    ("7023: dato is taken off one day, and says yes to all before he hears of it", [first(BOTH, DAILY), [("left", "race"), ("left", "edit", 0, 3, 1, {"drop": ["dato"]}), ("dato", "says", 0, None, 1, "jmap")]]),
    ("3103: all of them move, and elsewhere somebody is asked to one day", [first(["big", "beka"], DAILY), [("left", "cut"), ("left", "race"), ("right", "edit", 0, 0, 0, {"by": 7200, "drop": ["big"]}), ("left", "edit", 0, 1, 1, {"add": ["dato"]})]]),
    ("3103: the other way round", [first(["big", "beka"], DAILY), [("right", "cut"), ("left", "race"), ("right", "edit", 0, 0, 0, {"by": 7200, "drop": ["big"]}), ("left", "edit", 0, 1, 1, {"add": ["dato"]})]]),
]
@test("1080", "1081", "1082", "1083", "1084", "1085", "1086", "1087", "1088", "1089", "1091", "1092", "1097", "1099", "1104", "1105")
def stories():
    """What came to light by chance, each in as few steps as it takes"""
    mine = part([x for x in STORIES if not any(a.startswith("story:") for a in args) or any(a == "story:" + x[0][:len(a) - 6] for a in args)]) if not os.environ.get("STORY") else [("yours", eval(os.environ["STORY"]))]
    many = [x for x in mine if len(x) == 2]
    if many: play("the stories", max(len(x[1]) for x in many), len(many), by_story(many))
    for x in mine:
        if len(x) == 3: play(x[0], len(x[1]), 1, by_story([x[:2]]))

@test("988")
def deleted_after_all():
    """Made and deleted without a line, and the program ends before there is one again: nobody ever hears of it. Changed and deleted: that it is off, and nothing else"""
    edits = [("right", "edit", 0, 0, 0, {"title": f"Tale {n}"}) for n in range(40)]; fresh = ("right", *first(["beka", "big"])[0][1:])
    for end in ("kill", "quit"):
        play(f"deleted, {end}", 2, 3, by_story([("988", [[], [("right", "cut"), fresh, ("right", "drop", 0, 0, 0), ("right", end)]]), ("988", [[], [("right", "cut"), fresh, *edits, ("right", "drop", 0, 0, 0)]]), ("988", [first(["beka", "big"]), [("right", "cut"), *edits, ("right", "drop", 0, 0, 0)]])]))
        got = [[l[1] for l in post["beka"].by.get(m.uids[0], [])] for m in W.m]; check(got == [[], [], ["REQUEST", "CANCEL"]], "what beka has got", got)

@test("988")
def the_last_word():
    """What goes out is what is left in the end, also after a new start, and when the last word comes while an order before it is still on its way"""
    fresh = ("right", *first(["beka", "big"], DAILY)[0][1:]); off = ("right", "edit", 0, 0, 0, {"drop": ["beka"]})
    for end in ("", "kill"):
        play(f"beka is asked and taken out again{', killed' if end else ''}", 2, 4, by_story([("988", [[], [("right", "cut"), fresh, off] + [("right", end)] * bool(end)]), ("988", [first(["big"], DAILY), [("right", "cut"), ("right", "edit", 0, 0, 0, {"add": ["beka"]}), ("right", "edit", 0, 0, 0, {"place": "Attic"}), off]]),
            ("988", [[], [("right", "cut"), fresh, ("right", "edit", 0, 1, 1, {"add": ["dato"]}), ("right", "edit", 0, 2, 1, {"drop": ["beka"]}), off] + [("right", end)] * bool(end)]), ("988", [first(["big"], DAILY), [("right", "cut"), ("right", "edit", 0, 0, 0, {"add": ["beka"]}), ("right", "edit", 0, 1, 1, {"add": ["dato"]}), ("right", "edit", 0, 2, 1, {"drop": ["beka"]}), off]])]))
        got = [[len(post[g].by.get(m.uids[0], [])) for g in ("beka", "big")] for m in W.m]; check([x[0] for x in got] == [0, 0, 0, 0] and all(x[1] for x in got), "beka hears nothing, and big does", got)
    play("Undo while the line is slow", 2, 2, by_story([("988", [first(["big"]), [("right", "slow"), ("right", "edit", 0, 0, 0, {"title": "Tale"})]]), ("988", [[], [fresh, ("right", "undo")]])]))
    got = [l[1] for l in post["beka"].by.get(W.m[1].uids[0], [])]; check(not got, "an invitation that was taken back at once never goes", got)

@test("988")
def answers_lost():
    """The server does what is asked of it, and its answer is lost; and the program is killed besides. Whoever has been written to is not written to again, and who was taken out for a moment stands there again"""
    asks = [("all of them get another place", ["beka", "big"], [], {"place": "Attic"}, 0), ("one day moves", ["beka", "big"], [], {"by": 5400}, 1), ("the first one is asked, to one day", [], [], {"add": ["beka"]}, 1),
            ("all of them get another place, and beka is asked to one day", ["big"], [("left", "edit", 0, 1, 1, {"add": ["beka"]})], {"place": "Attic"}, 0)]
    for what, who, before, ch, day in asks:
        broke, n = [], 0
        for kill in (False, True):
            for n in range(1, 21) if not kill else broke:
                play(f"{what}, the line breaks at request {n}{', and the program ends' if kill else ''}", 3, 1, by_story([("988", [first(who, DAILY), before, [("right", "torn", n), ("right", "edit", 0, 1, day, ch)] + [("right", "kill")] * kill])]))
                e = on_server(ana, {W.m[0].uids[0]})[W.m[0].uids[0]][1]; check("ana@" in json.dumps(e.get("participants")), "ana stands in the series", e.get("participants"))
                if kill: check(W.torn == 1, f"{what}: request {n} did not get its answer", W.torn)
                elif W.torn: broke.append(n)
                else: break
        check(len(broke) >= 2 and n < 20, f"{what}: each request in its turn went without its answer, from the first to the last", broke)

@test("1094")
def closed_at_once():
    """A change, and one that calls it off, and the program is closed at once: it stays until the last letter may go, so that none overtakes another"""
    import threading
    when, on = [], [True]
    def watch():  # when each of them is done at the server, by our own clock
        last = None
        while on[0]:
            e = next((e for e in beka_side.ask("CalendarEvent/get", ids=None, properties=["id", "uid", "title"])["list"] if W and W.m and W.m[0].uids and e["uid"] == W.m[0].uids[0]), None); now = e and e.get("title")
            if now != last: when.append((time.monotonic(), now)); last = now
            time.sleep(.02)
    beka_side = ana; t = threading.Thread(target=watch); t.start()
    try: play("changed, called off, closed", 2, 1, by_story([("1094", [first(["beka"]), [("right", "edit", 0, 0, 0, {"title": "Tale"}), ("right", "drop", 0, 0, 0), ("right", "quit")]])]))
    finally: on[0] = False; t.join()
    methods = [l[1] for l in post["beka"].by.get(W.m[0].uids[0], [])]; check(methods == ["REQUEST", "REQUEST", "CANCEL"], "three letters, in their order", methods)
    check([x[1] for x in when[-3:]] == ["Story", "Tale", None] and when[-1][0] - when[-2][0] >= 3.9, "the last one leaves four seconds after the one before (it is looked at fifty times a second)", when)

@test("988")
def few_letters():
    """What was changed without a line comes as few letters: one for a new meeting, one for all that was changed in one that they know, and none where nothing came of it"""
    count = lambda n: len(post["beka"].by.get(W.m[n].uids[0], []))
    title, place, moves = [("right", "edit", 0, 0, 0, x) for x in ({"title": "Tale"}, {"place": "Attic"}, {"by": 3600})]
    play("without a line", 2, 6, by_story([("988", [first(["beka", "big"]), [("right", "cut"), title, moves, place]]), ("988", [first(["beka"], DAILY), [("right", "cut"), moves, title, moves]]), ("988", [[], [("right", "cut"), ("right", *first(["beka"])[0][1:]), title, moves, ("right", "edit", 0, 0, 0, {"add": ["dato"]}), place]]),
        ("988", [[], [("right", "cut"), ("right", *first(["beka"])[0][1:]), ("right", "drop", 0, 0, 0)]]), ("988", [first(["beka"]), [("right", "cut"), moves, ("right", "edit", 0, 0, 0, {"by": -3600})]]),
        ("988", [[], [("right", "cut"), ("right", *first(["beka"])[0][1:]), *[("right", "edit", 0, 0, 0, {"title": f"Tale {n}"}) for n in range(40)], ("right", "drop", 0, 0, 0)]])]))
    check([count(n) for n in range(6)] == [2, 2, 1, 0, 1, 0], "as few letters as can be: none of what was made and deleted, none of what was moved and moved back", [count(n) for n in range(5)])

@test("1080")
def by_chance():
    if not any(a.startswith("seed:") for a in args): return note("only when it is given a seed: what it finds has still to be judged by a person")
    spec = next(a for a in args if a.startswith("seed:")).split(":")[1:]; first, many, rounds, count = [int(x) for x in (spec + ["1", "8", "5"][len(spec) - 1:])]
    only = next((int(a[5:]) for a in args if a.startswith("only:")), None)
    for seed in part(range(first, first + many)): t = time.time(); play(f"seed {seed}", rounds, count, by_seed, only, "single" not in args); note(f"seed {seed}: {time.time() - t:.0f} s")

names = [a for a in args if not re.match("(seed|only|story):|single$", a)]
code = kit.run(["begins"] + (names or ["stories", "closed_at_once", "few_letters", "deleted_after_all", "the_last_word", "answers_lost", "by_chance"])) if __name__ == "__main__" else 0
for X in (A, B):
    if X and X.alive(): X.quit()
if C and C.p.poll() is None: C.quit()
print("\n".join(f"broken: {s} round {n} meeting {m}: {str(b)[:160]}" for s, n, m, b in broken))
sys.exit(code)
