"""351: an earlier letter of the conversation holds PGP in its text, behind words that fill the preview, and was never opened here. An answer to the letter
that quotes it is not sent, nor saved, in the clear; with an ordinary earlier letter Encrypt goes off again by itself, and it is an ordinary answer.
  RUN=earlier.py tests/app/withdraw.sh [part of a test's name]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import desks, json, kit, os, sealed_doubt, time
from kit import *
from withdraw import on_its_disk
kit.tests[:] = []
ana, beka, body = desks.ana, desks.beka, desks.body
LONG = "An ordinary sentence that says nothing at all. " * 12
def letter(subject, mid, text, more=""):
    return f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {subject}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <{mid}@example.org>\r\n{more}MIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\n{text}\r\n".encode()
@test("351")
def an_earlier_letter():
    desks.two_desks(); A = desks.A; sealed_doubt.keys(A)
    for shut in (False, True):
        s, m = f"Earlier {shut}", f"early{shut}"
        A.line.set("on"); time.sleep(1)
        deliver("ana", s, raw=letter(s, m, LONG + ("\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nhQEMA\r\n-----END PGP MESSAGE-----" if shut else "")), mail_from="beka@example.org")
        until(lambda: ana.email(s), 10)
        deliver("ana", "Re: " + s, raw=letter("Re: " + s, m + "2", "Did you see it?", f"In-Reply-To: <{m}@example.org>\r\nReferences: <{m}@example.org>\r\n"), mail_from="beka@example.org")
        e = until(lambda: A.a.email("Re: " + s), 20)
        if not check(e, f"{s}: both are here"): continue
        for how in ("quick", "slow"):  # the line answers at once, or every word takes a second and a half
            w = f"{how}{'shut' if shut else 'open'}words"
            A.do("cmd go-inbox", "wait 300")
            if how == "slow": A.quit(); A.start(); A.do("cmd go-inbox", "wait 300"); A.line.set(1.5)
            n = len(A.writing()); A.tell(f'rclick "Beka Test, Re: {s}" listitem') if A.tell(f'expect "Beka Test, Re: {s}" listitem')[0] else A.tell(f'rclick "Beka, me, {s}" listitem') if A.tell(f'expect "Beka, me, {s}" listitem')[0] else A.tell(f'rclick "Beka Test, {s}" listitem')
            A.do("wait 200", 'click "Reply" menuitem'); until(lambda: len(A.writing()) > n, 15); A.a.shot(f"earlier-{shut}-{how}-0")
            A.do('click "Letter" text', f"type {w}", "wait 500"); first = [v["encrypt"] for v in A.writing()]
            A.line.set("on"); time.sleep(6); A.a.shot(f"earlier-{shut}-{how}-1"); now = [v["encrypt"] for v in A.writing() if w in v["text"]]
            note(f"{s}, {how}: Encrypt after half a second {first}, then {now}; words on the server {bool(on_its_disk(w))}")
            check(now == [shut], f"{s}, {how}: Encrypt is {'on' if shut else 'off'} once it is known", A.writing())
            check(bool(on_its_disk(w)) != shut, f"{s}, {how}: {'nothing of it is there in the clear' if shut else 'it is an ordinary draft'}")
            if not shut and how == "slow":
                A.do("key ctrl+enter"); check(until(lambda: [x for x in beka.emails(full=True) if w in body(x) and x["bodyStructure"]["type"] != "multipart/encrypted"], 30), "and it is sent as ever")
            for _ in range(4):
                if not A.writing(): break
                A.tell('click "Throw away" button'); A.tell("wait 400")
def old(raw):
    """In another mailbox, and older than what is fetched ahead"""
    box = ana.box("Old") or ana.ask("Mailbox/set", create={"x": {"name": "Old"}})["created"]["x"]
    up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), raw, "message/rfc822"))
    r = ana.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {box["id"]: True}, "keywords": {"$seen": True}, "receivedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() - 90 * 86400))}})
    check(r.get("created"), "an old letter lies there", r)
@test("471")
def what_was_chosen_stays():
    """Encrypt is on by itself, the person says that it stays, by Esc on the question; then the earlier letter turns out to be ordinary: over a restart, a sending and Undo"""
    A = desks.A
    for how in ("at once", "restart", "undo"):
        s, m, w = f"Chosen {how}", f"chosen{how.replace(' ', '')}", f"chosen{how.replace(' ', '')}words"
        A.line.set("on"); time.sleep(1)
        A.quiet(); A.quit(); old(letter(s, m, LONG))
        deliver("ana", "Re: " + s, raw=letter("Re: " + s, m + "2", "Did you see it?", f"In-Reply-To: <{m}@example.org>\r\nReferences: <{m}@example.org>\r\n"), mail_from="beka@example.org")
        until(lambda: ana.email("Re: " + s), 10); A.start()
        if not check(until(lambda: A.a.email("Re: " + s) and A.a.email(s), 20), f"{how}: both are here"): continue
        check(A.a.email(s)["body"] != 2, f"{how}: and the earlier one was not loaded", A.a.emails(s)); A.do("cmd go-inbox", "wait 300"); A.line.set("held")
        row = next((r for r in (f"Beka Test, Re: {s}", f"Beka Test, {s}", f"Beka, {s}") if A.tell(f'expect "{r}" listitem')[0]), None)
        A.tell(f'rclick "{row}" listitem'); A.do("wait 200", 'click "Reply" menuitem'); until(A.writing, 15)
        A.do('click "Letter" text', f"type {w}", "wait 300")
        for step in ('click "More"', "wait 150", 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "wait 200"): A.tell(step)
        asked = until(lambda: A.tell('expect "Turn Encrypt off?" heading')[0], 5); A.a.shot(f"chosen-{m}-asks"); A.do("key esc", "wait 300")
        check(asked, f"{how}: it asks"); check(not A.tell('tells "Turn Encrypt off?"')[0] and A.writing(), f"{how}: and Esc closes only the question", A.writing())
        if how == "restart": A.quit(); A.start(wait=False); time.sleep(2)
        A.line.set("on"); time.sleep(8); A.a.shot(f"chosen-{m}")
        mine = lambda: [v["encrypt"] for v in A.writing() if w in v["text"]]
        check(mine() == [True] and not on_its_disk(w), f"{how}: it stays, and nothing of it is on the server in the clear", A.writing())
        if how == "restart": A.tell(f'click "Re: {s}" tab'); A.tell("wait 500")
        A.do("key ctrl+enter"); time.sleep(1.5)
        if how == "undo":
            A.tell('click "Undo" button'); A.tell("wait 3000"); check(mine() == [True] and not on_its_disk(w), f"{how}: taken back it is still to be encrypted", A.writing()); A.do("key ctrl+enter")
        got = until(lambda: [x for x in beka.emails("Re: " + s, full=True)], 40)
        check(got and got[0]["bodyStructure"]["type"] == "multipart/encrypted" and not on_its_disk(w), f"{how}: and it goes out encrypted", got and got[0]["bodyStructure"]["type"])
if __name__ == "__main__":
    code = kit.run(names)
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
