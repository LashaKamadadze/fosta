"""The mail server is set back to an older copy of its data, under its old name, as after a broken disk. What came since is gone, and what comes from then on may get
the same names (611). One Fosta runs all the time, another one is started only afterwards, with an order that waits.
  RUN=../audit/set_back.py tests/app/withdraw.sh"""
import json, os, shutil, sys, threading, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting
from kit import *
from desks import ana, beka
from posting import outbox, of, reset, there, write
DATA = os.environ["DIR"] + "/data"
KINDS = ("Email", "Mailbox", "Thread", "EmailSubmission")

def raw(method, **args): # the answer as it is, errors as well
    try: return ana.ask(method, **args)
    except RuntimeError as e: return str(e)[:300]
def states(): return {k: raw(f"{k}/get", ids=[]).get("state") for k in KINDS}
def letters(): return {e["id"]: e for e in ana.emails()}
def subjects(): return {i: e["subject"] for i, e in letters().items()}
def boxes(): return {b["id"]: b["name"] for b in ana.boxes()}
def subs():
    ids = ana.ask("EmailSubmission/query")["ids"]
    return {s["id"]: (s["emailId"], s["undoStatus"], s["sendAt"]) for s in ana.ask("EmailSubmission/get", ids=ids)["list"]} if ids else {}
def seen(d): return {e["jid"]: e["subject"] for e in d.a.emails() if not e["jid"].startswith("out:")} # what waits in the outbox lies only here
def wrong(d): # what stands there under the name of another letter; what the server does not have; what is missing
    here, real = seen(d), subjects()
    return {"under a wrong name": {j: (s, real[j]) for j, s in here.items() if j in real and real[j] != s}, "not there any more": {j: s for j, s in here.items() if j not in real}, "missing": {j: s for j, s in real.items() if j not in here}}
class Stream(threading.Thread): # what the server says by itself
    def __init__(self):
        super().__init__(daemon=True); self.said = []; self.start()
    def run(self):
        u = ana.session["eventSourceUrl"].replace("{types}", "*").replace("{closeafter}", "no").replace("{ping}", "0")
        r = urllib.request.Request(u if u.startswith("http") else URL + u, headers={"Authorization": ana.auth})
        try:
            for line in urllib.request.urlopen(r, timeout=60): self.said.append(line.decode().strip()[:300]) if line.startswith(b"data") else None
        except Exception as e: self.said.append(f"ended: {type(e).__name__}")
def later_by_another(subject, word): # another program schedules a letter
    drafts = ana.box(role="drafts")["id"]
    e = ana.ask("Email/set", create={"d": {"mailboxIds": {drafts: True}, "keywords": {"$draft": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": subject,
        "bodyValues": {"1": {"value": word}}, "textBody": [{"partId": "1", "type": "text/plain"}]}})["created"]["d"]["id"]
    s = ana.ask("EmailSubmission/set", create={"s": {"identityId": ana.ask("Identity/get", ids=None)["list"][0]["id"], "emailId": e,
        "envelope": {"mailFrom": {"email": "ana@example.org", "parameters": {"HOLDFOR": "3600"}}, "rcptTo": [{"email": "beka@example.org"}]}}})
    return e, s["created"]["s"]["id"] if s.get("created") else s

def copy():
    server("stop"); shutil.rmtree(DATA + ".copy", ignore_errors=True); shutil.copytree(DATA, DATA + ".copy"); server("start")
def back():
    server("stop"); shutil.rmtree(DATA); shutil.copytree(DATA + ".copy", DATA); server("start")
def ready(*desks): return until(lambda: all(d.a.model("none")["accounts"][0]["state"] == 0 and d.a.pending() == 0 for d in desks), 90)
def right(d, what, seconds=40): # the list is that of the server
    until(lambda: not any(wrong(d).values()), seconds); w = wrong(d); check(not any(w.values()), what, w)
def words(d, subject): return json.loads(d.tell(f'do body "{subject}"')[1] or "{}").get("text", "") if d.a.email(subject) else ""
def changed(before): # the letters to which something was done
    after = letters()
    return {e["subject"]: "gone" if i not in after else (sorted(after[i]["keywords"]), sorted(after[i]["mailboxIds"])) for i, e in before.items() if i not in after or (after[i]["keywords"], after[i]["mailboxIds"]) != (e["keywords"], e["mailboxIds"])}
def made(kind, title, **more): # a contact, an event: are their names given out again as well? Written down only
    try:
        if kind == "ContactCard": new = {"@type": "Card", "version": "1.0", "name": {"full": title}, "addressBookIds": {ana.ask("AddressBook/get", ids=None)["list"][0]["id"]: True}, **more}
        else: new = {"@type": "Event", "title": title, "start": "2031-01-01T10:00:00", "duration": "PT1H", "timeZone": "Etc/UTC", "calendarIds": {ana.ask("Calendar/get", ids=None)["list"][0]["id"]: True}, **more}
        r = ana.ask(f"{kind}/set", create={"x": new}); return r["created"]["x"]["id"] if r.get("created") else str(r)[:200]
    except Exception as e: return f"{type(e).__name__}: {str(e)[:200]}"

def round_(lost, more, before_anything):
    """lost: so many come after the copy was made, and are lost; more: so many come after the setting back. before_anything: the first one hears of it before they come"""
    A, B = posting.A, posting.B; reset(); ready(A, B)
    ids = [e["id"] for e in ana.emails()]; ana.ask("Email/set", destroy=ids) if ids else None
    until(lambda: not seen(A) and not seen(B), 30); tag = f"{lost}-{more}{'h' if before_anything else ''}"
    deliver("ana", f"Kept {tag}"); until(lambda: all(d.a.email(f"Kept {tag}") for d in (A, B)), 40); time.sleep(1); copy(); ready(A, B)
    for i in range(1, lost + 1): deliver("ana", f"Lost {tag} {i}", f"lost word {i}\n")
    s = f"Later mine {tag}"; things = {k: made(k, "Lost") for k in ("ContactCard", "CalendarEvent")}
    write(A, s, f"latermine{tag}"); A.do("later 3600", "wait 500")
    if not check(until(lambda: [x for x in subs().values() if x[1] == "pending"], 20), "the server holds a letter for later", subs()): return
    until(lambda: all(d.a.email(f"Lost {tag} {lost}") for d in (A, B)), 60); ready(A, B); time.sleep(1)
    for d in (A, B): check("lost word 1" in words(d, f"Lost {tag} 1"), f"{d.name} has read one", words(d, f"Lost {tag} 1"))
    # The second one does something without a line, and is closed. A star, a deletion, a move
    acts = more >= 6
    B.line.set("cut")
    if acts: B.do(f'do star "Lost {tag} 2"', f'do trash "Lost {tag} 3"', f'do archive "Lost {tag} 4"')
    time.sleep(.5); B.quit(); was, was_subs = subjects(), subs()
    if not before_anything: A.line.set("cut")
    back()
    if before_anything: ready(A); time.sleep(3)
    for i in range(1, more + 1): deliver("ana", f"New {tag} {i}", f"new word {i}\n")
    note(f"names of a contact and an event: {things}, then {({k: made(k, 'New') for k in things})}")
    other = later_by_another(f"Later other {tag}", "laterother")
    now = subjects(); before = letters()
    again = {i for i in was if i in now and was[i] != now[i]}
    note(f"{len(again)} names of letters given out again, the submission {other[1]} {'again' if other[1] in was_subs else 'new'}")
    check(len(again) >= min(lost, more) and other[1] in was_subs, "the names are given out again: else this proves nothing", (was, now, was_subs, other))
    A.line.set("on"); B.line.set("on"); B.start(); ready(A, B)
    right(A, "the one that ran shows what the server has"); right(B, "the one started afterwards, too")
    for d in (A, B): check("new word 1" in words(d, f"New {tag} 1"), f"{d.name} has the words of the new one", words(d, f"New {tag} 1"))
    time.sleep(3); check(not changed(before), "what waited has hit nothing", changed(before))
    if acts: said = B.a.model("none")["accounts"][0]["error"]; check("not done" in said, "and the person is told", said)
    # The letter for later
    until(lambda: of(A, s) and of(A, s)["state"] == 2, 40); o = of(A, s)
    check(o and o["state"] == 2 and "no longer has this letter" in o["error"], "the letter for later is back, as not sent", outbox(A))
    A.tell(f"take-back {s}"); time.sleep(3)
    check(subs().get(other[1], (0, 0))[1] == "pending" and other[0] in letters(), "the other one is still held, and its letter is there", (subs(), subjects()))
    check(there("latermine") == 0 and there("laterother") == 0, "nobody got either")
    ana.ask("EmailSubmission/set", update={other[1]: {"undoStatus": "canceled"}}); A.close()

@test("611")
def the_server_is_set_back(): round_(6, 6, True)
@test("611")
def and_nobody_heard_of_it(): round_(6, 6, False)
@test("611")
def and_goes_past_the_old_state(): round_(6, 16, False) # then it can tell the changes since the state that is known here, and leaves out the names it gave before that
@test("611")
def the_copy_is_an_old_one(): round_(90, 3, False) # the three have the names of the oldest that were lost, and those are not among the newest 64 that are known

def whole(kind, i): return ana.ask(f"{kind}/get", ids=[i])["list"]
def without_a_letter(act, says):
    """Nothing but these things was lost, so that no letter tells of the setting back. What waited has to hit none of those that have their names now (663). act: {what: (kind, how it is made, order)}"""
    A, B = posting.A, posting.B; reset(); ready(A, B); copy(); ready(A, B)
    was = {k: make(kind, f"Lost {k}") for k, (kind, make, _) in act.items()}
    time.sleep(4); ready(A, B); time.sleep(2)
    B.line.set("cut"); time.sleep(.3)
    for k, (_, _, command) in act.items(): B.do(f'do {command.format(f"Lost {k}")}')
    time.sleep(.5); B.quit(); A.line.set("cut"); back()
    now = {k: make(kind, f"New {k}") for k, (kind, make, _) in act.items()}
    note(f"names: {was}, then {now}"); check(was == now, "the names are given out again: else this proves nothing", (was, now))
    before = {k: whole(act[k][0], now[k]) for k in act}; mail = lambda: sorted(e["subject"] for e in beka.emails() if "Lost answered" not in e["subject"]); had = mail() # but for the answer to the one that is lost
    note(f"uids: {({k: before[k][0].get('uid') for k in act if before[k]})}")
    A.line.set("on"); B.line.set("on"); B.start(); ready(A, B); time.sleep(8)
    for k in act: check(before[k] and whole(act[k][0], now[k]) == before[k], f"{k}: the new one is there as it was", (before[k], whole(act[k][0], now[k])))
    check(mail() == had, "nobody got a letter about a new one", (had, mail()))
    said = B.a.model("none")["accounts"][0]["error"]; check(any(x in said for x in says), "and the person is told", said)
    for d in (A, B): d.a.quiet(20)
def with_uid(kind, title): return made(kind, title, uid=title.replace(" ", "-") + "@example.org")
def with_guests(by): # an event between the two, put into ana's calendar without a letter to anybody
    def make(kind, title):
        who = {n: {"@type": "Participant", "name": n.title(), "email": f"{n}@example.org", "calendarAddress": f"mailto:{n}@example.org", "sendTo": {"imip": f"mailto:{n}@example.org"},
                   "roles": {"owner": True, "attendee": True} if n == by else {"attendee": True}, "participationStatus": "accepted" if n == by else "needs-action", "expectReply": n != by} for n in ("ana", "beka")}
        r = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {ana.ask("Calendar/get", ids=None)["list"][0]["id"]: True}, "title": title, "uid": title.replace(" ", "-") + "@example.org", "start": "2031-01-01T10:00:00", "timeZone": "Etc/UTC", "duration": "PT1H",
                    "organizerCalendarAddress": f"mailto:{by}@example.org", "replyTo": {"imip": f"mailto:{by}@example.org"}, "participants": who}}, sendSchedulingMessages=False)
        return r["created"]["x"]["id"] if r.get("created") else str(r)[:200]
    return make
def box(kind, name): return ana.ask("Mailbox/set", create={"m": {"name": name}})["created"]["m"]["id"]

@test("663")
def a_mailbox_alone(): without_a_letter({"box": ("Mailbox", box, 'box-delete "ana@example.org/{0}"')}, ("whether it is still the same",))
@test("663")
def a_card_and_an_event_alone(): without_a_letter({"card": ("ContactCard", with_uid, 'contact-delete "{0}"'), "event": ("CalendarEvent", with_uid, 'event-delete "{0}"')}, ("older state",))
@test("663")
def events_with_guests(): # a changed one and a deleted one, of which the server would tell the guest, and an answer
    without_a_letter({"changed": ("CalendarEvent", with_guests("ana"), 'event-edit "{0}" 0 1925028000 1925031600 Lost and changed'),
                                "gone": ("CalendarEvent", with_guests("ana"), 'event-delete "{0}"'), "answered": ("CalendarEvent", with_guests("beka"), 'event-answer "{0}" 1')}, ("older state",))
@test("663")
def a_mailbox_renamed_meanwhile():
    """That is no setting back: with a letter in it that is known here it is the same one, and what waited is done"""
    B = posting.B; reset(); ready(B); m = box("Mailbox", "First name"); deliver("ana", "Lies in it"); deliver("ana", "Goes into it")
    until(lambda: B.a.email("Goes into it"), 40); e = ana.email("Lies in it"); ana.ask("Email/set", update={e["id"]: {"mailboxIds": {m: True}}})
    until(lambda: B.a.email("Lies in it") and m in B.a.email("Lies in it")["boxes"], 30); ready(B); time.sleep(1)
    B.line.set("cut"); time.sleep(.3); B.do('do move "Goes into it" ana@example.org/First name'); time.sleep(.5); B.quit()
    ana.ask("Mailbox/set", update={m: {"name": "Second name"}})
    B.line.set("on"); B.start(); ready(B)
    becomes(lambda: ana.where("Goes into it") == ["Second name"], "the letter lies in it, by its new name", 20)
    check(not B.a.model("none")["accounts"][0]["error"], "and nobody is told anything", B.a.model("none")["accounts"][0]["error"])

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
