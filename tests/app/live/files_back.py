"""437: files that lie elsewhere or did not come. A draft with a file in a mailbox that somebody shares is gone on with: the file comes along whole. A file
attached without a connection goes when there is one, also a picture in the text, and also when the letter was closed meanwhile.
  RUN=files_back.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import base64, desks, kit, os, time
from kit import *
ana, beka, body = desks.ana, desks.beka, desks.body
DATA = os.urandom(40000)

@test("437")
def somebody_elses_draft():
    every = {x: True for x in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}
    check(beka.ask("Mailbox/set", create={"x": {"name": "Team", "shareWith": {ana.id: every}}}).get("created"), "beka shares a mailbox")
    raw = ("From: beka@example.org\r\nTo: beka@example.org\r\nSubject: Begun by her\r\nMessage-ID: <begun@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/html\r\n\r\n<p>hers</p>\r\n"
           "--b\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=tide.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(DATA).decode().replace("\n", "\r\n") + "--b--\r\n").encode()
    deliver("beka", "Begun by her", raw=raw); e = until(lambda: beka.email("Begun by her"), 10)
    beka.ask("Email/set", update={e["id"]: {"mailboxIds": {beka.box("Team")["id"]: True}, "keywords": {"$draft": True, "$seen": True}}})
    desks.two_desks(); A = desks.A
    if not check(until(lambda: A.a.email("Begun by her"), 30), "it is seen here"): return
    for secret in (False, True):
        n = len(A.writing()); A.do(f"draft {A.drafts('Begun by her')[-1]['id']}"); until(lambda: len(A.writing()) > n, 8)  # hers, and not the one just sent, which changes its number while it is filed
        A.tell("wait 2500"); w = A.writing()
        check(w and w[-1]["files"] == 1 and not w[-1]["file_error"], "it opens with its file", w); A.a.shot(f"back-hers-{secret}")
        if secret: A.do("key esc", "wait 500"); continue
        A.do('click "Letter" text', "key ctrl+end", "type andours", "wait 1500", "key ctrl+enter", "wait 1500"); A.a.shot("back-hers-sent")
        got = until(lambda: next((x for x in beka.emails("Begun by her", full=True) if "andours" in body(x) and "$draft" not in x["keywords"]), None), 25)
        check(got and len(got["attachments"]) == 1 and beka.blob(got["attachments"][0]["blobId"]) == DATA, "it arrives, and the file with it, to the byte", got and got["attachments"])

@test("437")
def attached_without_a_connection():
    A, B = desks.A, desks.B
    path = f"{DIR}/tide.bin"
    with open(path, "wb") as f: f.write(DATA)
    for how in ("open", "closed", "picture"):
        s = f"Tide {how}"
        A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 30)
        if not desks.begin(s): continue
        A.line.set("cut"); until(lambda: A.a.model("none")["accounts"][0]["state"] != 0, 25)
        if how == "picture": A.do(f"clip image/png {TOP}/tests/media/p2-8.png", 'click "Letter" text', "key ctrl+end", "key ctrl+v", "wait 6000")
        else: A.do(f'drop "Letter" text {path}', "wait 6000")
        note(f"{how}: without a connection: {[(w['files'], w['file_error']) for w in A.writing()]}"); A.a.shot(f"back-{how}-cut")
        if how == "closed": A.quit(); A.start(wait=False); time.sleep(2); A.tell(f'click "{s}" tab'); A.tell("wait 500"); note(f"after a restart: {A.writing()}")
        A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 40)
        ok = until(lambda: next((e for e in desks.drafts() if e["subject"] == s and e["attachments"]), None), 30)
        A.a.shot(f"back-{how}-on")
        check(ok, f"{how}: the draft on the server has it", (A.writing(), desks.shown()))
        if ok and how != "picture": check(ana.blob(ok["attachments"][0]["blobId"]) == DATA, f"{how}: to the byte")
        if not A.writing(): A.open("begun")
        A.do("key ctrl+enter", "wait 1500"); got = until(lambda: next((x for x in beka.emails(s, full=True)), None), 25)
        check(got and got["attachments"], f"{how}: it can be sent, and arrives with it", A.writing()); A.a.shot(f"back-{how}-sent"); A.close()

@test("558")
def taken_out_and_attached_again():
    """From 64 KB on an upload is spared when the same bytes went up a moment ago, and the server's name for them is the one of then"""
    A = desks.A; path = f"{DIR}/again.bin"
    A.line.set("on"); until(lambda: A.a.model("none")["accounts"][0]["state"] == 0, 30)
    has = lambda s, n: until(lambda: next((e for e in desks.drafts() if e["subject"] == s and len(e["attachments"]) == n), None), 20)
    for turn in range(3): # the last one is small, and goes up anew each time
        s = f"Again {turn}"; big = os.urandom(90000 if turn < 2 else 5000)
        with open(path, "wb") as f: f.write(big)
        if not desks.begin(s): continue
        A.do(f'drop "Letter" text {path}', "wait 1500"); was = has(s, 1); check(was, f"{s}: the draft on the server has the file", desks.shown())
        A.do('click "Remove" button', "wait 300"); check(has(s, 0), f"{s}: taken out, there too", desks.shown())
        def there(blob):
            try: return len(ana.blob(blob))
            except Exception as e: return str(e)[:60]
        old = was["attachments"][0]["blobId"]; note(f"its name in the version that is gone: {old}: {there(old)}; that version: {ana.ask('Email/get', ids=[was['id']])['notFound']}")
        A.do(f'drop "Letter" text {path}', "wait 1500"); ok = has(s, 1)
        A.a.shot(f"back-again-{turn}")
        check(ok and ana.blob(ok["attachments"][0]["blobId"]) == big and not A.writing()[-1]["file_error"], f"{s}: attached again, it is there to the byte", (A.writing(), desks.shown()))
        if turn == 1: # taken out and attached once more, and sent before the draft is saved again
            A.do('click "Remove" button', "wait 300"); check(has(s, 0), f"{s}: taken out once more")
            A.do(f'drop "Letter" text {path}', "wait 200")
        A.do("key ctrl+enter", "wait 1500")
        got = until(lambda: next((x for x in beka.emails(s, full=True)), None), 25)
        check(got and len(got["attachments"]) == 1 and beka.blob(got["attachments"][0]["blobId"]) == big, f"{s}: it goes, and arrives with the file", (A.writing(), A.a.tell("outbox") if not got else "")); A.close()

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
