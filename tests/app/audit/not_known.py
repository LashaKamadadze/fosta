"""351, every other place that has to know whether something encrypted is answered, while that cannot be known: the letter is in the list, its words and files
could not be loaded (the line is dead). The field below, R, A, F from the list, redirect, closed and opened again, sent and taken back, over a restart.
  RUN=../audit/not_known.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:], names = [], sys.argv[1:]
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, posting, sealed_doubt, ways_out, world
from kit import *
from desks import ana, beka, body
from sealed_doubt import keys
from withdraw import on_its_disk
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
def raw(subject, name="plan.pdf.gpg", kind="application/octet-stream", data="abcdef"):
    return (f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {subject}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <{subject.replace(' ', '.')}@example.org>\r\n"
            f"MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\nContent-Type: text/plain\r\n\r\nIt is in the file\r\n--f\r\nContent-Type: {kind}\r\nContent-Disposition: attachment; filename=\"{name}\"\r\n\r\n{data}\r\n--f--\r\n").encode()
def unknown(d, subject):
    """In the list of the program, and its words are not here: the line goes with the first thing said after the letter is known"""
    for i in range(8):
        s = f"{subject} {i}"; d.line.set("on"); d.a.quiet(5); deliver("ana", s, raw=raw(s), mail_from="beka@example.org")
        e = until(lambda: d.a.email(s), 15, .002); d.line.set("cut"); time.sleep(1.2)
        e = d.a.email(s)
        if e and not e.get("files"): return s  # its files come with its words
        note(f"{s}: its words were quicker"); 
    return None
WAYS = (("R from the list", ("key r",)), ("A from the list", ("key a",)), ("right click", ('rclick {}', 'click "Reply" menuitem')), ("the field below", ("key enter", "wait 7000", 'click "Reply to Beka Test" button')), ("redirect", ("cmd redirect",)), ("forward", ("cmd forward",)), ("forward whole", ("cmd forward-file",)))
@test("351")
def answered_without_knowing():
    d = posting.A; keys(d)
    for k, (way, steps) in enumerate(WAYS):
        s = unknown(d, f"Dark {k}")
        if not check(s, f"{way}: a letter that is not known could be made"): continue
        w = f"dark{k}words"; row = f'"Beka Test, {s}" listitem'; d.do("cmd go-inbox", "wait 300"); d.tell(f"click {row}") if way != "the field below" else d.tell(f"click {row}"); d.tell("wait 200")
        n0 = len(d.writing())
        for c in steps: d.tell(c.format(row), 40)
        until(lambda: len(d.writing()) > n0, 9); d.tell("wait 300")
        if not d.writing(): d.a.shot(f"dark-{k}"); d.line.set("on"); note(f"{way}: no letter opens: {[x for x in ('could not be loaded',) if d.tell('expect ' + chr(34) + 'This letter could not be loaded' + chr(34))[0]]}"); continue
        if "forward" in way or way == "redirect": d.tell("type beka@example.org,")
        if way != "the field below": d.tell('click "Letter" text')
        d.tell(f"type {w}"); d.tell("wait 1200"); d.a.shot(f"dark-{k}")
        x = [v for v in d.writing() if w in v["text"]]; first = x and x[0]["encrypt"]
        d.line.set("on"); time.sleep(.2); leaked = []
        for _ in range(60): leaked = leaked or on_its_disk(w); time.sleep(.1)
        x = [v for v in d.writing() if w in v["text"]]; now = x and x[0]["encrypt"]; d.a.shot(f"dark-{k}-after")
        note(f"{way}: Encrypt while it is not known {first}, once it is {now}, words on the server {leaked}")
        if way == "redirect": check(not leaked or not first, f"{way}: as it says", (first, leaked)); posting.reset(); continue
        check(first and now, f"{way}: Encrypt is on, before and after", (first, now)); check(not leaked, f"{way}: nothing of it reaches the server in the clear", leaked)
        if k in (0, 3):  # closed, opened again; over a restart; sent, taken back, sent
            d.tell("key esc"); d.tell("wait 500"); d.quit(); d.start(); time.sleep(3)
            if not [v for v in d.writing() if w in v["text"]]: d.tell("cmd go-inbox"); d.tell(f"click {row}"); d.tell("wait 1200")
            x = [v for v in d.writing() if w in v["text"]]; check(x and x[0]["encrypt"], f"{way}: after a restart it is there, to be encrypted", d.writing()); time.sleep(3); check(not on_its_disk(w), f"{way}: still nothing of it there", on_its_disk(w))
            d.tell(f'click "Re: {s}" tab'); d.tell("wait 700"); d.tell("key ctrl+enter"); time.sleep(1.2); d.a.shot(f"dark-{k}-sent")
            d.tell('click "Undo" button'); d.tell("wait 900"); x = [v for v in d.writing() if w in v["text"]]; note(f"{way}: taken back: {[(v['subject'], v['encrypt']) for v in x]}"); check(not x or x[0]["encrypt"], f"{way}: taken back it stays encrypted", x)
            d.tell("key ctrl+enter"); time.sleep(8); d.quiet(); check(not on_its_disk(w), f"{way}: sent, and never in the clear", on_its_disk(w))
            got = until(lambda: [e for e in beka.emails(full=True) if e["subject"] == "Re: " + s], 20); check(got and got[0]["bodyStructure"]["type"] == "multipart/encrypted", f"{way}: it arrives encrypted", got and got[0]["bodyStructure"]["type"])
        posting.reset()
@test("351")
def ordinary_once_it_is_known():
    """A letter that turns out to be ordinary: Encrypt, put on by itself, goes off by itself, and the answer is an ordinary one"""
    d = posting.A; keys(d); s = None
    for i in range(8):
        s = f"Light {i}"; d.line.set("on"); d.a.quiet(5); deliver("ana", s, raw=raw(s, "menu.pdf", "application/pdf"), mail_from="beka@example.org"); until(lambda: d.a.email(s), 15, .002); d.line.set("cut"); time.sleep(1.2)
        if not d.a.email(s).get("files"): break
    d.do("cmd go-inbox", "wait 300"); d.tell(f'click "Beka Test, {s}" listitem'); d.tell("key r"); until(d.writing, 9); d.tell('click "Letter" text'); d.tell("type lightwords"); d.tell("wait 1000"); a = d.writing(); d.a.shot("light-0")
    d.line.set("on"); time.sleep(9); b = d.writing(); d.a.shot("light-1"); note(f"while it is not known {[v['encrypt'] for v in a]}, once it is {[v['encrypt'] for v in b]}"); b = [v for v in b if v["subject"] == "Re: " + s]; check(b and not b[0]["encrypt"], "known to be ordinary: Encrypt goes off by itself", b)
    d.tell("key ctrl+enter"); got = until(lambda: [e for e in beka.emails(full=True) if e["subject"] == "Re: " + s], 25); check(got and "lightwords" in body(got[0]), "and it goes as an ordinary letter", got and got[0]["bodyStructure"]["type"]); posting.reset()
@test("351")
def an_invitation():
    """An invitation within an encrypted letter: is it shown, and what does the answer tell the organiser in the clear?"""
    d = posting.A; keys(d)
    ics = lambda n: f"BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:secret-{n}\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:20270301T100000Z\r\nDTEND:20270301T110000Z\r\nSUMMARY:Hushhush gathering\r\nORGANIZER:mailto:beka@example.org\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:ana@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    env = {**os.environ, "HOME": d.a.home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": d.a.home + "/config", "XDG_DATA_HOME": d.a.home + "/data", "XDG_CACHE_HOME": d.a.home + "/cache", "XDG_RUNTIME_DIR": d.a.home}
    CAL = lambda n, how: f"Content-Type: text/calendar; method=REQUEST; charset=utf-8\r\n{how}\r\n{ics(n)}"
    kinds = {"attached": CAL("a", "Content-Disposition: attachment; filename=i.ics\r\n"), "beside": CAL("b", ""), "a text file": "Content-Type: text/plain\r\nContent-Disposition: attachment; filename=notes.txt\r\n\r\nnotes"}
    for sealed in (False, True):
        for k, (what, part) in enumerate(kinds.items()):
            s = f"{'Sealed' if sealed else 'Open'} inv {k}"; m = f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {s}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <{s.replace(' ', '')}@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=q\r\n\r\n--q\r\nContent-Type: text/plain\r\n\r\nCome\r\n--q\r\n{part}\r\n--q--\r\n".encode()
            if sealed: m = m.replace(b"UID:secret-", b"UID:sealed-")  # another event than the open one, which has its Yes
            if sealed: m = subprocess.run([DIR + "/tool", "letter", "pgp", "se", "beka@example.org", "", "ana@example.org"], input=m, env=env, capture_output=True).stdout
            deliver("ana", s, raw=m, mail_from="beka@example.org"); until(lambda: d.a.email(s), 15); d.do("cmd go-inbox", "wait 300", f'click "Beka Test, {s}" listitem', "wait 1800"); d.a.shot(f"inv-{'s' if sealed else 'o'}{k}")
            card, file = d.tell('expect "Hushhush gathering"')[0], any(d.tell(f'expect "{f}"')[0] for f in ("i.ics", "notes.txt", "invite.ics", "invitation.ics")); ok = k < 2 and card and d.tell('click "Yes" button')[0]
            if ok: d.tell("wait 1500"); d.a.shot(f"inv-{'s' if sealed else 'o'}{k}-yes"); d.quiet(); time.sleep(3)
            note(f"{s} ({what}): card {card}, file {file}, answered {ok}; beka has {[(e['subject'], e['bodyStructure']['type']) for e in beka.emails(full=True)][-1:]}; the title in the clear on the server: {bool(on_its_disk('Hushhush')) if sealed else '-'}")
            if sealed: check(card or file, f"{s}: what came along is shown somehow")
            if sealed and k < 2:  # its file opened: Yes stands there, and that it leaves the encryption
                name = next((f for f in ("i.ics", "notes.txt", "invite.ics", "invitation.ics") if d.tell(f'expect "{f}"')[0]), None); n0 = len(beka.emails())
                d.tell(f'click "{name}"'); d.tell("wait 900"); d.a.shot(f"inv-s{k}-open"); check(d.tell('expect "Hushhush gathering"')[0] and d.tell('expect "Yes" button')[0], f"{s}: opened, the file shows the event with Yes", name)
                d.tell('click "Yes" button'); d.tell("wait 1200"); d.a.shot(f"inv-s{k}-open-yes"); d.quiet(); time.sleep(4); note(f"{s}: after Yes from the file beka has {sorted(e['subject'] for e in beka.emails())}"); check(len(beka.emails()) > n0, f"{s}: Yes in the opened file tells the organiser", len(beka.emails())); [d.tell("key esc") for _ in range(2)]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers" or not names or any(n in t[0].__name__ for n in names)]
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
