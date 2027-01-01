"""What only another server than Stalwart shows. python3 other.py [part of a name ...]; needs TRACE=1"""
import os, sys, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
import kit, world
from kit import *
from world import *
import t1_start
from t3_writing import compose, drafts, body, put_away
from t5_plans import have
tests[:] = [t for t in tests if t[0].__name__ == "two_accounts"]
S = os.environ["DIR"]
def outbox(): return app[0].model()["outbox"]
def words(name):
    app[0].shot(name)
@test()
def answer_lost():
    """The server took a letter, and the answer never came."""
    a = app[0]
    compose("beka@example.org", "Answer lost", "Once only.")
    time.sleep(3)
    with open(S + "/cut", "w") as f: f.write("EmailSubmission/set")
    a.do('click "Send" button')
    becomes(lambda: beka.email("Answer lost"), "it arrives", 30)
    check(until(lambda: not os.path.exists(S + "/cut"), 10), "the answer was lost on the way")
    try: listed = bool(ana.ask("EmailSubmission/query").get("ids")) # Cyrus answers, and has forgotten it as soon as it is gone
    except Exception: listed = False
    note(f"it {'keeps' if listed else 'does not keep'} a list of what was sent")
    if listed:
        until(lambda: not outbox(), 90)
        check(not outbox(), "the outbox is empty again", outbox())
    else: # nobody can ask it: that the letter lies in Sent is no proof that it went, for any program can put it there
        check(until(lambda: a.tell('expect "cannot tell whether it arrived"')[0] or "cannot tell whether it arrived" in str(outbox()), 120), "it is in doubt, and says so", outbox())
    check(len(beka.emails("Answer lost")) == 1, "it came once", len(beka.emails("Answer lost")))
    check(ana.where("Answer lost") == ["sent"], "it lies in Sent", ana.where("Answer lost"))
    a.do("cmd go-outbox") if a.tell("cmd go-outbox")[0] else None
    words("answer-lost")
@test()
def draft_answer_lost():
    a = app[0]
    with open(S + "/cut", "w") as f: f.write("Email/set")
    compose("beka@example.org", "Draft lost", "Words.")
    until(lambda: not os.path.exists(S + "/cut"), 15); time.sleep(8)
    a.do("type  More.")
    time.sleep(8)
    note(f"drafts: {[(d['subject'], d['id']) for d in drafts()]}")
    a.do('click "Send" button')
    becomes(lambda: beka.email("Draft lost"), "it arrives", 40)
    time.sleep(5)
    check(len(beka.emails("Draft lost")) == 1, "it came once"); check(not drafts(), "no draft is left", [d["subject"] for d in drafts()])
@test()
def later():
    """Tomorrow, by the server or by us; quitting while it waits; taking it back"""
    a = app[0]
    note(f"most: {ana.session['accounts'][ana.id]['accountCapabilities'].get('urn:ietf:params:jmap:submission')}")
    note(f"the program thinks the server can: {a.model()['accounts'][0]['later']}")
    for t, sec in (("In an hour", 3600), ("In twelve seconds", 12)):
        a.do(f'do send "{t}" beka@example.org later {sec}'); time.sleep(5)
        note(f"{t}: outbox {[(o['subject'], o['state'], o.get('error')) for o in outbox()]}, ana {ana.where(t)}, beka {beka.where(t)}")
        words("later-" + t.replace(" ", "-"))
    becomes(lambda: beka.email("In twelve seconds"), "the one of twelve seconds goes", 40)
    a.do("cmd go-inbox", "wait 500"); words("later-inbox")
    a.tell('click "Scheduled" treeitem'); a.do("wait 500"); words("later-list")
    check(beka.email("In an hour") is None, "the other waits")
    world.restart(); a = app[0]; time.sleep(4)
    check(not [o for o in outbox() if o["state"] == 2], "none is refused", outbox())
    note(f"after a new start: outbox {[(o['subject'], o['state'], o.get('error')) for o in outbox()]}, ana {ana.where('In an hour')}, beka {beka.where('In an hour')}")
    a.tell('do unsend "In an hour"'); time.sleep(4)
    check(outbox() == [], "taken back", outbox()); same(lambda: [d["subject"] for d in drafts()], ["In an hour"], "it is a draft again")
    check(beka.email("In an hour") is None, "it did not go")
    ana.ask("Email/set", destroy=[d["id"] for d in drafts()])
@test()
def places():
    """Every place whose thing a server may not have"""
    a = app[0]; time.sleep(1)
    for c in ("go-calendar", "go-contacts", "go-mail"):
        ok, why = a.tell("cmd " + c); a.do("wait 700"); note(f"{c}: {ok} {why}"); words(c)
    for c in ("new-event", "new-contact", "share"):
        ok, why = a.tell("cmd " + c); a.do("wait 700"); note(f"{c}: {ok} {why}"); words(c)
        for _ in range(3): a.tell("key esc"); a.do("wait 150")
    a.do("cmd go-mail", "wait 300", "cmd settings", "wait 400")
    for t in ("Accounts", "Rules", "Vacation", "Away", "Signatures", "Writing", "Blocked", "Labels", "Calendar"):
        if a.tell(f'click "{t}" tab')[0]: a.do("wait 500"); words("set-" + t); note("tab " + t)
    for _ in range(4): a.tell("key esc"); a.do("wait 150")
@test()
def nowhere():
    """What is written where the server has no place for it: a contact, a calendar, an event; the sender blocked"""
    a = app[0]; a.do("cmd go-contacts", "wait 300", "wait 100"); check(not a.tell('click "New contact" button')[0], "no button for a new contact"); a.tell("cmd new-contact"); a.do("wait 400"); 
    if a.tell('click "Name" text')[0]: a.tell("type Nino Example")
    a.do("wait 200"); words("contact-1")
    note(f"add: {a.tell('click \"Add contact\" button')}"); time.sleep(4); words("contact-2")
    check(a.json("people") == [], "nothing is shown that is not kept", a.json("people"))
    for _ in range(3): a.tell("key esc"); a.do("wait 150")
    note("people: " + json.dumps(a.json("people"))[:300]); note(f"errors {[x['error'] for x in a.model()['accounts']]}")
    a.do("cmd go-calendar", "wait 400")
    if a.tell('click "Add calendar" button')[0]: a.do("wait 500"); a.tell("type Garden"); a.tell("key enter")
    time.sleep(4); words("calendar-2")
    check(a.json("calendar")["calendars"] == [], "no calendar is shown that is not kept"); check(not [x for x in a.model()["accounts"] if x["error"]], "and no error", [x["error"] for x in a.model()["accounts"]])
    note("calendar: " + json.dumps(a.json("calendar"))[:300])
    for _ in range(3): a.tell("key esc"); a.do("wait 150")
    a.do("cmd new-event", "wait 500"); words("calendar-3")
    for _ in range(3): a.tell("key esc"); a.do("wait 150")
    a.do("cmd go-mail", "wait 300"); fresh("Nags", frm="Shop <nag@shop.example>")
    a.do('do block "nag@shop.example"'); time.sleep(3); words("blocked"); deliver("ana", "Nags again", frm="Shop <nag@shop.example>")
    until(lambda: ana.email("Nags again")); time.sleep(4); note(f"after blocking: {ana.where('Nags again')}, here {a.email('Nags again', 'ana') and a.email('Nags again', 'ana')['where']}")
    world.restart(); time.sleep(4); a = app[0]
    note("after a new start, people: " + json.dumps(a.json("people"))[:300] + " calendar: " + json.dumps(a.json("calendar"))[:200])
@test()
def undo_at_once():
    """An event moved and moved back by Undo, as soon as the server has each"""
    import t5_plans; tests[:] = [t for t in tests if t[0].__module__ != "t5_plans"]
    a = app[0]; t = t5_plans.monday(); lost = []
    for i in range(20):
        n = f"Race {i}"; a.do(f'do event-new "ana@example.org::{n}" {t + i * 3600} 45'); until(lambda: t5_plans.event(ana, n), 8, .005)
        time.sleep((i % 5) * .02)
        a.do(f'do event-edit "{n}" 0 0 {t + 86400 + i * 3600} {n} moved'); until(lambda: t5_plans.event(ana, n + " moved"), 8, .005)
        a.do("cmd undo"); a.quiet(); time.sleep(1.2)
        if not t5_plans.event(ana, n): lost.append((i, "here " + str([e["title"] for e in a.json("calendar")["events"] if e["title"].startswith(n)])))
    check(not lost, "each Undo reached the server", lost)
@test()
def sharing():
    a = app[0]; a.do('do box-new "ana@example.org::Common"'); becomes(lambda: ana.box("Common"), "a mailbox"); a.do("cmd go-mail", "wait 500", 'rclick "Common" treeitem', "wait 400"); a.shot("share-menu")
    ok, why = a.tell('click "Share" menuitem'); ok = ok or a.tell('click "Share with others" menuitem')[0] or a.tell('click "Share…" menuitem')[0]; note(f"offered: {ok} {why}"); a.do("wait 800"); a.shot("share-1")
    if ok:
        a.tell("type beka@example.org"); a.do("wait 800"); a.shot("share-2"); a.tell("key enter"); a.do("wait 1500"); a.shot("share-3")
        note(json.dumps(ana.ask("Mailbox/get", ids=[ana.box("Common")["id"]])["list"])[:900]); note(f"errors {[x['error'] for x in a.model()['accounts']]}")
@test()
def shared_with_us():
    """What another program shares with ana is shown, in its place, and may be changed only as far as it is allowed; and goes when it is taken back"""
    if not have(ana, "calendars"): return note("no calendars here")
    a = app[0]; c = beka.ask("Calendar/get", ids=None)["list"][0]["id"]; mine = len(a.json("calendar")["calendars"])
    beka.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {c: True}, "title": "Hers", "start": "2027-02-01T10:00:00", "timeZone": "Asia/Tbilisi", "duration": "PT1H", "uid": "hers-1"}})
    beka.ask("Calendar/set", update={c: {f"shareWith/{ana.id}": {"mayReadFreeBusy": True, "mayReadItems": True}}}); a.do('do sync "x"')
    def there(): ids = [x["id"] for x in a.model("none")["accounts"]]; return [x for x in a.json("calendar")["calendars"] if x["account"] not in ids[:2] or x["account"] > 2]
    got = until(there, 70); note(json.dumps(a.json("calendar"))[:700])
    if check(got, "beka's calendar is there for ana, too", mine):
        check(got[0]["readonly"], "for reading only", got); becomes(lambda: len([e for e in a.json("calendar")["events"] if e["title"] == "Hers"]) == 2, "with its event", 20); a.do("cmd go-calendar", "wait 500"); a.shot("shared-in")
    beka.ask("Calendar/set", update={c: {f"shareWith/{ana.id}": None}}); a.do('do sync "x"')
    same(lambda: len(there()), 0, "taken back, it is gone", 70); a.do("cmd go-mail")
@test()
def by_hand():
    """The server typed by hand, as a name alone, as an address, and wrongly"""
    base = os.environ["URLS"]; path = "/jmap/" if OTHER == "cyrus" else "/jmap/session"
    for k, (typed, good) in enumerate(((base[8:], True), (base + path, True), (base, True), (base + "/nothing", True), ("https://localhost:1", False))):
        b = App(f"hand{k}"); b.do("type beka@example.org", "key enter"); until(lambda: b.tell('expect "Use this server"')[0] or b.tell('expect "Your name"')[0], 20); b.do("wait 900"); b.tell('click "Set up by hand"')
        b.do("wait 400", 'click "Server"', "key ctrl+a", f"type {typed}", "key enter", "wait 800"); b.tell('click "Continue"')
        until(lambda: b.tell('expect "Password" password')[0], 15 if good else 6); b.tell('click "Password" tab'); b.tell("wait 100"); ok = b.tell('click "Password" password')[0]
        if ok: b.tell("type beka-secret"); b.tell("key enter")
        if good: becomes(lambda: b.tell('expect "Open the inbox"')[0] or (b.tell('click "Use this server"')[0] and False), f"{typed}: beka is in", 25) or b.shot(f"hand-{k}")
        else: time.sleep(4); check(not b.tell('expect "Open the inbox"')[0], f"{typed}: nobody is in"); b.shot(f"hand-{k}")
        b.quit()
@test()
def undo_human():
    """An event that lies there for long, moved, and moved back by Undo after a while"""
    import t5_plans; tests[:] = [t for t in tests if t[0].__module__ != "t5_plans"]
    a = app[0]; t = t5_plans.monday(); said = []
    for i, gap in enumerate((0, .1, .2, .3, .4, .5, .6, .8, 1, 1.5, 2) * 2):
        n = f"Human {i}"; a.do(f'do event-new "ana@example.org::{n}" {t + i * 3600} 45'); a.quiet(); time.sleep(2.5)
        a.do(f'do event-edit "{n}" 0 0 {t + 86400 + i * 3600} {n} moved'); time.sleep(gap)
        a.do("cmd undo"); a.quiet(); time.sleep(2)
        if not t5_plans.event(ana, n): said.append((i, gap, "here " + str([e["title"] for e in a.json("calendar")["events"] if e["title"].startswith(n)])))
    check(not said, "each Undo reached the server", said)
@test()
def rule_there():
    a = app[0]; a.do('do box-new "ana@example.org::Aside"'); becomes(lambda: ana.box("Aside"), "a mailbox")
    ok, why = a.tell('do rule "Aside rule" news@bulletin.example ana@example.org/Aside'); note(f"rule: {ok} {why}"); time.sleep(3)
    note("rules: " + json.dumps(a.json("rules"))[:600])
    fresh("Bulletin", frm="News <news@bulletin.example>"); time.sleep(4)
    note(f"the letter lies in {ana.where('Bulletin')}"); note(f"errors {[x['error'] for x in a.model()['accounts']]}")
    a.do("cmd settings", "wait 300"); a.tell('click "Rules" tab'); a.do("wait 500"); words("rule-there"); a.tell("key esc"); a.tell("key esc")
@test()
def away():
    a = app[0]; a.do('do vacation "I am in the mountains." ana@example.org on'); time.sleep(3)
    note("on the server: " + json.dumps(ana.ask("VacationResponse/get", ids=None)["list"])[:400])
    a.do('do send "beka@example.org::Are you there" ana@example.org')
    becomes(lambda: any("mountains" in json.dumps(e["bodyValues"]) for e in beka.emails(full=True)), "it answers", 15)
    a.do('do vacation "I am in the mountains." ana@example.org off'); time.sleep(3)
    v = ana.ask("VacationResponse/get", ids=None)["list"]; check(not v[0]["isEnabled"], "and is off again", v)
@test()
def to_the_other():
    """From one account to the other, with a file, and back by Undo"""
    a = app[0]; f = os.urandom(20000)
    raw = (b"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Wanders\r\nMessage-ID: <wanders@example.net>\r\nDate: Tue, 01 Dec 2026 10:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=xx\r\n\r\n"
           b"--xx\r\nContent-Type: text/plain\r\n\r\nSee.\r\n--xx\r\nContent-Type: application/octet-stream; name=n.bin\r\nContent-Disposition: attachment; filename=n.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(f).replace(b"\n", b"\r\n") + b"--xx--\r\n")
    fresh("Wanders", raw=raw); a.do('do star "Wanders"')
    until(lambda: "$flagged" in ana.keywords("Wanders"), 5)
    ok, why = a.tell('do move "Wanders" beka@example.org/Archive'); note(f"move: {ok} {why}")
    if ok:
        same(lambda: (ana.where("Wanders"), beka.where("Wanders")), (None, ["archive"]), "it is there, and not here", 20)
        note(f"star kept: {beka.keywords('Wanders')}, received {beka.email('Wanders') and beka.email('Wanders')['receivedAt']}")
        a.do("cmd undo"); time.sleep(8); note(f"after Undo: ana {ana.where('Wanders')}, beka {beka.where('Wanders')}")
        check((ana.where("Wanders") or []) != [] or (beka.where("Wanders") or []) != [], "it is somewhere")
@test()
def many_unread():
    """Fifty letters at once, read in one stroke; and a thread."""
    a = app[0]
    for i in range(30): deliver("ana", f"Many {i}")
    becomes(lambda: len([1 for e in a.emails(account="ana") if e["subject"].startswith("Many")]) == 30, "thirty letters come", 60)
    a.do("cmd go-inbox", "wait 300", "key ctrl+a", "wait 200"); a.tell("cmd mark-read"); 
    time.sleep(3); words("many")
    agree_on(ana, a, "the same on both sides", 20)
@test()
def odd_words():
    """Whatever stands in a letter, and whatever its files are called: what was made is read back, and nothing of it is taken for lost (1192)."""
    put_away()
    a = app[0]
    long = "".join(f"სტრიქონი ნომერი {i}: ზაფხული 🌻 é ß „quoted“ <tag> & amp;\n" for i in range(400))
    names = ["plain.txt", "ფაილი ძალიან გრძელი სახელით " + "ა" * 50 + ".txt", "e\u0301 decomposed é.txt", "quote ' and & ; = + (1) 20%.txt", "🌻.bin", "two  spaces .txt", ".hidden", "letter.eml", "page.html", "words.csv", "no-end"]
    d = f"{DIR}/odd"; os.makedirs(d + "/2", exist_ok=True)
    data = {n: (b"From: a@example.net\nTo: b@example.net\nSubject: inner\nDate: Fri, 1 Jan 2027 10:00:00 +0000\n\nWords\nof it\n" if n.endswith(".eml") else b"<html><body>caf\xc3\xa9\n</body></html>\n" if n.endswith("html") else b"" if n == "no-end" else f"{i};line\nand\r\nanother\rthird".encode() + bytes([0xe9, 0, 255] if n.endswith("bin") else [])) for i, n in enumerate(names)}
    for n, b in data.items(): open(f"{d}/{n}", "wb").write(b)
    open(f"{d}/2/plain.txt", "wb").write(b"0;line\nand\r\nanother\rthird")  # the same name and length twice
    texts = {"Odd long": long, "Odd spaces": "  leading\n\n\n\ntrailing   \n\ttab\u00a0nbsp\u200bzero\u2028sep\x0cfeed", "Odd signs": "< > & \" ' \\ \\n %s {} -- \n-- \nFrom here\n.\n..dot\n=20=3D", "Odd one line": "x" * 5000, "Odd right": "שלום עולם \u202babc\u202c مرحبا", "Odd nothing": "", "Odd at the edge": "a" * 1999 + "ფოსტა"}
    for subject, text in texts.items():
        compose("beka@example.org", subject, "Begin. " if text else " ")
        if text:
            open(f"{d}/clip", "w").write(text); a.do(f"clip text/plain {d}/clip", "key ctrl+v", "wait 300")
        if subject == "Odd one line":
            for n in names: a.do(f'drop "Letter" {d}/{n}', "wait 100")
            a.do(f'drop "Letter" {d}/2/plain.txt', "wait 300")
        time.sleep(4)
        a.do('click "Send" button')
        if not a.tell("check writing 0")[0]: a.tell('click "Send anyway"')
        e = until(lambda: beka.email(subject, full=True), 40)
        if not check(e, f"{subject} arrives", outbox()): continue
        plain = "".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in e["textBody"] if p["type"] == "text/plain")
        want = "".join(text.split()); got = "".join(plain.split())
        check(want in got or subject == "Odd spaces", "word for word", (len(want), len(got), plain[:200]))
        if subject == "Odd one line":
            there = sorted((f["name"] or "", f["size"]) for f in e["attachments"])
            note(there)
            check(len(e["attachments"]) == len(names) + 1, "all the files", there)
        check(len(beka.emails(subject)) == 1, "once")
    same(outbox, [], "nothing waits"); same(lambda: [x["subject"] for x in drafts()], [], "no draft is left", 20)
    said = [l for l in a.tail(1 << 20).splitlines() if "has not made it" in l]
    note(said)
@test()
def letters_along():
    """A letter is forwarded as an attachment, and other letters lie beside it as files, two of them of one name and one length: all of them are in it, in the draft and in what arrives (1227)."""
    put_away()
    a = app[0]
    d = f"{DIR}/along"
    of = lambda who, end="\r\n": end.join(("From: a@example.net", "To: b@example.net", f"Subject: {who}", "Date: Fri, 1 Jan 2027 10:00:00 +0000", "", f"Words of {who}", "")).encode()
    files = {"1/same.eml": of("one"), "2/same.eml": of("two"), "3/other.eml": of("three"), "4/lines.eml": of("four", "\n")}
    for n, b in files.items(): os.makedirs(os.path.dirname(f"{d}/{n}"), exist_ok=True); open(f"{d}/{n}", "wb").write(b)
    deliver("ana", "Carried", text="The kettle is on.\n", frm="Outside <outside@example.net>")
    until(lambda: a.email("Carried")); carried = ana.blob(ana.ask("Email/get", ids=[ana.email("Carried")["id"]], properties=["blobId"])["list"][0]["blobId"])
    for n in (0, 1, 4):  # so many files beside it
        a.do("cmd go-inbox", "wait 100", 'click "Outside, Carried"', "wait 600", "cmd forward-file", "wait 600", "type beka@example.org", "key enter", "wait 200")
        for p in list(files)[:n]: a.do(f'drop "Letter" {d}/{p}', "wait 200")
        a.do('click "Letter" text', "type Look at these.")
        for where in ("draft", "letter"):
            if where == "draft":
                def whole():  # at James there is one for a moment in which the letters are written anew (1220)
                    for x in drafts():
                        if x["subject"] == "Fwd: Carried" and sorted(f["size"] for f in x["attachments"] if f["name"] != "Carried.eml") == sorted(len(b) for b in list(files.values())[:n]): return x
                e = until(whole, 25); who = ana
            else:
                a.do('click "Send" button')
                if not a.tell("check writing 0")[0]: a.tell('click "Send anyway"')
                e = until(lambda: beka.email("Fwd: Carried", full=True), 30); who = beka
            got = [who.blob(f["blobId"]) for f in e["attachments"]] if e else []
            check(got.count(carried) == 1, f"{n} beside it, {where}: the forwarded one is in it, byte for byte", [(f["name"], f["size"]) for f in e["attachments"]] if e else [(x["subject"], [f["name"] for f in x["attachments"]]) for x in drafts()])
            check(sorted(g for g in got if g != carried) == sorted(list(files.values())[:n]), f"{n} beside it, {where}: and each of the others, byte for byte", [len(g) for g in got])
        same(outbox, [], "nothing waits", 20)
        beka.ask("Email/set", destroy=[x["id"] for x in beka.emails("Fwd: Carried")]); time.sleep(1)
    same(lambda: [x["subject"] for x in drafts()], [], "no draft is left", 20)
@test()
def not_to_be_had():
    """To somebody who is not there: whether the server says so itself (Stalwart, Cyrus), or a letter comes back (James)"""
    a = app[0]
    had = {e["id"] for e in ana.emails()}
    a.do('do send "To nobody" nobody@example.org'); new = lambda: [(e["from"][0]["email"], e["subject"]) for e in ana.emails() if e["id"] not in had and e["subject"] != "To nobody"]
    until(lambda: new() or any(o["error"] for o in outbox()), 60)
    note(f"outbox {[(o['subject'], o['state'], o['error']) for o in outbox()]}, letters that came back: {new()}, it lies in {ana.where('To nobody')}")
    check(new() or any(o["error"] for o in outbox()), "the person hears of it, one way or the other"); words("nobody")
    for o in outbox(): a.tell(f'do unsend "{o["subject"]}"')
@test()
def later_closed():
    """A letter for a certain time soon, and the program is closed: where the server does not hold letters it does not go before its time, and it goes once when its time has come."""
    a = app[0]; held = a.model()["accounts"][0]["later"]
    a.do('do send "In forty-five seconds" beka@example.org later 45'); at = time.time() + 45; time.sleep(3)
    a.quit(); time.sleep(8)
    check(beka.email("In forty-five seconds") is None, "closed: it has not gone")
    a = app[0] = App("one")
    becomes(lambda: beka.email("In forty-five seconds"), "its time has come, and it goes", 75); check(time.time() >= at - 2, "and no sooner", time.time() - at); time.sleep(3)
    check(len(beka.emails("In forty-five seconds")) == 1, "once"); same(outbox, [], "nothing waits", 20); note(f"the program thinks the server can hold it: {held}")
if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["two_accounts"] + names if names else []); world.end(); sys.exit(code)
