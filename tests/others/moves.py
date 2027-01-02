"""Letters from one kind of server to another, with answers that are lost on the way. moves.py; servers/beside.sh"""
import os, sys, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
import kit
from kit import *
S = os.environ["DIR"]; IN = "INBOX" if kit.OTHER == "james" else "Inbox"; ana = Server("ana"); was = kit.URL, kit.OTHER; kit.URL, kit.OTHER = os.environ["URL2"], ""; dato = Server("dato"); a = None
def other(s):
    """Asks this server, whichever it is"""
    kit.URL, kit.OTHER = (os.environ["URL2"], "") if s is dato else was
    return s
def E(s, subject): return other(s).emails(subject)
def W(s, subject): return other(s).where(subject)
@test()
def signed_in():
    global a
    other(ana); a = App("one"); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400", "type dato@example.org", "key enter")
    until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 20); a.do("wait 900"); a.tell('click "Set up by hand"'); a.shot("hand-1")
    a.do("wait 400", 'click "Server"', "key ctrl+a", "type https://localhost:18543/jmap/session", "key enter", "wait 800"); a.shot("hand-2")
    a.tell('click "Continue"'); until(lambda: a.tell('expect "Password" password')[0], 15); a.tell('click "Password" tab')
    a.do("wait 100", 'click "Password" password', "type dato-secret", "key enter")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "dato is in, at the other server", 25) or a.shot("hand-3"); a.do("wait 300", 'click "Open the inbox"', "wait 400"); a.tell("key esc")
def letter(subject, to="ana", n=30000):
    f = base64.encodebytes(os.urandom(n)).replace(b"\n", b"\r\n")
    raw = (f"From: Outside <outside@example.net>\r\nTo: {to}@example.org\r\nSubject: {subject}\r\nMessage-ID: <{subject.replace(' ', '')}@example.net>\r\nDate: Tue, 01 Dec 2026 10:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=xx\r\n\r\n".encode()
           + b"--xx\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n" + "ფოსტა, see the file.".encode() + b"\r\n--xx\r\nContent-Type: application/octet-stream; name=n.bin\r\nContent-Disposition: attachment; filename=n.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + f + b"--xx--\r\n")
    deliver(to, subject, raw=raw); becomes(lambda: a.email(subject, "ana"), f"{subject} arrives", 15); return raw
def bare(raw): return raw.split(b"\r\n\r\n", 1)[1]
@test()
def there_and_back():
    raw = letter("Over"); a.do('do star "Over"', 'do seen "Over"'); a.quiet()
    a.do('do move "Over" dato@example.org/Inbox'); same(lambda: (W(ana, "Over"), W(dato, "Over")), (None, ["inbox"]), "over to Stalwart, and not here any more", 25)
    e = E(dato, "Over"); check(len(e) == 1 and set(e[0]["keywords"]) >= {"$flagged", "$seen"}, "once, with its marks", e and e[0]["keywords"]); check(bare(other(dato).source("Over")) == bare(raw), "to the byte"); note(f"received at {e and e[0]['receivedAt']}")
    a.do('do move "Over" ana@example.org/' + IN); same(lambda: (W(ana, "Over"), W(dato, "Over")), (["inbox"], None), "and back", 25)
    e = E(ana, "Over"); check(len(e) == 1 and set(e[0]["keywords"]) >= {"$flagged", "$seen"}, "once, with its marks", e and e[0]["keywords"]); check(e and bare(other(ana).source("Over")) == bare(raw), "to the byte")
@test()
def answers_lost():
    for k, what in enumerate(("Email/import", "Email/set", "/upload/", "Email/query")):
        for way, (src, dst, box) in enumerate(((ana, dato, "dato@example.org/Inbox"), (dato, ana, "ana@example.org/" + IN))):
            if way == (what == "Email/set"): continue
            s = f"Lost {k} {way}"; letter(s)
            if way: a.do(f'do move "{s}" dato@example.org/Inbox'); same(lambda: (W(ana, s), W(dato, s)), (None, ["inbox"]), "over", 25); a.quiet()
            with open(S + "/cut", "w") as f: f.write(what)
            a.do(f'do move "{s}" {box}'); until(lambda: W(dst, s) and not W(src, s), 60); a.quiet(40); time.sleep(3)
            hit = not os.path.exists(S + "/cut"); os.path.exists(S + "/cut") and os.unlink(S + "/cut")
            note(f"{what}, {'to' if way else 'from'} ana: {'its answer was lost' if hit else 'was not asked'}; ana has {len(E(ana, s))}, dato {len(E(dato, s))}")
            check(len(E(ana, s)) + len(E(dato, s)) == 1 and len(E(dst, s)) == 1, f"{s}: once, and there", (len(E(ana, s)), len(E(dato, s)), [x["error"] for x in a.model("none")["accounts"]]))
@test()
def many():
    for i in range(25): deliver("ana", f"Many {i}")
    becomes(lambda: len([e for e in a.emails(account="ana") if e["subject"].startswith("Many")]) == 25, "25 come", 30)
    for i in range(25): a.do(f'do move "Many {i}" dato@example.org/Inbox')
    n = lambda s: sorted(e["subject"] for e in other(s).emails() if e["subject"].startswith("Many"))
    want = sorted(f"Many {i}" for i in range(25)); same(lambda: (n(ana), n(dato)), ([], want), "each is there once, none is left", 60)
code = kit.run(["signed_in"] + sys.argv[1:] if sys.argv[1:] else []); a and a.quit(); sys.exit(code)
