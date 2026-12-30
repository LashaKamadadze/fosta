"""Pictures for a designer: a mailbox that may only be read, with long names, and an invitation to one of two accounts; both themes,
both languages, wide and narrow, large text.   RUN=../audit/look_new.py SHOTS=dir tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
LONG = "Preservation of historical letterpress workshops"
FORMS = [("en", "light", "1.0"), ("ka", "dark", "1.0"), ("en", "dark", "1.5"), ("ka", "light", "1.5")]
def look(a, lang, theme, scale):
    with open(a.home + "/config/fosta/settings", "w") as f: f.write(f"undo_send = 3\nlanguage = {lang}\ntext_scale = {scale}\ntheme = {theme}\n")
    a.do("wait 700", f"theme {theme}", "wait 300")

@test()
def only_to_look_at():
    r = ana.ask("Mailbox/set", create={"l": {"name": LONG, "shareWith": {beka.id: {"mayReadItems": True}}}})
    check(r.get("created"), "shared", r)
    for s in ("One to see", "Two to see"):
        deliver("ana", s); until(lambda: ana.email(s))
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box(LONG)["id"]: True}}})
    a = App("look", size="1440x900")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30)
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.email("Two to see"), "her letters are there", 30)
    for lang, theme, scale in FORMS:
        look(a, lang, theme, scale); n = f"{lang}-{theme}-{scale}-"
        a.do("size 1440 900 1", f'click "{LONG}" treeitem', "wait 400", 'click "Outside, One to see"', "wait 700"); a.shot(n + "1tools")
        a.do("move 652 26", "wait 900"); a.shot(n + "2tip")
        a.do('rclick "Outside, One to see"', "wait 400"); a.shot(n + "3menu"); a.do("key esc", "wait 200")
        a.do("move 700 880", "key e", "wait 400"); a.shot(n + "4key"); a.do("wait 6000")
        a.do(f'rclick "{LONG}" treeitem', "wait 400"); a.shot(n + "5box"); a.do("key esc", "wait 200")
        a.do("size 420 800 1", "wait 500", "key s", "wait 400"); a.shot(n + "6narrow"); a.do("wait 5500")
    a.quit()

ICS = """BEGIN:VCALENDAR
VERSION:2.0
PRODID:-//x//EN
METHOD:REQUEST
BEGIN:VEVENT
UID:plan-%d@example.org
DTSTAMP:20261220T100000Z
DTSTART:20270112T100000Z
DTEND:20270112T113000Z
SUMMARY:%s
LOCATION:%s
ORGANIZER;CN=Professor Dr. Maximiliane-Alexandra von Hohenstein:mailto:maxi@far-away.example
ATTENDEE;CN=Beka Test;PARTSTAT=NEEDS-ACTION;RSVP=TRUE:mailto:beka@example.org
ATTENDEE;CN=Otar Lomidze;PARTSTAT=ACCEPTED:mailto:otar@far-away.example
END:VEVENT
END:VCALENDAR
"""
def invite(to, i, title, place):
    text = "\r\n".join((ICS % (i, title, place)).split("\n"))
    raw = (f"From: Maximiliane-Alexandra von Hohenstein <maxi@far-away.example>\r\nTo: {to}@example.org\r\nSubject: {title}\r\nMessage-ID: <plan-{i}@far-away.example>\r\nDate: Sat, 26 Dec 2026 10:00:00 +0000\r\n"
           "MIME-Version: 1.0\r\nContent-Type: multipart/alternative; boundary=q\r\n\r\n--q\r\nContent-Type: text/plain; charset=utf-8\r\n\r\nPlease come.\r\n--q\r\n"
           f"Content-Type: text/calendar; method=REQUEST; charset=utf-8\r\n\r\n{text}\r\n--q--\r\n")
    deliver(to, title, raw=raw, mail_from="maxi@far-away.example")

@test()
def two_accounts():
    invite("beka", 1, "Choir", "Opera"); invite("beka", 2, "Extraordinary general meeting of the " + LONG, "Long Avenue 25, third floor, the room behind the library of the old printing house")
    a = App("two", size="1440x1000")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 30)
    a.do("wait 300", 'click "Open the inbox"', "wait 600", "cmd settings", 'click "Accounts" tab', 'click "Add an account" button', "wait 400"); sign_in(a, "beka")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in too", 30); a.do("wait 300", 'click "Open the inbox"', "wait 600")
    becomes(lambda: a.email("Choir"), "the invitation is there", 30)
    a.tell("key esc")
    for k, (lang, theme, scale) in enumerate(FORMS):
        look(a, lang, theme, scale); n = f"inv-{lang}-{theme}-{scale}-"
        a.do("size 1440 1000 1", "cmd go-all", "wait 500", 'click "Maximiliane-Alexandra von Hohenstein, Extraordinary"', "wait 900"); a.shot(n + "1")
        a.do("size 420 1000 1", "wait 500"); a.shot(n + "2")
        a.do("size 1440 1000 1", "wait 300")
        if k == 0:
            a.do('click "Yes" button', "wait 900"); a.shot(n + "3yes"); a.do("size 420 1000 1", "wait 400"); a.shot(n + "4yes"); a.do("wait 5000", "size 1440 1000 1")
            a.do('click "Maximiliane-Alexandra von Hohenstein, Choir"', "wait 700", 'click "No" button', "wait 900"); a.shot(n + "5no")
    a.quit()
sys.exit(kit.run([]))
