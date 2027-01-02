"""Plain JMAP, none of our own code: what the two kinds of Stalwart do by themselves with meetings (32meet). RUN=plain.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
args = sys.argv[1:]; sys.argv = sys.argv[:1]
import types, copy, kit
from kit import *
M = types.ModuleType("meet"); M.__file__ = os.path.join(HERE, "meetings.py"); exec(compile(open(M.__file__).read().split("names = [a for a in args")[0], M.__file__, "exec"), M.__dict__)
ana, beka, dato, big = M.ana, M.beka, M.dato, M.big; ONE = M.ONE
kit.tests.clear() if hasattr(kit, "tests") else None
P = lambda who, owner=False, st="needs-action", **more: {"@type": "Participant", "calendarAddress": f"mailto:{who}@example.org", "roles": {"owner": True, "attendee": True} if owner else {"attendee": True}, "participationStatus": st, **({} if owner else {"expectReply": True}), **more}
start = (int(time.time() + 4 * 3600) // 86400 + 4) * 86400 + 10 * 3600 - 4 * 3600
def D(k, h=0): return M.wall(start + k * 86400 + int(h * 3600))
def people(*who, **more): return {"p1": P("ana", True, "accepted", **more), **{f"p{i + 2}": P(w) for i, w in enumerate(who)}}
box, made = {}, [0]
def letters(who):
    if who not in box: box[who] = M.Letters(who)
    return box[who]
def cal(s): return s.ask("Calendar/get", ids=None)["list"][0]["id"]
def new(*who, s=None, quiet=False, uid=None, rule=True, **more):
    s = s or ana; made[0] += 1; uid = uid or f"plain-{made[0]}"
    r = s.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal(s): True}, "uid": uid, "title": "Story", "start": D(0), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "locations": {"1": {"@type": "Location", "name": "Hall"}}, "participants": people(*who), "organizerCalendarAddress": "mailto:ana@example.org",
        **({"recurrenceRule": {"@type": "RecurrenceRule", "frequency": "daily", "count": 4}} if rule else {}), **more}}, sendSchedulingMessages=not quiet)
    if not r.get("created"): print("      REFUSED", json.dumps(r.get("notCreated"))[:400]); return uid, None
    return uid, r["created"]["x"]["id"]
def put(id, patch, quiet=False, s=None):
    r = (s or ana).ask("CalendarEvent/set", update={id: patch}, sendSchedulingMessages=not quiet)
    if r.get("notUpdated"): print("      REFUSED", json.dumps(r["notUpdated"])[:400])
    return not r.get("notUpdated")
def there(id, s=None): return ((s or ana).ask("CalendarEvent/get", ids=[id])["list"] or [None])[0]
def by_uid(s, uid): return [e for e in s.ask("CalendarEvent/get", ids=None)["list"] if e.get("uid") == uid]
def look(uid, what, *who, wait=3, show=True):
    time.sleep(wait); out = {}
    for w in who or ("big",):
        out[w] = [l for l in letters(w).fetch() if l[0] == uid]
        if show: print(f"  {what}: {w}"); [print("      ", M.words(l)[:420]) for l in out[w]] or print("       nothing")
    return out
rid = lambda k: f"recurrenceOverrides/{D(k)}"
WHOLE = {"title": "Story", "duration": "PT1H", "locations": {"1": {"@type": "Location", "name": "Hall"}}}

# ── What a server does by itself. Where the two differ, Fosta tells them apart by "version", which only Stalwart 1 has in its events ──
DAY = 86400; ORG = {"organizerCalendarAddress": "mailto:ana@example.org"}
def reply(who, uid, seq, d, rid_, st): M.deliver_reply(who, uid, seq, d, rid_, st, "google", "Story", "Hall"); time.sleep(4)
def heard(uid, who, wait=3): return [(l[1], [M.say(e.rid) if e.rid else "all" for e in l[3]]) for l in look(uid, "", who, wait=wait, show=False)[who]]
def day(k, who, h=0, **more): return {**WHOLE, "start": D(k, h), "participants": who, **({} if ONE else ORG), **more}  # 1 does not take that there
def names(ps): return sorted({p["calendarAddress"].replace("mailto:", "").split("@")[0] for p in (ps or {}).values()})
def stands(e, k, who):
    """What is written of him on that day"""
    ps = M.on_day(e, start + k * DAY, (e.get("recurrenceOverrides") or {}).get(D(k), {}))[4]; return ps.get(who)
def says_yes(s, who, uid):
    e = by_uid(s, uid)[0]; me = next(k for k, p in e["participants"].items() if f"{who}@" in p.get("calendarAddress", "")); put(e["id"], {f"participants/{me}/participationStatus": "accepted"}, s=s); time.sleep(4)

@test("702")
def link_and_zone_alone():
    """Neither writes about these. With the word that the event takes place, which says nothing new, both do. The calendar of a guest has no place for a link"""
    link = lambda x: {"links": {"1": {"@type": "Link", "href": f"https://meet.example/{x}"}}}; zone = lambda z, h: {"timeZone": z, "start": M.time.strftime("%Y-%m-%dT%H:%M:%S", M.time.gmtime(start + h * 3600))}
    uid, id = new("beka", rule=False); heard(uid, "beka")
    put(id, link("a")); check(not heard(uid, "beka"), "a link alone: no letter")
    put(id, {**link("b"), "status": "confirmed"}); check(len(heard(uid, "beka")) == 1, "with the status: a letter"); check(not by_uid(beka, uid)[0].get("links"), "her own Stalwart leaves the link out")
    put(id, zone("Europe/Berlin", 1)); check(not heard(uid, "beka"), "the zone alone: no letter")
    put(id, {**zone("Europe/London", 0), "status": None}); check(len(heard(uid, "beka")) == 1, "with the status: a letter")
@test("1108")
def one_answers_for_a_day():
    """0.15 then has only him on that day, and says when it did so; 1 has all of them"""
    uid, id = new("big", "beka"); heard(uid, "big"); reply("big", uid, 1, (start + DAY, 60), start + DAY, 1); e = there(id); over = (e.get("recurrenceOverrides") or {}).get(D(1)) or {}
    check(stands(e, 1, "beka") == (0 if ONE else None) and stands(e, 1, "big") == 1, "who is on that day", over); check((bool(over.get("updated")) and not over.get("start")) or ONE, "it is marked, and says no time of its own")
    uid, id = new("big", "beka"); pp = people("big", "dato"); put(id, {"recurrenceOverrides": {D(1): day(1, pp)}}, quiet=True); reply("big", uid, 1, (start + DAY, 60), start + DAY, 1); e = there(id); over = e["recurrenceOverrides"][D(1)]
    check([stands(e, 1, w) for w in ("big", "beka", "dato")] == [1, None, 0], "a day that had guests of its own keeps them", over); check(ONE or over.get("start"), "and says its time", over)
@test("1105")
def the_first_who_is_asked():
    """The very first guests of an event are written to about all of its days by 0.15, also when they are asked to one of them only, as soon as anybody stands in the series, be it the organiser alone. Where he goes from
    it for that moment, without a word, the letter names that day alone; and he can be put back"""
    p0 = people(); pp = people("big"); day1 = {"recurrenceOverrides": {D(1): day(1, pp)}}
    uid, id = new(participants=p0); put(id, day1); got = heard(uid, "big"); check(len(got) == 1 and ("all" in got[0][1]) == (not ONE), "the organiser stands in the series", got)
    if ONE: return
    uid, id = new(participants=p0); put(id, {"participants": None, "organizerCalendarAddress": None}, quiet=True); put(id, day1); got = heard(uid, "big"); check(got == [("REQUEST", [M.say(start + DAY)])], "he does not", got)
    put(id, {"participants": p0, **ORG}, quiet=True); check(not heard(uid, "big"), "he is put back"); put(id, {rid(1): day(1, pp, 2, sequence=3)}); got = heard(uid, "big"); check(got == [("REQUEST", [M.say(start + DAY)])], "and later letters are right, too", got)
@test("1105")
def a_day_that_he_is_off():
    """Once he was taken off a day: 0.15 writes one letter for all of them, and it names that day with who comes to it, to him as well. 1 writes to each of them, and leaves it out"""
    uid, id = new("big", "beka"); p0 = people("big"); pp = people("big", "beka"); heard(uid, "beka"); put(id, {"recurrenceOverrides": {D(1): day(1, pp)}}, quiet=True); put(id, {rid(1): day(1, p0)}); heard(uid, "beka")
    put(id, {"title": "Tale"}); got = look(uid, "", "beka", show=False)["beka"]; e = [e for l in got for e in l[3] if e.rid]; check(bool(e) == (not ONE) and all("beka" not in x.people for x in e), "what the letter about all of them says of it", [M.words(l)[:300] for l in got])
@test("1094")
def two_single_days():
    """Her own Stalwart keeps one single day of somebody else's series, not two"""
    uid, id = new("big"); p0 = people("big"); pp = people("big", "beka"); put(id, {"recurrenceOverrides": {D(k): day(k, p0) for k in (1, 2)}}, quiet=True)
    for k in (1, 2): put(id, {rid(k): day(k, pp, **({} if ONE else {"sequence": k}))}); got = heard(uid, "beka", 5); check(got and all(x == ("REQUEST", [M.say(start + k * DAY)]) for x in got), f"a letter about day {k}", got)
    has = by_uid(beka, uid); check(len(has) == 1 and not has[0].get("recurrenceOverrides"), "she has one of them", [e.get("start") for e in has])
@test("1095")
def the_only_guest_and_a_day_that_goes():
    """He has said no to it: 0.15 tells him that it goes, and 1 does not"""
    uid, id = new("big"); heard(uid, "big"); reply("big", uid, 1, (start + DAY, 60), start + DAY, 2); e = there(id); put(id, {rid(1): {"excluded": True}} if e.get("recurrenceOverrides") else {"recurrenceOverrides": {D(1): {"excluded": True}}}); got = heard(uid, "big"); check(bool(got) == (not ONE), "the letter", got)
@test("a day that was deleted")
def a_day_that_a_guest_deleted():
    """The organiser's next version brings it back, at both"""
    uid, id = new("beka"); heard(uid, "beka"); b = by_uid(beka, uid)[0]; put(b["id"], {"recurrenceOverrides": {D(1): {"excluded": True}}, "sequence": b.get("sequence", 0)}, quiet=True, s=beka); check(((by_uid(beka, uid)[0].get("recurrenceOverrides") or {}).get(D(1)) or {}).get("excluded"), "she deletes it")
    put(id, {"locations": {"1": {"@type": "Location", "name": "Attic"}}, "sequence": 5}); time.sleep(4); e = by_uid(beka, uid)[0]; check(not ((e.get("recurrenceOverrides") or {}).get(D(1)) or {}).get("excluded") and "Attic" in json.dumps(e), "it is back", json.dumps(e)[:600])
@test("1.3.2")
def nobody_was_asked():
    """1 names an organiser by itself where guests stand in an event of whom nobody was asked: a name of its own, no status"""
    r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal(ana): True}, "uid": "none", "title": "Story", "start": D(0), "timeZone": "Asia/Tbilisi", "duration": "PT1H", "participants": {"p2": P("big")}}}, sendSchedulingMessages=False)
    e = there(r["created"]["x"]["id"]); own = [p for p in e["participants"].values() if "ana@" in p["calendarAddress"]]; check(len(own) == (1 if ONE else 0) and all(p.get("roles") == {"owner": True} and "participationStatus" not in p for p in own), "the organiser", own)
@test("7003")
def yes_to_all():
    """dato says yes to all by JMAP, and one day of his stands for itself: his own Stalwart 1 leaves that one out of his answer, or writes that he declines it"""
    uid, id = new("dato"); heard(uid, "dato"); pp = people("dato"); put(id, {"recurrenceOverrides": {D(1): day(1, pp)}}, quiet=True); put(id, {rid(1): day(1, pp, 1)}); put(id, {rid(1): day(1, pp)}); heard(uid, "dato"); says_yes(dato, "dato", uid)
    e = there(id); check(stands(e, 0, "dato") == 1, "yes to the others"); note(f"that day: {stands(e, 1, 'dato')}, at his: {json.dumps(by_uid(dato, uid)[0].get('recurrenceOverrides'))[:300]}")
@test("7023")
def a_late_answer():
    """Who was taken off answers all the same. 0.15 leaves him out. 1 puts him back, under a name of its own and without a role, just as it does with somebody whom nobody ever asked: on a day of a series it can be
    seen that he was taken off, for that stands there; of the whole event nothing is left to see"""
    uid, id = new("big", "beka"); pp = people("big", "beka"); p0 = people("big"); heard(uid, "beka"); put(id, {"recurrenceOverrides": {D(1): day(1, pp)}}, quiet=True); put(id, {rid(1): day(1, p0)}); reply("beka", uid, 0, (start + DAY, 60), start + DAY, 1)
    over = (there(id).get("recurrenceOverrides") or {}).get(D(1)) or {}; back = [p for k, p in over.items() if k.startswith("participants/") and p]; check(stands(there(id), 1, "beka") == (1 if ONE else None), "one day", over)
    if ONE: check(len(back) == 1 and "roles" not in back[0] and any(k.startswith("participants/") and p is None for k, p in over.items()), "it can be seen", over)
    seen = []
    for who, asked in (("beka", True), ("dato", False)):
        uid, id = new("big", *(["beka"] if asked else []), rule=False); heard(uid, "beka")
        if asked: put(id, {"participants/p3": None}); check(heard(uid, "beka")[0][0] == "CANCEL", "beka is told that he is off")
        reply(who, uid, 0, (start, 60), None, 1); seen.append([{**p, "calendarAddress": "", "name": ""} for p in there(id)["participants"].values() if f"{who}@" in p["calendarAddress"]])
    check(seen[0] == seen[1] and len(seen[0]) == (1 if ONE else 0), "all of them: he looks like a stranger", seen)
@test("ifInState")
def looked_at_and_written():
    """A program writes a whole day back as it has read it, with ifInState, while another writes into that day: is a write of the other one ever lost? 0.15 compares the state first and reads the event after that"""
    import threading
    uid, id = new("big"); pp = people("big"); put(id, {"recurrenceOverrides": {D(1): day(1, pp)}}, quiet=True); path, on, lost, done = f"{rid(1)}/description", [True], [], [0, 0]
    def other():
        while on[0]:
            done[0] += 1; word = f"note {done[0]}"
            try: ok = not ana.ask("CalendarEvent/set", update={id: {path: word}}, sendSchedulingMessages=False).get("notUpdated")
            except RuntimeError: continue
            if ok and (has := there(id)["recurrenceOverrides"][D(1)].get("description")) != word: lost.append((word, has))
    t = threading.Thread(target=other); t.start(); end = time.time() + 25
    while time.time() < end:
        state = ana.ask("CalendarEvent/get", ids=[])["state"]; is_ = there(id)["recurrenceOverrides"][D(1)]; time.sleep(.001)
        try: ana.ask("CalendarEvent/set", ifInState=state, update={id: {rid(1): is_}}, sendSchedulingMessages=False); done[1] += 1
        except RuntimeError: pass
    on[0] = False; t.join(); note(f"{done[0]} and {done[1]} writes, {len(lost)} lost: {lost[:3]}"); check(done[1] > 20, "both have written", done)

if __name__ == "__main__": sys.exit(kit.run(args))
