"""Drafts and letters, from the keys in the composer to the bytes in beka's mailbox."""
from kit import *
from world import *
import world, hashlib, random, struct, zlib

def put_away():
    """No letter of an earlier test stands in the way."""
    for _ in range(4):
        if app[0].tell("check writing 0")[0]:
            break
        app[0].tell('click "Throw away" button')
    ana.ask("Email/set", destroy=[d["id"] for d in drafts()])
def drafts(s=ana):
    return s.emails(box=s.box(role="drafts")["id"], full=True)
def body(e):
    parts = (e["htmlBody"] or []) + (e["textBody"] or [])
    return "\n".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in parts)
def compose(to, subject, text):
    a = app[0]
    a.do("cmd compose", "wait 300", f"type {to}", "key enter", "wait 100", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {text}")
def png(w, h, seed):
    r = random.Random(seed)
    rows = b"".join(b"\0" + bytes(r.randrange(256) for _ in range(w * 3)) for _ in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
def sent_and_there(subject, seconds=14):
    e = until(lambda: beka.email(subject, full=True), seconds)
    check(e, f"\"{subject}\" is in beka's mailbox")
    same(lambda: ana.where(subject), ["sent"], "and in ana's sent mail, once and only there")
    check(len(beka.emails(subject)) == 1, "it came once", [e["id"] for e in beka.emails(subject)])
    same(lambda: [sorted(e["keywords"]) for e in ana.emails(subject)], [["$seen"]], "and ana has one copy, once its drafts are tidied away", 5)
    return e

@test("W01", "W02", "W08", "W09")
def write_and_send():
    a = app[0]
    compose("beka@example.org", "First letter", "Dear Beka, the kettle is on. ფოსტა მუშაობს.")
    a.shot("writing")
    d = until(lambda: drafts(), 12)
    if check(d, "the draft is on the server while one writes"):
        check(d[-1]["subject"] == "First letter" and "$draft" in d[-1]["keywords"], "as a draft", d[-1]["keywords"])
    a.do("type  And one more sentence.")
    becomes(lambda: any("one more sentence" in body(x) for x in drafts()), "what is added is saved, too", 12)
    same(lambda: len(drafts()), 1, "in place of the old copy")
    a.do('click "Send" button', "check writing 0")
    time.sleep(1)
    check(beka.email("First letter") is None, "it waits a moment")
    o = a.model()["outbox"]
    check(len(o) == 1 and o[0]["state"] in (0, 1), "in the outbox", o)
    a.do('click "Undo"', "wait 300", "check writing 1")
    time.sleep(4)
    check(beka.email("First letter") is None, "taken back, it does not go")
    check(a.model()["outbox"] == [], "and the outbox is empty")
    same(lambda: len(drafts()), 1, "it is a draft again")
    a.do('click "Send" button', "check writing 0")
    e = sent_and_there("First letter")
    if e:
        check("ფოსტა მუშაობს." in body(e) and "one more sentence" in body(e), "word for word", body(e)[:300])
        check(e["from"][0] == {"name": "Ana Test", "email": "ana@example.org"}, "from Ana Test", e["from"])
        types = sorted(p["type"] for p in e["htmlBody"] + e["textBody"])
        check(types == ["text/html", "text/plain"], "as HTML and as text", types)
    same(lambda: len(drafts()), 0, "the draft is gone")
    same(lambda: a.email("First letter", "beka") and a.email("First letter", "beka")["where"], ["inbox"], "it arrives in the program's other account")

@test("W08")
def drafts_live():
    a = app[0]
    compose("", "Slow thoughts", "One.")
    until(lambda: drafts(), 12)
    a.do("key esc", "wait 300")
    a.tell('click "Save"')
    same(lambda: a.model()["emails"] and len(drafts()), 1, "closing keeps the draft")
    a.do("cmd go-drafts", "wait 300")
    a.shot("drafts")
    ok = a.tell('click "Slow thoughts"')[0] or a.tell('dclick 420 110')[0]
    a.do("wait 400")
    if a.tell("check writing 1")[0]:
        a.do('click "Letter" text', "key ctrl+end", "type  Two.")
        becomes(lambda: any("Two." in body(x) for x in drafts()), "a draft can be continued", 12)
        same(lambda: len(drafts()), 1, "there is one of it")
        a.shot("continued")
        ok, why = a.tell('click "Throw away" button')
        check(ok, "there is a way to discard it", why)
        a.do("wait 300")
        becomes(lambda: not drafts(), "discarded, it is gone from the server", 18)
    else:
        a.shot("draft-not-opened")
        check(False, "a draft opens in the composer")
    # Written elsewhere
    ana.ask("Email/set", create={"d": {"mailboxIds": {ana.box(role="drafts")["id"]: True}, "keywords": {"$draft": True, "$seen": True}, "from": [{"email": "ana@example.org"}],
            "to": [{"email": "beka@example.org"}], "subject": "From the phone", "bodyValues": {"t": {"value": "Begun on the phone"}}, "textBody": [{"partId": "t", "type": "text/plain"}]}})
    becomes(lambda: a.email("From the phone"), "a draft from another device appears")
    ana.ask("Email/set", destroy=[x["id"] for x in drafts()])
    becomes(lambda: not a.email("From the phone"), "and goes when it is deleted there")

@test("W01", "W18", "R01")
def reply_and_forward():
    put_away()
    a = app[0]
    first = deliver("ana", "Question", text="What time is it over there?\n", frm="Dato <dato@example.org>", headers={"To": "ana@example.org", "Cc": "Beka <beka@example.org>"})
    until(lambda: a.email("Question"))
    a.do("cmd go-inbox", "wait 100", 'click "Dato, Question"', "wait 500", "cmd reply-all", "wait 500", "type Tea time.", "wait 200")
    a.shot("reply")
    a.do('click "Send" button')
    e = sent_and_there("Re: Question")
    if e:
        check(e["inReplyTo"] == [first] and first in (e["references"] or []), "it says what it answers", (e["inReplyTo"], e["references"]))
        check([x["email"] for x in e["to"]] == ["dato@example.org"] and [x["email"] for x in e["cc"] or []] == ["beka@example.org"], "to all, but not to oneself", (e["to"], e["cc"]))
        check("Tea time." in body(e) and "What time is it over there?" in body(e), "with the question quoted")
    same(lambda: "$answered" in ana.keywords("Question"), True, "the question is marked answered")
    check(a.email("Question")["thread"] == a.email("Re: Question", "ana")["thread"], "one conversation")
    a.do('do archive "Re: Question"')
    # Forward, with its file
    data = bytes(random.Random(3).randrange(256) for _ in range(30000))
    raw = (b"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: With a file\r\nMessage-ID: <file1@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=xx\r\n\r\n"
           b"--xx\r\nContent-Type: text/plain\r\n\r\nSee the file.\r\n--xx\r\nContent-Type: application/octet-stream; name=\"noise.bin\"\r\nContent-Disposition: attachment; filename=\"noise.bin\"\r\nContent-Transfer-Encoding: base64\r\n\r\n"
           + base64.encodebytes(data).replace(b"\n", b"\r\n") + b"--xx--\r\n")
    deliver("ana", "With a file", raw=raw)
    until(lambda: a.email("With a file"))
    for how, subject in (("forward", "Fwd: With a file"), ("forward-file", "Fwd: With a file")):
        a.do("cmd go-inbox", "wait 100", 'click "Outside, With a file"', "wait 600", f"cmd {how}", "wait 600", "type beka@example.org", "key enter", "wait 200", 'click "Send" button', "check writing 0")
        e = until(lambda: beka.email(subject, full=True), 14)
        if check(e, f"{how}: it arrives"):
            files = e["attachments"]
            if how == "forward":
                check([f["name"] for f in files] == ["noise.bin"] and beka.blob(files[0]["blobId"]) == data, "the file is there, byte for byte", files)
                check("See the file." in body(e), "and the text")
            else:
                check([f["type"] for f in files] == ["message/rfc822"], "as a letter in a letter", files)
                inner = files and beka.blob(files[0]["blobId"])
                check(inner and base64.encodebytes(data).replace(b"\n", b"\r\n") in inner and b"Message-ID: <file1@example.net>" in inner, "untouched")
        same(lambda: "$forwarded" in ana.keywords("With a file"), True, "marked as forwarded")
        beka.ask("Email/set", destroy=[x["id"] for x in beka.emails(subject)])
        ana.ask("Email/set", destroy=[x["id"] for x in ana.emails(subject)])

@test("W06", "W07", "N07", "R08")
def files_and_pictures():
    put_away()
    a = app[0]
    big = bytes(random.Random(1).getrandbits(8) for _ in range(3_000_000))
    pic = png(60, 40, 5)
    for name, data in (("big file ფაილი.bin", big), ("pasted.png", pic), ("empty.txt", b"")):
        with open(f"{DIR}/{name}", "wb") as f:
            f.write(data)
    compose("beka@example.org", "Files", "Three things. ")
    a.do(f'drop "Letter" {DIR}/big file ფაილი.bin', "wait 300", f"clip image/png {DIR}/pasted.png", "key ctrl+v", "wait 500")
    a.shot("files")
    a.do('click "Send" button')
    if not a.tell("check writing 0")[0]:
        a.shot("files-asks")
        a.tell('click "Send anyway"')
        a.do("check writing 0")
    e = sent_and_there("Files", 25)
    if e:
        files = {f["name"]: f for f in e["attachments"]}
        got = [f for f in e["attachments"] if f["name"] == "big file ფაილი.bin"]
        check(got and beka.blob(got[0]["blobId"]) == big, "3 MB arrive byte for byte, the name in two scripts", list(files))
        inline = [f for f in e["attachments"] if f["type"] == "image/png"]
        if not inline:  # some servers leave pictures in the text out of `attachments`
            def walk(p):
                return [p] + [x for c in p.get("subParts") or [] for x in walk(c)]
            inline = [p for p in walk(e["bodyStructure"]) if p["type"] == "image/png"]
        check(inline and beka.blob(inline[0]["blobId"]) == pic, "the pasted picture, too", inline)
        check(inline and inline[0]["cid"] and f"cid:{inline[0]['cid']}" in body(e), "and it stands in the text", (inline and inline[0].get("cid"), body(e)[:300]))
    becomes(lambda: a.email("Files", "beka"), "the other account has it")
    ok, answer = a.tell('do body "beka@example.org::Files"')
    check(ok, "and can open it", answer)
    check("big file ფაილი.bin" in a.email("Files", "beka")["files"], "with the name of the file", a.email("Files", "beka")["files"])

@test("R01", "W01")
def empty_html_part():
    """Some gateways send an HTML part with nothing in it beside the words (221)."""
    put_away()
    a = app[0]
    deliver("ana", "Hollow", raw="From: Old Shop <mail@oldshop.example>\r\nTo: ana@example.org\r\nSubject: Hollow\r\nMessage-ID: <hollow@oldshop.example>\r\nMIME-Version: 1.0\r\n"
            "Content-Type: multipart/alternative; boundary=x\r\n\r\n--x\r\nContent-Type: text/plain\r\n\r\nThe quokka is only in the plain part.\r\n"
            "--x\r\nContent-Type: text/html\r\n\r\n<html><head></head><body></body></html>\r\n--x--\r\n")
    becomes(lambda: a.email("Hollow", "ana"), "it arrives")
    a.do("cmd go-inbox", "wait 300", 'click "Old Shop, Hollow"', "wait 600")
    same(lambda: "Hollow" in a.json("ids quokka")["subjects"], True, "and is found by its words")
    a.do("cmd reply", "wait 500", "type My answer")
    d = until(lambda: next((x for x in drafts() if "My answer" in body(x)), None), 10)
    check(d and "quokka is only" in body(d), "the answer quotes the words", d and body(d)[:300])
    put_away()
    a.do("key esc")

@test("W10", "C09")
def send_later():
    put_away()
    a = app[0]
    t = time.time()
    a.do('do send "Tomorrow" beka@example.org later 3600')
    check([(o["subject"], o["state"]) for o in a.model()["outbox"]] == [("Tomorrow", 3)], "it is listed as scheduled")
    a.quiet()
    note(f"the server can hold letters itself: {a.model()['accounts'][0]['later']}")
    time.sleep(1.5)
    check(beka.email("Tomorrow") is None, "it does not go yet")
    held = ana.ask("EmailSubmission/get", ids=None)["list"]
    note(f"submissions waiting on the server: {[(x['undoStatus'], x['sendAt']) for x in held if x['undoStatus'] == 'pending']}")
    a.do('do unsend "Tomorrow"')
    check(a.model()["outbox"] == [], "and can be taken back")
    until(lambda: not [x for x in ana.ask("EmailSubmission/get", ids=None)["list"] if x["undoStatus"] == "pending"])
    check(not [x for x in ana.ask("EmailSubmission/get", ids=None)["list"] if x["undoStatus"] == "pending"], "on the server, too")
    same(lambda: [d["subject"] for d in drafts()], ["Tomorrow"], "it is a draft again")
    ana.ask("Email/set", destroy=[d["id"] for d in drafts()])
    a.do('do send "In five seconds" beka@example.org later 5')
    time.sleep(2)
    check(beka.email("In five seconds") is None, "not after two seconds")
    e = until(lambda: beka.email("In five seconds"), 20)
    check(e, "but after five")
    check(len(beka.emails("In five seconds")) == 1, "once")
    same(lambda: ana.where("In five seconds"), ["sent"], "and it lies in sent", 15)
    same(lambda: a.model()["outbox"], [], "nothing waits", 15)
    box = next((b for b in a.model("none")["boxes"] if b["role"] == 8 and b["account"] == 1), None)
    if box:
        same(lambda: next(b["total"] for b in a.model("none")["boxes"] if b["id"] == box["id"]), 0, "the mailbox for scheduled letters is empty again")
    a.do('do send "Anybody" beka@example.org remind 8')
    until(lambda: ana.where("Anybody") == ["sent"], 10)
    same(lambda: "inbox" in ana.where("Anybody"), True, "without an answer the letter comes back to the inbox", 20)

@test("C09")
def later_from_elsewhere():
    """A letter that another computer has put there for later says when it goes; taken back there, it says that nothing sends it (886)"""
    a = app[0]
    box = ana.box(name="Scheduled") or ana.box(role="scheduled")
    if not box: ana.ask("Mailbox/set", create={"s": {"name": "Scheduled"}}); box = ana.box(name="Scheduled")
    me = ana.ask("Identity/get", ids=None)["list"][0]["id"]
    made = ana.ask("Email/set", create={"e": {"mailboxIds": {box["id"]: True}, "keywords": {"$seen": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": "From elsewhere",
                   "textBody": [{"partId": "t", "type": "text/plain"}], "bodyValues": {"t": {"value": "Later."}}}})["created"]["e"]["id"]
    sub = ana.ask("EmailSubmission/set", create={"s": {"identityId": me, "emailId": made, "envelope": {"mailFrom": {"email": "ana@example.org", "parameters": {"HOLDFOR": "7200"}}, "rcptTo": [{"email": "beka@example.org"}]}}})["created"]["s"]["id"]
    until(lambda: a.email("From elsewhere"), 10)
    a.do('click "Scheduled" treeitem', "wait 400", 'click "To beka@example.org, From elsewhere"', "wait 500")
    until(lambda: a.tell('expect "Goes out"')[0], 8)
    check(a.tell('expect "Goes out"')[0], "it says when it goes") or a.shot("elsewhere-goes")
    ana.ask("EmailSubmission/set", update={sub: {"undoStatus": "canceled"}})
    until(lambda: a.tell('expect "No time is set for this letter."')[0], 10)
    check(a.tell('expect "No time is set for this letter."')[0], "and that nothing sends it") or a.shot("elsewhere-not")
    ana.ask("Email/set", destroy=[made]); a.do("cmd go-inbox")

@test("A05", "W17")
def identities():
    a = app[0]
    i = ana.ask("Identity/get", ids=None)["list"]
    check([x["email"] for x in a.model()["accounts"][0]["identities"]] == [x["email"] for x in i], "identities are the server's", (a.model()["accounts"][0]["identities"], i))
    ana.ask("Identity/set", update={i[0]["id"]: {"htmlSignature": "<p>Ana, by the window</p>"}})
    a.do('do sync "x"')
    becomes(lambda: "by the window" in a.model()["accounts"][0]["identities"][0]["signature"], "a signature written elsewhere arrives")
    a.do("cmd compose", "wait 1500")  # until the letter stands still: a click on what still moves goes beside it
    a.shot("signature")
    a.do('expect "Signature"', 'click "Throw away" button', "wait 200", "check writing 0")

@test("N06")
def refused():
    a = app[0]
    a.do('do send "Nobody there" nobody@example.org')
    got = until(lambda: [o for o in a.model()["outbox"] if o["state"] == 2] or [x for x in a.model()["accounts"] if x["error"]] or a.email("Nobody there") and None, 12)
    note("a letter to somebody who does not exist: " + json.dumps(got, ensure_ascii=False)[:400])
    check(got, "a letter that cannot go says so")
    a.shot("refused")
    a.do("cmd go-inbox", "wait 300", 'expect "Your letter “Nobody there” could not be sent." alert')
    a.shot("refused-elsewhere")
    a.do('click "Show" button', "wait 600", "check box Sent", "check letter Nobody there", "cmd go-inbox", "wait 300", 'absent "Your letter “Nobody there” could not be sent." alert')
    a.do("cmd go-sent", "wait 500", 'expect "To nobody@example.org, Nobody there" listitem')
    a.shot("refused-row")
    a.do('rclick "To nobody@example.org, Nobody there" listitem', "wait 300", 'expect "Take back" menuitem')
    a.shot("refused-menu")
    a.do('click "Try again" menuitem')
    check(until(lambda: [o for o in a.model()["outbox"] if o["state"] == 2 and o["error"]], 15), "tried again, it is refused again, and stays", a.model()["outbox"])
    a.do('click "To nobody@example.org, Nobody there" listitem', "wait 700")
    a.shot("refused-open")
    a.do('do unsend "Nobody there"')
    check(a.model()["outbox"] == [], "and it can be taken back to be corrected")
    ana.ask("Email/set", destroy=[d["id"] for d in drafts()])
