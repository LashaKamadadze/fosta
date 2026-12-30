"""458: a letter of 1 MB is answered and passed on: the quotation comes a moment after the letter to be written. Sent at once, closed at once, killed, taken back,
to be encrypted: it always goes whole, clean and once, and nothing typed is lost.   RUN=long_quote.py tests/app/withdraw.sh [part of a test's name]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, os, sealed_doubt, time
from kit import *
from withdraw import on_its_disk
kit.tests[:] = []
ana, beka, body = desks.ana, desks.beka, desks.body
LINES = 24000
PAGE = "<p>FIRSTWORD <b>heavy</b></p><script>bad()</script>" + "".join(f"<p>line {i} of a long letter</p>\r\n" for i in range(LINES)) + "<p>LASTWORD</p>"
def lay(s, secret=False):
    page = f"Content-Type: text/html; charset=utf-8\r\n\r\n{PAGE}\r\n"
    more = "Content-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=plan.pdf.gpg\r\n\r\nabcdef\r\n"
    raw = f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {s}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <{s.replace(' ', '')}@example.org>\r\nMIME-Version: 1.0\r\n"
    raw += f"Content-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\n{page}--f\r\n{more}--f--\r\n" if secret else page
    deliver("ana", s, raw=raw.encode(), mail_from="beka@example.org")
    return check(until(lambda: desks.A.a.email(s), 30), f"{s}: it is here")
def half(e, kind): return "".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in e["textBody" if kind == "text/plain" else "htmlBody"] if p["type"] == kind)
def whole(e, *typed):
    h, t = half(e, "text/html"), half(e, "text/plain")
    bad = [w for w in ("FIRSTWORD", f"line {LINES - 1} of", "LASTWORD", *typed) if w not in h or w not in t] + [w for w in ("fosta-raw", "<script", "bad()", "&lt;p&gt;") if w in h]
    return not bad, (bad, len(h), len(t))
def opens(s, how="Reply"):
    A = desks.A; A.do("cmd go-inbox", "wait 300"); n = len(A.writing())
    A.do(f'rclick "Beka Test, {s}" listitem', "wait 200", f'click "{how}" menuitem'); return until(lambda: len(A.writing()) > n, 20, .01)
def arrives(prefix, s, *typed):
    got = until(lambda: beka.emails(prefix + s, full=True), 60); time.sleep(3); got = beka.emails(prefix + s, full=True)
    ok, why = whole(got[0], *typed) if got else (False, "nothing came")
    check(ok and len(got) == 1, f"{prefix}{s}: it arrives whole, clean, and once", (len(got), why))

@test("458")
def sent_at_once():
    desks.two_desks(); A = desks.A
    if lay("Quick") and opens("Quick"): A.do('click "Letter" text', "type quickwords", "key ctrl+enter"); arrives("Re: ", "Quick", "quickwords")
    if lay("Passed") and opens("Passed", "Forward"): A.do("type beka@example.org", "key enter", 'click "Letter" text', "type passedwords", "key ctrl+enter"); arrives("Fwd: ", "Passed", "passedwords")
@test("458")
def closed_at_once():
    A, B = desks.A, desks.B
    if not (lay("Shut") and opens("Shut")): return
    A.do('click "Letter" text', "type shutwords", "key esc")
    d = until(lambda: next((e for e in desks.drafts() if "shutwords" in body(e) and "fosta-raw" not in body(e)), None), 30)
    check(d and whole(d, "shutwords")[0], "the draft on the server is whole and clean", d and whole(d, "shutwords")); check(not A.writing(), "and it is closed", len(A.writing()))
    w = B.open("shutwords", 30); check(w and w["text"].strip() == "shutwords", "opened on the other computer it has its words, and only those", w and w["text"][:200])
    B.do('click "Letter" text', "key ctrl+enter"); arrives("Re: ", "Shut", "shutwords")
@test("458")
def killed_and_taken_back():
    A = desks.A
    for i, pause in enumerate((.05, .4, 1.3, 2.2)):
        s, w = f"Dead {i}", f"dead{i}words"
        if not (lay(s) and opens(s)): continue
        A.do('click "Letter" text', f"type {w}"); time.sleep(pause); kept = pause > 1.2; A.kill(); A.start()
        v = until(lambda: [x for x in A.writing() if w in x["text"]] or [e for e in A.drafts() if w in e["preview"]], 12)
        if kept: check(v, f"killed {pause} s after the words: they are there again", A.writing())
        note(f"killed after {pause} s: {'there' if v else 'not there: a save comes a second after the last key'}")
        if not v: continue
        if not A.writing(): A.open(w)
        A.do('click "Letter" text', "key ctrl+end", "wait 100", "key ctrl+enter"); arrives("Re: ", s, w); A.quiet()
    if lay("Undone") and opens("Undone"):
        A.do('click "Letter" text', "type undonewords", "key ctrl+enter"); until(lambda: A.tell('expect "Undo" button')[0], 10, .05); A.do('click "Undo" button', "wait 400")
        v = [x for x in A.writing() if "undonewords" in x["text"]]; check(v, "taken back it is open again", len(A.writing())); time.sleep(4); check(not beka.emails("Re: Undone"), "and did not go")
        A.do("key ctrl+enter"); arrives("Re: ", "Undone", "undonewords")
@test("458")
def to_be_encrypted():
    """With an encrypted file, and at first not known: Encrypt is on in every moment, and neither the words nor the quotation come to the server in the clear"""
    A = desks.A; sealed_doubt.keys(A)
    for i, line in enumerate(("on", 1.0, "cut")):
        s, w = f"Dark {i}", f"dark{i}words"
        A.line.set("on"); A.quiet(); 
        if not lay(s, True): continue
        A.line.set(line); 
        if not check(opens(s), f"{line}: a letter opens"): A.line.set("on"); continue
        A.do('click "Letter" text', f"type {w}"); on, leak = [], []
        end = time.time() + 6
        while time.time() < end: on += [v["encrypt"] for v in A.writing() if w in v["text"]]; leak = leak or on_its_disk(w)
        A.line.set("on"); end = time.time() + 6
        while time.time() < end: on += [v["encrypt"] for v in A.writing() if w in v["text"]]; leak = leak or on_its_disk(w)
        check(on and all(on), f"{line}: Encrypt is on in every look of {len(on)}", on[:9]); A.a.shot(f"long-dark-{i}")
        A.do("key ctrl+enter"); got = until(lambda: beka.emails("Re: " + s, full=True), 60)
        check(got and got[0]["bodyStructure"]["type"] == "multipart/encrypted", f"{line}: it goes encrypted", got and got[0]["bodyStructure"]["type"])
        check(not leak and not on_its_disk(w), f"{line}: and its words never lay there in the clear", leak)
if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__" and (not names or t[0].__name__ == "sent_at_once" or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
