"""Things that are named by an id: ids of digits only, names that nobody knows yet, and the same draft on two desks; seen
from the server.  RUN=names.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

def text_of(e): return " ".join(v.get("value", "") for v in e["bodyValues"].values())
def id_of(name): return next(b["id"] for b in ana.boxes() if b["name"] == name)

@test("261")
def sixty_mailboxes():
    """A letter goes into each of sixty mailboxes and back, one by one and all in one breath."""
    a = app[0]
    names = [f"Shelf {i:02d}" for i in range(60)]
    for n in names:
        a.do(f'do box-new "ana@example.org::{n}"')
    until(lambda: len([b for b in ana.boxes() if b["name"].startswith("Shelf")]) == 60, 60)
    ids = {b["name"]: b["id"] for b in ana.boxes()}
    digits = [n for n in names if ids[n].isdigit()]
    note(f"ids of digits only: {[(n, ids[n]) for n in digits]}, inbox {ids.get('Inbox')}")
    check(len(digits) > 1, "some have an id of digits only")
    inbox = ana.box(role="inbox")["name"]
    until(lambda: not [b for b in a.model("none")["boxes"] if b["jid"].startswith("#")], 30)
    fresh("Wanderer")
    bad = []
    for n in names:
        a.do(f'do move "Wanderer" ana@example.org/{n}')
        if not until(lambda: ana.where("Wanderer") == [n], 6): bad.append(("into", n, ids[n], ana.where("Wanderer")))
        a.do(f'do move "Wanderer" ana@example.org/{inbox}')
        if not until(lambda: ana.where("Wanderer") == ["inbox"], 6): bad.append(("back", n, ids[n], ana.where("Wanderer")))
    check(not bad, "into each and back", bad)
    for n in names: a.do(f'do move "Wanderer" ana@example.org/{n}')
    same(lambda: ana.where("Wanderer"), [names[-1]], "through all of them without waiting", 30)
    a.do(f'do move "Wanderer" ana@example.org/{inbox}')
    same(lambda: ana.where("Wanderer"), ["inbox"], "and home", 15)
    # In several at once; from one of digits into another
    for n in digits[:3]: a.do(f'do copy "Wanderer" ana@example.org/{n}')
    same(lambda: ana.where("Wanderer"), sorted(["inbox"] + digits[:3]), "in several at once", 15)
    a.do("cmd undo")
    same(lambda: ana.where("Wanderer"), sorted(["inbox"] + digits[:2]), "undo takes it out of the last one only", 15)
    a.do(f'do move "Wanderer" ana@example.org/{digits[1]}')
    same(lambda: ana.where("Wanderer"), [digits[1]], "from there into another of them", 15)
    a.do(f'do trash "Wanderer"')
    same(lambda: ana.where("Wanderer"), ["trash"], "into the trash", 15)
    a.do("cmd undo")
    same(lambda: ana.where("Wanderer"), [digits[1]], "and back by undo", 15)
    a.do(f'do box-rename "ana@example.org/{digits[0]}" Renamed')
    becomes(lambda: ana.box("Renamed"), "a mailbox with such an id can be renamed", 10)
    a.do(f'do box-move "ana@example.org/Renamed" ana@example.org/{digits[1]}')
    same(lambda: ana.box("Renamed")["parentId"], ids[digits[1]], "and moved into another", 10)
    a.do(f'do box-move "ana@example.org/Renamed"')
    same(lambda: ana.box("Renamed")["parentId"], None, "and out", 10)
    a.do(f'do box-delete "ana@example.org/{digits[1]}"')
    time.sleep(13)
    same(lambda: (ana.box(digits[1]), ana.where("Wanderer")), (None, ["trash"]), "deleted with a letter in it: that lies in the trash", 15)
    a.do(f'do move "Wanderer" ana@example.org/{inbox}')
    # Labels of digits only, together with others
    for l in ("2024", "7", "Seven"): a.do(f'do label-new "{l}"', f'do label "Wanderer" {l}')
    same(lambda: ana.keywords("Wanderer") - {"$seen"}, {"2024", "7", "seven"}, "labels of digits only", 15)
    a.do('do unlabel "Wanderer" 7', 'do star "Wanderer"')
    same(lambda: ana.keywords("Wanderer") - {"$seen"}, {"2024", "seven", "$flagged"}, "and off again, the others stay", 15)
    agree_on(ana, a, "the program and the server agree on every letter")
    check(not [x for x in a.model("none")["accounts"] if x["error"]], "and nobody has complained", a.model("none")["accounts"])

@test("261")
def sent_and_drafts_of_digits():
    """The mailboxes with a role have ids of digits, too: made late, by us."""
    a = app[0]
    fresh("For later")
    a.do('do snooze "For later" 3600')
    becomes(lambda: (ana.where("For later") or [""])[0] in ("snoozed", "Snoozed"), "snoozed", 15)
    a.do('do archive "For later"')
    same(lambda: ana.where("For later"), ["archive"], "archived", 15)
    note(f"{[(b['name'], b['role'], b['id']) for b in ana.boxes() if not b['name'].startswith('Shelf')]}")
    a.do('do send "Held for a while" beka@example.org later 600')
    becomes(lambda: ana.where("Held for a while") and "scheduled" in str(ana.where("Held for a while")).lower(), "it lies among the scheduled ones", 15) or note(str(ana.where("Held for a while")))
    check(until(lambda: a.tell('do unsend "Held for a while"')[0], 5, .2), "it can be taken back") # not in the very moment in which the server has it and its answer is still on the way
    same(lambda: ana.where("Held for a while"), ["drafts"], "taken back it is a draft", 15)

@test("names")
def undone_before_it_was_made():
    """The archive is made by the server while the letter is on its way out of it again."""
    a = app[0]
    check(not beka.box(role="archive"), "beka has no archive yet", beka.boxes())
    fresh("Hesitant", "beka")
    a.do('do archive "beka@example.org::Hesitant"', "cmd undo")
    a.quiet()
    time.sleep(2)
    same(lambda: beka.where("Hesitant"), ["inbox"], "archived and brought back in one breath: it lies in the inbox", 10)
    agree_on(beka, a, "the program says the same")
    check(not [x for x in a.model("none")["accounts"] if x["error"]], "nobody has complained", a.model("none")["accounts"])

@test("names")
def archive_deleted_elsewhere():
    """Another device deletes the mailbox for the archive: the next letter that is archived gets a new one."""
    a = app[0]
    for i in range(3): fresh(f"Again {i}", "beka")
    a.do('do archive "beka@example.org::Again 0"')
    same(lambda: beka.where("Again 0"), ["archive"], "the first makes it", 10)
    beka.ask("Mailbox/set", destroy=[beka.box(role="archive")["id"]], onDestroyRemoveEmails=True)
    who = lambda: next(x["id"] for x in a.model("none")["accounts"] if x["email"].startswith("beka"))
    until(lambda: not [b for b in a.model("none")["boxes"] if b["account"] == who() and b["role"] == 2], 10)
    a.do('do archive "beka@example.org::Again 1"')
    same(lambda: beka.where("Again 1"), ["archive"], "the next one makes it anew", 10)
    note(f"the program says: {[x['error'] for x in a.model('none')['accounts']]}")
    a.do('do archive "beka@example.org::Again 2"')
    same(lambda: beka.where("Again 2"), ["archive"], "and the one after", 10)

@test("names")
def snoozed_then_archived():
    """The mailbox for snoozed letters is made by the server for the first of them, and that one goes on at once."""
    a = app[0]
    fresh("Restless", "beka")
    a.do('do snooze "beka@example.org::Restless" 3600')
    until(lambda: "snoozed" in str(beka.where("Restless")), 15)
    a.do('do archive "beka@example.org::Restless"')
    a.quiet()
    time.sleep(1)
    same(lambda: beka.where("Restless"), ["archive"], "it lies in the archive and nowhere else", 5)
    agree_on(beka, a, "the program says the same")

@test("names")
def group_of_somebody_new():
    a = app[0]
    a.do('do group-new "Newcomers" gela@example.net ana@example.org')
    a.quiet()
    cards = until(lambda: (lambda l: l if len(l) == 2 else None)([c for c in ana.ask("ContactCard/get", ids=None)["list"] if c.get("kind") == "group" or "gela@" in json.dumps(c)]), 10)
    if not check(cards, "both are there", ana.ask("ContactCard/get", ids=None)["list"]): return
    group, who = sorted(cards, key=lambda c: c.get("kind") != "group")
    same(lambda: list((next(c for c in ana.ask("ContactCard/get", ids=None)["list"] if c.get("kind") == "group").get("members") or {})), [who["uid"]], "the group names its member by the uid", 8)

@test("261")
def guests_with_keys_of_digits():
    """Another program numbers the guests: ours has to answer."""
    a = app[0]
    cal = ana.ask("Calendar/get", ids=None)["list"][0]["id"]
    made = ana.ask("CalendarEvent/set", create={"x": {"@type": "Event", "calendarIds": {cal: True}, "uid": "digits-1", "title": "Numbered", "start": "2031-03-12T17:00:00", "duration": "PT1H", "timeZone": "Asia/Tbilisi",
        "organizerCalendarAddress": "mailto:outside@example.net",
        "participants": {"1": {"@type": "Participant", "calendarAddress": "mailto:outside@example.net", "roles": {"owner": True}, "participationStatus": "accepted"},
                         "2": {"@type": "Participant", "calendarAddress": "mailto:ana@example.org", "roles": {"attendee": True}, "participationStatus": "needs-action"}}}})
    if not check(made.get("created"), "the server takes it", made): return
    a.do('do sync "x"')
    if not check(until(lambda: "Numbered" in [e["title"] for e in a.json("calendar")["events"]], 15), "the program has it"): return
    a.do('do event-answer "ana@example.org::Numbered" 1')
    a.quiet()
    e = lambda: next(x for x in ana.ask("CalendarEvent/get", ids=None)["list"] if x.get("title") == "Numbered")
    note(json.dumps(e()["participants"])[:500])
    same(lambda: next(p["participationStatus"] for p in e()["participants"].values() if "ana@" in json.dumps(p)), "accepted", "the answer is on the server", 10)
    check(not [x for x in a.model("none")["accounts"] if x["error"]], "nobody has complained", [x["error"] for x in a.model("none")["accounts"]])

@test("body")
def draft_after_a_restart():
    """A draft that is opened in the next run is there with all its words, and goes on from them."""
    words = lambda: [text_of(e) for e in ana.emails(box=ana.box(role="drafts")["id"], full=True) if e["subject"] == "Goes on tomorrow"]
    a = app[0]
    a.do("cmd go-inbox", "wait 200", "cmd compose", "wait 300", "type outside@example.net", "key enter", 'click "Subject"', "type Goes on tomorrow", 'click "Letter" text', "type The work of a whole day.")
    if not check(until(lambda: "whole day" in " ".join(words()), 12), "it is saved"): return
    a.do("key esc", "wait 300")
    a = restart()
    a.do("cmd go-inbox", "wait 200", "cmd go-drafts", "wait 400", 'click "To outside@example.net, Goes on tomorrow"', "wait 1500")
    a.shot("draft-next-day")
    a.do('click "Letter" text', "key ctrl+end", "type  And one word more.")
    until(lambda: "one word more" in " ".join(words()), 12)
    time.sleep(2)
    check(len(words()) == 1 and "whole day" in words()[0] and "one word more" in words()[0], "nothing of it is lost", words())

@test("body")
def answer_from_the_list():
    """R on a row whose letter was never opened quotes the whole letter, not its first words."""
    long = " ".join(f"word{i}" for i in range(200))
    fresh("Long story", text=long + "\n")
    a = restart()
    deliver("ana", "Longer story", text=long + "\n")
    until(lambda: a.email("Longer story", "ana"), 10)
    for subject in ("Long story", "Longer story"):
        a.do("cmd go-inbox", "wait 300", 'key home')
        for _ in range(12):
            if a.tell(f"check at {subject}")[0]: break
            a.tell("key j")
        a.do("key r", "wait 600", "type My answer", "wait 300")
        d = until(lambda: next((e for e in ana.emails(box=ana.box(role="drafts")["id"], full=True) if e["subject"] == f"Re: {subject}"), None), 12)
        check(d and "word199" in text_of(d), f"{subject}: the end of it is quoted, too", d and text_of(d)[-200:])
        a.tell("key esc"); a.tell("key esc")

@test("243")
def two_desks():
    """The same draft lies open on two computers; the older one saves last."""
    a = app[0]
    words = lambda: " ".join(text_of(e) for e in ana.emails(box=ana.box(role="drafts")["id"], full=True))
    a.do("cmd go-inbox", "wait 200", "cmd compose", "wait 300", "type outside@example.net", "key enter", 'click "Subject"', "type On two desks", 'click "Letter" text', "type Begun on the first.")
    if not check(until(lambda: "Begun on the first" in words(), 12), "the first desk has saved it"): return
    b = App("two")
    b.do('expect "Welcome to Fosta"')
    sign_in(b, "ana")
    becomes(lambda: b.tell('expect "Open the inbox"')[0], "a second program signs in", 20)
    b.do("wait 300", 'click "Open the inbox"', "wait 500")
    until(lambda: b.email("On two desks"), 10)
    b.do('click "Drafts" treeitem', "wait 400", 'click "To outside@example.net, On two desks"', "wait 800")
    b.shot("desk-two")
    b.do('click "Letter" text', "key ctrl+end", "type  The long evening of work on the second desk.")
    if not check(until(lambda: "long evening" in words(), 12), "the second desk goes on with it", words()): b.quit(); return
    time.sleep(3)
    a.shot("desk-one")
    a.do('click "Letter" text', "key ctrl+end", "type  Only a word more.")
    until(lambda: "Only a word more" in words(), 12)
    time.sleep(3)
    b.do("wait 100")
    check("long evening" in words(), "what was written on the second desk is still there", words())
    note(f"drafts: {[(e['id'], text_of(e)[:200]) for e in ana.emails(box=ana.box(role='drafts')['id'], full=True)]}")
    b.quit()

@test("303")
def file_that_is_nowhere():
    """A draft of another computer lies open here; there it is thrown away, and its file with it. What is written here is saved all the same, and the letter says which file is missing."""
    a = app[0]
    up = json.loads(ana.http("/jmap/upload/" + ana.id + "/", b"the plan " * 1000, "application/pdf"))
    mark = "00112233445566778899aabb"
    made = ana.ask("Email/set", create={"n": {"mailboxIds": {ana.box(role="drafts")["id"]: True}, "keywords": {"$draft": True, "$seen": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "outside@example.net"}],
        "subject": "Plan", "messageId": [f"{mark}.{int(time.time() * 1000000):x}.0badcafe@example.org"], "bodyValues": {"t": {"value": "Begun."}}, "textBody": [{"partId": "t", "type": "text/plain"}],
        "attachments": [{"blobId": up["blobId"], "type": "application/pdf", "name": "plan.pdf"}]}})
    if not check(made.get("created"), "the other computer has saved it", made): return
    a.do("cmd go-inbox", "wait 200", "cmd go-drafts")
    d = until(lambda: a.email("Plan", "ana"), 10)
    a.do(f"draft {d['id']}")
    here = lambda: next((w for w in a.json("writing") if w["subject"] == "Plan"), {})
    if not check(until(lambda: "Begun" in here().get("text", "") and here()["files"] == 1, 8), "it is open here, with its file", here()): return
    there = lambda: [(text_of(e), [f["name"] for f in e["attachments"]]) for e in ana.emails(full=True) if e["subject"] == "Plan"]
    ana.ask("Email/set", destroy=[made["created"]["n"]["id"]])
    a.do('click "Letter" text', "key ctrl+end", "type  The work of an evening.")
    becomes(lambda: any("evening" in t for t, f in there()), "the words are saved without it", 20)
    becomes(lambda: "plan.pdf" in here().get("trouble", ""), "the letter says which file is missing", 5)
    note(f"{here().get('trouble')!r}, on the server {there()}")
    a.shot("file-missing")
    a.do('click "Letter" text', "key ctrl+end", "type  And of a morning.")
    becomes(lambda: (t := there()) and len(t) == 1 and "morning" in t[0][0], "what is written after that, too, as one draft", 20)
    a.do("wait 1000", "key ctrl+enter", "wait 4500")
    a.shot("file-missing-sent")
    note(f"sent all the same: {here()}, {a.model('none')['outbox']}, {there()}")
    a.kill(); a = app[0] = App("one"); time.sleep(3)
    check("morning" in str(there()), "nothing is lost after that", there())
    a.do("take-back Plan", "wait 500")
    check(len(open_letter("Plan")) and "morning" in open_letter("Plan")["text"], "it can be taken back out of the outbox", a.json("writing"))
    a.do('click "Throw away" button', "wait 300")
    same(lambda: a.model("none")["outbox"], [], "nothing waits", 5)

def with_file(subject, text, name, data, **more):
    """A letter with a file, put on the server behind the program's back"""
    up = json.loads(ana.http("/jmap/upload/" + ana.id + "/", data, "application/pdf"))
    return ana.ask("Email/set", create={"n": {"from": [{"email": "ana@example.org" if "$draft" in more["keywords"] else "beka@example.org"}], "to": [{"email": "outside@example.net"}], "subject": subject, "bodyValues": {"t": {"value": text}},
        "textBody": [{"partId": "t", "type": "text/plain"}], "attachments": [{"blobId": up["blobId"], "type": "application/pdf", "name": name}], **more}})["created"]["n"]["id"]
def open_letter(subject): return next((w for w in app[0].json("writing") if w["subject"] == subject), {})
def write_on(subject, *words):
    """Word after word, with a pause in which each is saved; the file stays in it"""
    there = lambda: [(text_of(e), [f["name"] for f in e["attachments"]]) for e in ana.emails(full=True) if e["subject"] == subject and "$draft" in e["keywords"]]
    for w in words:
        app[0].do('click "Letter" text', "key ctrl+end", f"type  {w}.")
        becomes(lambda: any(w in t and f for t, f in there()), f"{subject}: {w} is saved, with the file", 15)
        app[0].quiet(); time.sleep(.5)
        check(not open_letter(subject).get("trouble"), "nothing is wrong", open_letter(subject))
    return there

@test("303")
def file_of_another_program():
    """A draft from another program, which has no mark of ours; and one that has been open, saved, closed, and opened again"""
    a = app[0]
    with_file("Elsewhere", "Begun.", "plan.pdf", b"another plan " * 900, mailboxIds={ana.box(role="drafts")["id"]: True}, keywords={"$draft": True, "$seen": True})
    for run in range(2):
        d = until(lambda: next((e for e in a.emails("Elsewhere", "ana") if e["jid"][0] != "#"), None), 10)
        a.do(f"draft {d['id']}"); until(lambda: open_letter("Elsewhere").get("files") == 1, 8)
        there = write_on("Elsewhere", f"one{run}", f"two{run}", f"three{run}")
        check(len(there()) == 1, "it is one draft", there())
        a.do("key esc", "wait 300")
        a = restart()

@test("303")
def file_of_a_forwarded_letter():
    """A letter with a file is forwarded; meanwhile the letter itself is deleted for good"""
    a = app[0]
    first = with_file("Take this", "The file is in it.", "tax.pdf", b"what is owed " * 800, mailboxIds={ana.box(role="inbox")["id"]: True}, keywords={"$seen": True})
    d = until(lambda: a.email("Take this", "ana"), 10)
    a.do("cmd go-inbox", "wait 300", 'click "beka@example.org, Take this"', "wait 800", "cmd forward")
    name = until(lambda: next((w["subject"] for w in a.json("writing") if "Take this" in w["subject"]), None), 8)
    if not check(name and open_letter(name)["files"] == 1, "it is being forwarded, with its file", a.json("writing")): return
    write_on(name, "one")
    ana.ask("Email/set", destroy=[first])
    write_on(name, "two", "three")
    a.do("key esc", "wait 500")

@test("303")
def file_of_a_letter_taken_back():
    """A letter that waits on the server for its time is taken back; its file was never on this computer"""
    a = app[0]
    with_file("For Monday", "Begun.", "menu.pdf", b"soup, bread, wine " * 700, mailboxIds={ana.box(role="drafts")["id"]: True}, keywords={"$draft": True, "$seen": True})
    d = until(lambda: a.email("For Monday", "ana"), 10)
    a.do(f"draft {d['id']}"); until(lambda: open_letter("For Monday").get("files") == 1, 8)
    write_on("For Monday", "one")
    a.do("key esc", "wait 300")
    d = until(lambda: next((e for e in a.emails("For Monday", "ana") if e["jid"][0] != "#"), None), 10)
    a.do(f"draft {d['id']}", "wait 500", "later 90000")
    becomes(lambda: ana.where("For Monday") == ["scheduled"] or "Scheduled" in str(ana.where("For Monday")), "it waits on the server", 20)
    a.quiet(); time.sleep(1)
    a = restart()
    a.do("take-back For Monday", "wait 800")
    there = write_on("For Monday", "two", "three")
    check(len(there()) == 1 and "one" in there()[0][0], "it is one draft, with everything", there())

@test("243")
def left_open_on_the_first():
    """The draft is opened on the first desk, and left. On the second one goes on with it; later a word is typed on the first."""
    words = lambda: [text_of(e) for e in ana.emails(box=ana.box(role="drafts")["id"], full=True) if e["subject"] == "Left open"]
    a = app[0]
    a.do("cmd go-inbox", "wait 200", "cmd compose", "wait 300", "type outside@example.net", "key enter", 'click "Subject"', "type Left open", 'click "Letter" text', "type Begun.")
    if not check(until(lambda: words(), 12), "it is saved"): return
    a.do("key esc", "wait 300")
    a = restart()
    a.do("cmd go-inbox", "wait 200", "cmd go-drafts", "wait 400", 'click "To outside@example.net, Left open"', "wait 1500")
    # The second desk: a version of the same draft, as the same program writes it there
    old = next(e for e in ana.emails(full=True) if e["subject"] == "Left open")
    mark = old["messageId"][0].split(".")[0]
    note(f"named {old['messageId']}")
    new = f"{mark}.{int(time.time() * 1000000):x}.0badcafe@example.org"
    made = ana.ask("Email/set", create={"n": {"mailboxIds": old["mailboxIds"], "keywords": {"$draft": True, "$seen": True}, "from": old["from"], "to": old["to"], "subject": "Left open", "messageId": [new],
        "bodyValues": {"t": {"value": "Begun. A long evening of work on the second desk."}}, "textBody": [{"partId": "t", "type": "text/plain"}]}}, destroy=[old["id"]])
    check(made.get("created"), "the second desk has saved it", made)
    time.sleep(3)
    a.shot("left-open")
    a.do('click "Letter" text', "key ctrl+end", "type  One word.")
    until(lambda: "One word" in " ".join(words()), 12)
    time.sleep(2)
    check("long evening" in " ".join(words()), "what was written on the second desk is still there", words())

@test("250")
def sent_without_a_connection():
    """A letter sent offline is in sight from the first moment, over a restart, can be taken back, and goes once."""
    fresh("Are you there")
    a = app[0]
    here = lambda t: [(e["jid"][:4], e["where"]) for e in app[0].emails(t, "ana")]
    a.do("cmd go-inbox", "wait 200", 'click "Outside, Are you there"', "wait 600")
    server("stop")
    until(lambda: a.model("none")["accounts"][0]["state"] != 0, 20)
    a.do("cmd reply", "wait 400", "type I am, but nobody hears it.", "key ctrl+enter", "wait 4500")
    same(lambda: here("Re: Are you there"), [("out:", ["sent"])], "it lies in Sent", 5)
    a.shot("waiting-1")
    a.do('do send "Second thoughts" beka@example.org', "wait 200", 'do unsend "Second thoughts"')
    same(lambda: [e["where"] for e in app[0].emails("Second thoughts", "ana")], [["drafts"]], "another one is taken back: a draft again", 5)
    a.do("cmd go-sent", "wait 400")
    a.shot("waiting-2")
    a = restart(False)
    same(lambda: here("Re: Are you there"), [("out:", ["sent"])], "after a restart it still waits in sight", 10)
    t = lambda s: next((e.get("thread") for e in app[0].model(s)["emails"] if e["subject"] == s), None)
    same(lambda: t("Re: Are you there") == t("Are you there") and t("Are you there") is not None, True, "in its conversation", 5)
    server("start")
    becomes(lambda: "sent" in str(ana.where("Re: Are you there")), "it goes when the server is back", 40)
    same(lambda: [(e["jid"][:4] == "out:", e["where"]) for e in app[0].emails("Re: Are you there", "ana")], [(False, ["sent"])], "and is one letter, the server's", 40)
    same(lambda: a.model("none")["outbox"], [], "nothing waits", 10)
    check(len(ana.emails("Re: Are you there")) == 1 and not ana.where("Second thoughts") or ana.where("Second thoughts") == ["drafts"], "the one that was taken back did not go", ana.where("Second thoughts"))
    check(not beka.emails("Second thoughts"), "to nobody", beka.emails("Second thoughts"))

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
