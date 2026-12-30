"""483 and what is beside it: Redirect gives the letter on as it came, whatever it is made of: HTML, plain text, both, only a file, nothing at all, encrypted
for oneself. Never with the head that Forward writes, and what came encrypted not in the clear without a word.   RUN=../audit/redirect_ways.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, posting, sealed_doubt
from kit import *
from desks import ana, beka, body
from sealed_doubt import keys
from withdraw import on_its_disk
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
def raw(s, rest): return (f"From: Dato <dato@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {s}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <{s.replace(' ', '')}@example.org>\r\nMIME-Version: 1.0\r\n{rest}").encode()
PDF = "Content-Type: application/pdf\r\nContent-Disposition: attachment; filename=\"menu.pdf\"\r\n\r\nabcdef\r\n"
KINDS = [("Redir html", "Content-Type: text/html\r\n\r\n<p>hiswords <b>bold</b></p>\r\n", "hiswords"), ("Redir text", "Content-Type: text/plain\r\n\r\nhiswords\r\n> older\r\n", "hiswords"),
         ("Redir both", "Content-Type: multipart/alternative; boundary=f\r\n\r\n--f\r\nContent-Type: text/plain\r\n\r\nhiswords\r\n--f\r\nContent-Type: text/html\r\n\r\n<p>hiswords</p>\r\n--f--\r\n", "hiswords"),
         ("Redir text and file", f"Content-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\nContent-Type: text/plain\r\n\r\nhiswords\r\n--f\r\n{PDF}--f--\r\n", "hiswords"),
         ("Redir only a file", PDF, ""), ("Redir file in mixed", f"Content-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\n{PDF}--f--\r\n", ""), ("Redir nothing", "Content-Type: text/plain\r\n\r\n", "")]
@test("483")
def as_it_came():
    d = posting.A; keys(d)
    env = {**os.environ, "HOME": d.a.home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": d.a.home + "/config", "XDG_DATA_HOME": d.a.home + "/data", "XDG_CACHE_HOME": d.a.home + "/cache", "XDG_RUNTIME_DIR": d.a.home}
    mails = [(s, raw(s, r), w) for s, r, w in KINDS]
    seal = subprocess.run([DIR + "/tool", "letter", "pgp", "se", "beka@example.org", "", "ana@example.org"], input=raw("Redir sealed", "Content-Type: text/plain\r\n\r\nhiswords sealedsecret\r\n").replace(b"dato@example.org", b"beka@example.org"), env=env, capture_output=True).stdout
    mails.append(("Redir sealed", seal, "sealedsecret"))
    for s, r, w in mails:
        posting.reset(); deliver("ana", s, raw=r, mail_from="dato@example.org"); until(lambda: d.a.email(s), 20); d.do("cmd go-inbox", "wait 300")
        row = next((x for x in (f"Dato, {s}", f"Beka Test, {s}") if d.tell(f'expect "{x}" listitem')[0]), None); d.tell(f'click "{row}" listitem'); d.tell("wait 1500"); d.tell("cmd redirect"); d.tell("wait 1200"); d.tell("type beka@example.org"); d.tell("key enter"); d.tell("wait 300"); d.a.shot("redir-" + s[6:].replace(" ", "-")); w0 = d.writing()
        notes = [x for x in ("goes out unencrypted", "probably cannot open it", "Encrypted") if d.tell(f'expect "{x}"')[0]]
        d.tell("key ctrl+enter"); d.tell("wait 400"); asked = d.tell('expect "Before you send it"')[0] or d.tell('expect "Send anyway" button')[0]; d.a.shot("redir-asks-" + s[6:].replace(" ", "-")); d.tell('click "Send anyway" button')
        got = until(lambda: beka.emails(s, full=True), 25)
        if s == "Redir sealed": note(f"{s}: shown {notes}, asked {asked}, arrived {[(e['bodyStructure']['type'], [a['name'] for a in e['attachments']]) for e in got or []]}, words {repr(body(got[0]))[:200] if got else None}, in the clear on the server {bool(on_its_disk('sealedsecret'))}")
        if not check(got, f"{s}: it arrives", (w0, notes)): continue
        t = body(got[0]); note(f"{s}: {got[0]['bodyStructure']['type']}, files {[a['name'] for a in got[0]['attachments']]}, words {t[:120]!r}")
        check("Forwarded message" not in t and "From:" not in t, f"{s}: without the head of Forward", t[:300]); check(w in t or s == "Redir sealed", f"{s}: with its words", t[:200])
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
