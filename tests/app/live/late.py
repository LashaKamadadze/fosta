"""The box in which the HTML of a letter is read (docs/sandbox.md) hangs, or takes long: nothing that somebody has written may be lost by
that. The program is the ordinary one; its boxes are stopped from outside, as a parser that never ends. What counts is what the server
has afterwards. Started by tests/app/late.sh"""
import sys
sys.dont_write_bytecode = True
import html, kit, world
from kit import *
from world import *
import t1_start  # signs both accounts in

PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")
SIGN = '<div class="fosta-signature"><div><b>Ana of the mill</b> <a href="https://mill.example/">mill</a></div></div>'
RICH = ('<div>Words <b>heavy</b> and <a href="https://kept.example/x">a link</a></div><ul><li>first point</li><li>second point</li></ul>'
        '<table><tr><td>cell one</td><td>cell two</td></tr></table><div><img src="cid:pic1@example.org" width="40"></div>') + SIGN
LOOKS = {"bold": r"<b>heavy</b>|font-weight[^>]*>heavy", "link": r'href="https://kept\.example/x"', "list": r"<li", "table": r"<td", "picture": r"cid:pic1@",
         "signature": r"<b>Ana of the mill|font-weight[^>]*>Ana of the mill", "its link": r"https://mill\.example/"}

class Hangs(threading.Thread):
    """Every box of the program is stopped, also those it starts while this holds. They are the program's own: found by whose child they are"""
    def __init__(self, app):
        super().__init__(daemon=True)
        self.of, self.over, self.held = app.p.pid, threading.Event(), set()
    def boxes(self):
        found = []
        for p in os.listdir("/proc"):
            try:
                if p.isdigit() and open(f"/proc/{p}/cmdline").read().startswith("fosta-box\0") and int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1]) == self.of: found.append(int(p))
            except (OSError, IndexError): pass
        return found
    def once(self):
        for p in self.boxes():
            if p not in self.held:
                try: os.kill(p, signal.SIGSTOP); self.held.add(p)
                except ProcessLookupError: pass
    def run(self):
        while not self.over.is_set(): self.once(); time.sleep(.002)
    def __enter__(self):
        self.once(); self.start(); time.sleep(.3); return self
    def __exit__(self, *_):
        self.over.set(); self.join()
        for p in self.held:
            try: os.kill(p, signal.SIGCONT)
            except ProcessLookupError: pass

def came(e): return " ".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in e["htmlBody"] if p["type"] == "text/html")
def html_of(e): return re.sub(r'<div class="fosta-raw">([^<]*)</div>', lambda m: html.unescape(m[1]), came(e))  # in a draft what is quoted may be packed, whole, until a box can clean it (400)
def lost(e, looks=LOOKS): return [k for k, r in looks.items() if not re.search(r, html_of(e))] + ([] if "picture" not in looks or any(f["type"] == "image/png" for f in e["attachments"]) else ["its file"])
def there(subject): return [e for e in ana.emails(box=ana.box(role="drafts")["id"], full=True) if (e["subject"] or "") == subject]
def put_draft(subject, html=RICH, text="Words heavy and a link", to="beka@example.org"):
    """A draft of the person's own, as another computer of theirs has saved it"""
    up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), PNG, "image/png"))
    made = ana.ask("Email/set", create={"d": {
        "mailboxIds": {ana.box(role="drafts")["id"]: True}, "keywords": {"$draft": True, "$seen": True}, "from": [{"email": "ana@example.org"}], "subject": subject,
        **({"to": [{"email": to}]} if to else {}),
        "bodyStructure": {"type": "multipart/related", "subParts": [{"type": "multipart/alternative", "subParts": [{"type": "text/plain", "partId": "t"}, {"type": "text/html", "partId": "h"}]},
                          {"type": "image/png", "name": "p.png", "cid": "pic1@example.org", "disposition": "inline", "blobId": up["blobId"]}]},
        "bodyValues": {"t": {"value": text}, "h": {"value": html}}}})
    if "d" not in (made.get("created") or {}): raise RuntimeError(made)
    until(lambda: app[0].email(subject, "ana"), 10)
def writing(): return json.loads(app[0].tell("writing")[1])
def open_draft(subject):
    app[0].tell(f"draft {app[0].email(subject, 'ana')['id']}")  # asks for the body
    t = time.time()
    if not until(lambda: any(w["subject"] == subject for w in writing()), 8): check(False, f"{subject}: it opens"); return 0
    return time.time() - t
def close():
    for _ in range(6):
        if not writing(): return True
        app[0].tell("key esc"); app[0].tell("wait 300")
    return check(not writing(), "the letter closes", writing())
def settings_away():
    app[0].tell('click "Name"')  # in the text Esc does nothing
    for _ in range(8):
        if not app[0].tell("check settings open")[0]: break  # asked so, it only waits (FOSTA_PATIENCE) when they are closed: asked the other way round, one Esc was all there was time for
        app[0].tell("key esc"); app[0].tell("wait 300")
    app[0].tell("wait 400")
def told(): return next((w for w in ("The formatting and the pictures", "Only the words") if app[0].tell(f'expect "{w}"')[0]), None)
def settled(subject, want=1):
    """The one draft with this subject, when all has been sent"""
    app[0].quiet(); time.sleep(.5)
    until(lambda: len(there(subject)) >= want, 8)
    d = there(subject)
    check(len(d) == want, f"{subject}: {want} on the server", [html_of(e) for e in d])
    return d[-1] if d else None

@test("looked at")
def only_looked_at():
    """Opened and closed; opened and left to the clock that saves"""
    put_draft("Looked at")
    app[0].tell(f"draft {app[0].email('Looked at', 'ana')['id']}"); app[0].tell("wait 500"); close()  # its body is here now
    with Hangs(app[0]):
        open_draft("Looked at")
        check(told(), "the person is told"); app[0].shot("late-looked-at")
        app[0].tell("wait 3000"); close()
        e = settled("Looked at"); check(e and not lost(e), "looked at and closed: whole", e and lost(e))

@test("subject")
def only_the_subject_changed():
    put_draft("Subject before")
    app[0].tell(f"draft {app[0].email('Subject before', 'ana')['id']}"); app[0].tell("wait 500"); close()
    with Hangs(app[0]):
        open_draft("Subject before")
        app[0].do('click "Subject"', "key ctrl+a", "type Subject after", "wait 3000")
        close()
        e = settled("Subject after"); check(e and not lost(e), "another subject: the letter whole", e and lost(e))

@test("types")
def types_into_it():
    """Somebody types while the letter is not there yet: what was in it stays, and once it has come it can be written on"""
    put_draft("Typed into")
    app[0].tell(f"draft {app[0].email('Typed into', 'ana')['id']}"); app[0].tell("wait 500"); close()
    with Hangs(app[0]):
        open_draft("Typed into")
        app[0].do('click "Letter" text', "key ctrl+end", "type early", "key backspace", "key enter", "key ctrl+b", "wait 3000")
        app[0].quiet(); time.sleep(.5)
        e = there("Typed into"); check(len(e) == 1 and not lost(e[0]), "typed into while it hangs: the saved draft is whole", e and lost(e[0]))
    until(lambda: not told(), 25)
    app[0].shot("late-typed-into")
    app[0].do('click "Letter" text', "key ctrl+home", "type later ", "wait 3000"); close()
    e = settled("Typed into"); check(e and not lost(e) and "later" in html_of(e), "afterwards it takes words, and is whole", e and (lost(e), html_of(e)))

@test("given up")
def the_program_gives_up():
    """After ten seconds: nothing is lost by that either, it can be tried again, and only who asks for it gets the bare words"""
    put_draft("Given up")
    app[0].tell(f"draft {app[0].email('Given up', 'ana')['id']}"); app[0].tell("wait 500"); close()
    with Hangs(app[0]):
        open_draft("Given up"); app[0].do('click "Letter" text', "type early", "wait 11500")
        becomes(lambda: app[0].tell('expect "The formatting and the pictures could not"')[0], "it says that it has given up", 5); app[0].shot("late-given-up")
        app[0].do('click "Letter" text', "type early", 'click "Subject"', "key end", "type , still", "wait 2500")
        app[0].quiet(); e = there("Given up, still"); check(len(e) == 1 and not lost(e[0]), "saved again meanwhile: whole", e and lost(e[0]))
    app[0].do('click "Try again" button', "wait 1000")
    app[0].do('click "Letter" text', "key ctrl+home", "type later ", "wait 2500"); app[0].shot("late-again"); close()
    e = settled("Given up, still"); check(e and not lost(e) and "later" in html_of(e) and "early" not in html_of(e), "tried again it is whole, and takes words", e and (lost(e), html_of(e)))
    with Hangs(app[0]):
        open_draft("Given up, still"); app[0].do("wait 11500", 'click "Remove them and edit" button', "wait 2500")
        app[0].quiet(); e = there("Given up, still"); check(len(e) == 1 and not lost(e[0]), "only asked for the words, nothing typed: still whole", e and lost(e[0]))
        app[0].do('click "Letter" text', "key ctrl+home", "type mine ", "wait 2500"); close()
        e = settled("Given up, still"); check(e and "mine" in html_of(e) and "bold" in lost(e) and "signature" not in lost(e), "and when they are changed, they are what is saved; the signature stays", e and (lost(e), html_of(e)))

@test("picture only")
def nothing_but_a_picture():
    """No words to fall back to: it must not look empty"""
    for subject, how in (("Only a picture", "close"), ("", "close"), ("", "throw")):
        for e in there(""): ana.ask("Email/set", destroy=[e["id"]])
        put_draft(subject, '<div><img src="cid:pic1@example.org" width="40"></div><div class="fosta-signature"><img src="cid:pic1@example.org"></div>', "", None)
        jid = there(subject)[-1]["id"]
        id_ = until(lambda: next((e["id"] for e in app[0].emails("", "ana") if e["jid"] == jid), None), 10)
        app[0].tell(f"draft {id_}"); app[0].tell("wait 500"); close()
        with Hangs(app[0]):
            app[0].tell(f"draft {id_}"); app[0].tell("wait 500")
            if not check(writing(), "it opens"): continue
            if how == "throw":
                app[0].do('click "Throw away" button', "wait 500")
                check(app[0].tell('click "Undo" button')[0], "thrown away it can come back"); app[0].tell("wait 1500")
            else: app[0].do('click "Subject"', "type X", "wait 2500")
            close(); app[0].quiet(); time.sleep(.5)
        d = there(subject + ("X" if how == "close" else ""))
        check(len(d) == 1 and len(re.findall("cid:pic1@", html_of(d[0]))) == 2 and len(d[0]["attachments"]) == 1, f"nothing but a picture, {how}: it and the one in the signature stay", [(html_of(e), len(e["attachments"])) for e in d])

@test("sent")
def sent_and_called_back():
    put_draft("Goes out")
    app[0].tell(f"draft {app[0].email('Goes out', 'ana')['id']}"); app[0].tell("wait 500"); close()
    said = "The formatting and the pictures of this letter could not be checked just now, so nothing was sent. Send it again in a moment, or remove them."
    with Hangs(app[0]): # what nobody has cleaned goes to nobody: it stays and says why (857)
        open_draft("Goes out")
        app[0].do("key ctrl+enter", "wait 1200"); app[0].shot("late-sends")
        becomes(lambda: app[0].tell(f'expect "{said}"')[0], "it says why it was not sent", 25); app[0].shot("late-not-sent")
        check(writing() and not beka.emails("Goes out"), "nothing has gone")
        app[0].do('click "Keep writing" button', "wait 300"); check(told(), "and the letter is as it was")
        app[0].tell("wait 2500"); close()
        e = settled("Goes out"); check(e and not lost(e), "closed: whole", e and lost(e))
    open_draft("Goes out"); app[0].do("wait 500", "key ctrl+enter", "wait 1200", 'click "Undo" button', "wait 1500")
    if check(writing(), "called back it is open again", app[0].shot("late-undo")):
        app[0].do("key ctrl+enter")
        e = until(lambda: beka.emails("Goes out", full=True), 20)
        check(e and not lost(e[0]), "sent: it arrives whole", e and (lost(e[0]), html_of(e[0])))

def plain_of(e): return " ".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in e["textBody"] if p["type"] == "text/plain")
@test("sent late")
def sent_while_it_is_late():
    """While the box is at it the letter waits (857), and goes by itself as soon as it has been read, the plain half too"""
    put_draft("Straight out")
    app[0].tell(f"draft {app[0].email('Straight out', 'ana')['id']}"); app[0].tell("wait 500"); close()
    with Hangs(app[0]):
        open_draft("Straight out"); app[0].do("key ctrl+enter", "wait 2000")
        check(writing() and not beka.emails("Straight out"), "nothing goes that nobody has read")
    e = until(lambda: beka.emails("Straight out", full=True), 20)
    check(e and not lost(e[0]), "it arrives whole", e and (lost(e[0]), html_of(e[0])))
    check(e and all(w in plain_of(e[0]) for w in ("Words heavy and a link", "first point", "cell one", "Ana of the mill")), "the plain half has the words", e and plain_of(e[0]))

@test("plain and back")
def to_plain_text_and_back():
    put_draft("Plain and back")
    app[0].tell(f"draft {app[0].email('Plain and back', 'ana')['id']}"); app[0].tell("wait 500"); close()
    with Hangs(app[0]):
        open_draft("Plain and back")
        app[0].do('click "More" button', "wait 300"); app[0].shot("late-more"); app[0].do('click "Plain text" menuitem', "wait 500")
        app[0].do('click "Use plain text" button', "wait 400"); app[0].shot("late-plain")
        t = writing()[0]["text"]; check("Words heavy and a link" in t and "first point" in t, "as plain text it has its words", t)
        app[0].do('click "More" button', "wait 300", 'click "Plain text" menuitem', "wait 2500"); app[0].shot("late-plain-back")
        app[0].quiet(); e = there("Plain and back"); check(len(e) == 1 and not lost(e[0]), "and back: whole", e and (lost(e[0]), html_of(e[0])))
    until(lambda: not told(), 25); close()

@test("another sender")
def another_sender():
    """The letter goes over to beka's account while it is late: body whole, the signature that stands in it is still the old one or beka's, never a part of one"""
    put_draft("Other sender")
    app[0].tell(f"draft {app[0].email('Other sender', 'ana')['id']}"); app[0].tell("wait 500"); close()
    of = lambda: [e for e in beka.emails(box=beka.box(role="drafts")["id"], full=True) if e["subject"] == "Other sender"]
    with Hangs(app[0]):
        open_draft("Other sender")
        app[0].do('click "From" button', "wait 200", 'click "beka@example.org" option', "wait 3500"); app[0].shot("late-sender"); close()
        e = until(of, 20); had = html_of(e[0]) if e else ""
        looks = {k: v for k, v in LOOKS.items() if k not in ("signature", "its link")}
        check(e and not lost(e[0], looks), "the letter is whole at beka's", e and (lost(e[0], looks), had))
        note("its signature: " + had[had.find("fosta-signature") + 17:][:200])

@test("quotation")
def the_quotation_in_a_reply():
    deliver("ana", "Asks", headers={"Content-Type": "text/html; charset=utf-8"}, text='<p>Their <b>heavy</b> words, <a href="https://kept.example/x">a link</a></p><ul><li>one</li></ul>')
    until(lambda: app[0].email("Asks", "ana"), 10)
    app[0].do("cmd go-inbox", "wait 300", 'click "Outside, Asks" listitem', "wait 1000", "key r", "wait 1000")
    looks = {k: LOOKS[k] for k in ("bold", "link", "list")}
    if not check(writing(), "the answer is open"): app[0].shot("late-reply"); return
    with Hangs(app[0]):
        app[0].do('click "Letter" text', "type My answer")
        ok = app[0].tell('click "Show the quoted text"')[0] or app[0].tell('click "Show quoted text"')[0]
        app[0].shot("late-quotation")
        check(ok, "the quotation unfolds"); app[0].tell("wait 3000"); close()
        e = settled("Re: Asks"); check(e and not lost(e, looks) and "My answer" in html_of(e), "unfolded and closed: the quotation is whole", e and (lost(e, looks), html_of(e)))

@test("signature")
def the_signature_in_settings():
    """Another name for the identity: its signature is not touched"""
    ids = ana.ask("Identity/get", ids=None)["list"]
    sign = '<div><b>Ana of the mill</b> <a href="https://mill.example/">mill</a></div>'
    ana.ask("Identity/set", update={ids[0]["id"]: {"htmlSignature": sign, "textSignature": "Ana of the mill"}})
    restart()
    looks = {k: LOOKS[k] for k in ("signature", "its link")}
    now = lambda: next(i for i in ana.ask("Identity/get", ids=None)["list"] if i["id"] == ids[0]["id"])
    with Hangs(app[0]):
        app[0].do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "ana@example.org"', "wait 500")
        app[0].shot("late-account")
        app[0].do('click "Edit" button', "wait 800")
        app[0].shot("late-identity")
        app[0].do('click "Name"', "key ctrl+a", "type Ana Renamed", "wait 2500")
        same(lambda: now()["name"], "Ana Renamed", "the name has changed")
        check(all(re.search(r, now()["htmlSignature"]) for r in looks.values()), "its signature has not", now()["htmlSignature"])
        settings_away()

@test("template")
def a_template_in_settings():
    """Another name for a template: its text is not touched"""
    def used(name):
        """What it puts into a letter, as the server has it"""
        app[0].do("cmd compose", "wait 300", 'click "Subject"', f"type With {name}", 'click "More" button', "wait 300", 'click "Templates" menuitem', "wait 400", f'click "{name}"', "wait 3000")
        app[0].shot("late-template-" + name); close()
        e = settled(f"With {name}"); return html_of(e) if e else ""
    app[0].do("cmd settings", "wait 300", 'click "Templates" tab', "wait 300", 'click "Add a template" button', "wait 300", 'click "Name"', "type Directions",
              'click "Text" text', "key ctrl+b", "type tothemill", "key ctrl+b", "type  and back", "wait 1500")
    settings_away()
    if not check(re.search("<b>tothemill</b>", used("Directions")), "it has its looks"): return
    app[0].do("cmd settings", "wait 300", 'click "Templates" tab', "wait 300")
    with Hangs(app[0]):
        app[0].do('click "Directions" button', "wait 800"); app[0].shot("late-template")
        app[0].do('click "Name"', "key ctrl+a", "type Wayfinding", "wait 2500")
        settings_away()
    restart()
    now = used("Wayfinding")
    check(re.search("<b>tothemill</b>", now), "another name: its text is what it was", now)

@test("reply begun")
def a_reply_begun():
    """The quotation is read by another way (html/doc_box.c); the words of the other person have to be in it at least"""
    deliver("ana", "Asks again", headers={"Content-Type": "text/html; charset=utf-8"}, text='<p>Their <b>heavy</b> words, <a href="https://kept.example/x">a link</a></p><ul><li>one point</li></ul>')
    until(lambda: app[0].email("Asks again", "ana"), 10)
    app[0].do("cmd go-inbox", "wait 300", 'click "Outside, Asks again" listitem', "wait 1000")
    with Hangs(app[0]):
        app[0].do("key r", "wait 1500")
        if not check(writing(), "the answer is open"): app[0].shot("late-reply-begun"); return
        app[0].do('click "Letter" text', "type My answer", "wait 3000"); app[0].shot("late-reply-begun"); close()
        e = settled("Re: Asks again"); had = html_of(e) if e else ""
        check(all(w in had for w in ("My answer", "Their", "heavy", "words", "a link", "one point")), "the quotation has all the words", had)
        note("begun while the box hangs, the quotation is: " + (had[had.find("fosta-quote"):] or "nothing")[:400])

@test("400")
def passed_on():
    """Forward and Reply while the box hangs: the draft keeps the letter whole. Nothing goes to anybody before it is cleaned, and then it has its looks, its picture and its file"""
    page = '<p>Their <b>heavy</b> words, <a href="https://kept.example/x">a link</a></p><ul><li>one point</li></ul><table><tr><td>cell one</td></tr></table><img src="cid:pic1@example.org"></blockquote></div><p>Not mine</p><script>bad()</script>'
    raw = ("From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Whole %d\r\nMessage-ID: <whole%d@example.net>\r\nDate: Sun, 27 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n"
           "--m\r\nContent-Type: multipart/related; boundary=r\r\n\r\n--r\r\nContent-Type: text/html; charset=utf-8\r\n\r\n" + page + "\r\n--r\r\nContent-Type: image/png; name=p.png\r\nContent-ID: <pic1@example.org>\r\nContent-Disposition: inline\r\nContent-Transfer-Encoding: base64\r\n\r\n"
           + base64.b64encode(PNG).decode() + "\r\n--r--\r\n--m\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=plan.bin\r\n\r\n" + "x" * 3000 + "\r\n--m--\r\n")
    looks = {k: LOOKS[k] for k in ("bold", "link", "list", "table", "picture")}
    for i, (key, prefix, how) in enumerate((("forward", "Fwd: ", "sent"), ("reply", "Re: ", "sent"), ("forward", "Fwd: ", "kept"), ("forward", "Fwd: ", "killed"))):
        s = f"{prefix}Whole {i}"; what = f"{key}, {how}"
        deliver("ana", f"Whole {i}", raw=raw % (i, i)); until(lambda: app[0].email(f"Whole {i}", "ana"), 20)
        app[0].do("cmd go-inbox", "wait 300", f'click "Outside, Whole {i}" listitem', "wait 1200")
        with Hangs(app[0]):
            app[0].do(f"cmd {key}", "wait 1500")
            if not check(until(writing, 12), f"{what}: it is open"): app[0].shot(f"late-passed-{i}"); continue
            if key == "forward": app[0].do("type beka@example.org", "key enter")
            app[0].do('click "Letter" text', "key ctrl+home", f"type mine{i}x", "wait 2500"); app[0].shot(f"late-passed-{i}")
            if how == "kept":
                close(); e = settled(s)
                check(e and not lost(e, looks) and f"mine{i}x" in html_of(e) and "bad()" not in came(e).replace("&lt;script&gt;bad()", ""), f"{what}: the draft on the server has all of it", e and (lost(e, looks), came(e)[:900]))
                check(e and "Not mine" not in came(e).split('fosta-quote')[0], f"{what}: nothing of theirs is in our words", e and came(e)[:300])
            else:
                app[0].do("key ctrl+enter"); time.sleep(6)  # 3 s for Undo
                check(not beka.emails(s) if key == "forward" else True, f"{what}: nothing goes while the box hangs")
                check(app[0].model("none")["outbox"], f"{what}: it waits in the outbox", app[0].model("none")["outbox"])
                if how == "killed": restart()
        if how == "kept":
            open_draft(s); app[0].do("wait 2500", 'click "Subject"', "key end", "type -b", "wait 500", "key ctrl+enter"); s += "-b"
        if key == "reply": # to outside@example.net, whom nobody here has: what lies in Sent is what went
            e = until(lambda: next((x for x in ana.emails(s, box=ana.box(role="sent")["id"], full=True)), None), 60)
        else: e = until(lambda: next(iter(beka.emails(s, full=True)), None), 60)
        if not check(e, f"{what}: it goes when the box is back", app[0].model("none")["outbox"]): app[0].shot(f"late-passed-{i}-stays"); continue
        had = came(e)
        check("fosta-raw" not in had and "<script" not in had and "bad()" not in had, f"{what}: cleaned", had[:600])
        gone = [x for x in lost(e, looks) if key == "forward" or x != "its file"]  # an answer does not take the pictures along, with or without a box
        check(not gone and f"mine{i}x" in had and "Not mine" in had, f"{what}: with its looks and its picture", (gone, had[:900]))
        if key == "forward": check(any(f["name"] == "plan.bin" for f in e["attachments"]), f"{what}: and its file", [f["name"] for f in e["attachments"]])

@test("both late")
def how_long_the_window_stands():
    put_draft("Timed", RICH.replace("Words", "Words " * 300))
    app[0].tell(f"draft {app[0].email('Timed', 'ana')['id']}"); app[0].tell("wait 500"); close()
    id_ = app[0].email("Timed", "ana")["id"]
    def once():
        t = time.time(); app[0].tell(f"draft {id_}"); t = time.time() - t; app[0].tell("wait 300"); close(); return t * 1000
    calm = [once() for _ in range(3)]
    with Hangs(app[0]): late = [once() for _ in range(3)]
    note("opening a draft with a signature, ms with the command's own 300: " + ", ".join(f"{t:.0f}" for t in calm) + "; while the box hangs " + ", ".join(f"{t:.0f}" for t in late))
    check(max(late) - min(calm) < 450, "a hanging box holds the window for less than half a second", (calm, late))

PART = '<b>heavy</b> and <a href="https://kept.example/x">a link</a><ul><li>first point</li></ul>'
def insert(how):
    if how == "pasted":
        with open(DIR + "/part.html", "w") as f: f.write(PART)
        app[0].do(f"clip text/html {DIR}/part.html", 'click "Letter" text', "key ctrl+end", "key ctrl+v")
    else: app[0].do('click "Letter" text', "key ctrl+end", "type ;millway", "wait 300", "key enter")
@test("put in")
def pasted_and_a_template():
    """401: what is put into a letter comes whole when the box has got to it, and what is typed right behind it stands behind it"""
    looks = {k: LOOKS[k] for k in ("bold", "link", "list")}
    app[0].do("cmd settings", "wait 300", 'click "Templates" tab', "wait 300", 'click "Add a template" button', "wait 300", 'click "Name"', "type Millway", 'click "Short name"', "type millway")
    with open(DIR + "/part.html", "w") as f: f.write(PART)
    app[0].do(f"clip text/html {DIR}/part.html", 'click "Text" text', "key ctrl+v", "wait 1500"); settings_away()
    for how in ("pasted", "template"):
        s = f"Put in, {how}"
        app[0].do("cmd compose", "wait 300", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Before ")
        with Hangs(app[0]):
            insert(how); app[0].do("type andmore", "wait 1500", "key ctrl+home", "type infront ", "wait 1500")
            check(told(), f"{how}: it is said"); app[0].shot(f"late-put-in-{how}")
            app[0].tell("wait 1500"); app[0].quiet()
            e = there(s); check(e and all(w in html_of(e[0]) for w in ("infront", "Before", "heavy", "a link", "first point", "andmore")), f"{how}: saved meanwhile, every word is in it", e and html_of(e[0]))
        until(lambda: not told(), 15); app[0].do('click "Letter" text', "key ctrl+end", "type behind", "wait 2500"); close()
        e = settled(s); had = html_of(e) if e else ""; at = [had.find(w) for w in ("infront", "Before", "heavy", "first point", "andmore", "behind")]
        check(e and not lost(e, looks) and at == sorted(at) and at[0] >= 0, f"{how}: whole, and what was typed meanwhile stands where it was typed", (at, had))
        # The program gives up: that is said, and nothing is locked
        app[0].do("cmd compose", "wait 300", 'click "Subject"', f"type {s} again", 'click "Letter" text', "type Before ")
        with Hangs(app[0]):
            insert(how)
            becomes(lambda: app[0].tell('expect "Only the words were put in"')[0], f"{how}: it says that only the words were put in", 15); app[0].shot(f"late-put-in-failed-{how}")
        app[0].do('click "Try again" button', "wait 1200", "wait 2500"); close()
        e = settled(s + " again"); check(e and not lost(e, looks), f"{how}: tried again, whole", e and (lost(e, looks), html_of(e)))

@test("goes at once")
def sent_or_closed_right_after_a_paste():
    """The letter waits for what was put into it, as for a file. When that does not come, it stops once and says so; the next time it goes as it is"""
    looks = {k: LOOKS[k] for k in ("bold", "link", "list")}
    with open(DIR + "/part.html", "w") as f: f.write(PART)
    def begin(s): app[0].do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Before ")
    say = 'expect "Only the words were put in"'
    begin("At once")
    with Hangs(app[0]):
        insert("pasted"); app[0].do("key ctrl+enter", "wait 1500"); app[0].shot("late-at-once")
        check(writing() and not beka.emails("At once"), "Send waits for it")
    e = until(lambda: beka.emails("At once", full=True), 20); check(e and not lost(e[0], looks), "and then it goes, whole", e and (lost(e[0], looks), html_of(e[0])))
    begin("In vain")
    with Hangs(app[0]):
        insert("pasted"); app[0].do("key ctrl+enter")
        becomes(lambda: app[0].tell(say)[0], "Send stops and says why", 18); app[0].shot("late-in-vain"); app[0].tell("wait 1500")
        check(writing() and not beka.emails("In vain"), "it has not gone")
        app[0].do("key ctrl+enter"); e = until(lambda: beka.emails("In vain", full=True), 20)
        check(e and all(w in html_of(e[0]) for w in ("Before", "heavy", "a link", "first point")), "the second Send sends it as it is", e and html_of(e[0]))
    begin("Shut")
    with Hangs(app[0]): insert("pasted"); app[0].do('click "Close and keep the draft" button', "wait 1500"); check(writing(), "closing waits too")
    until(lambda: not writing(), 10); check(not writing(), "and closes by itself"); e = settled("Shut"); check(e and not lost(e, looks), "the draft is whole", e and (lost(e, looks), html_of(e)))
    begin("Shut in vain")
    with Hangs(app[0]):
        insert("pasted"); app[0].do('click "Close and keep the draft" button')
        becomes(lambda: app[0].tell(say)[0], "it stays open and says why", 18); app[0].tell("wait 800"); check(writing(), "open")
        close(); e = settled("Shut in vain"); check(e and "first point" in html_of(e), "the second time it closes, with the words", e and html_of(e))

def green():
    """How many points on the screen have the colour of the picture"""
    app[0].tell(f"shot {DIR}/green.png")
    d = open(DIR + "/green.png", "rb").read(); at, z = 8, b""
    import struct, zlib
    while at < len(d):
        n, k = struct.unpack(">I4s", d[at:at + 8]); c = d[at + 8:at + 8 + n]; at += 12 + n
        if k == b"IHDR": w, h, _, kind = struct.unpack(">IIBB", c[:10])
        if k == b"IDAT": z += c
    p, bpp = zlib.decompress(z), {2: 3, 6: 4}[kind]; found, up = 0, bytearray(w * bpp)
    for y in range(h):
        f, line = p[y * (w * bpp + 1)], bytearray(p[y * (w * bpp + 1) + 1:(y + 1) * (w * bpp + 1)])
        if f == 1:
            for i in range(bpp, len(line)): line[i] = (line[i] + line[i - bpp]) & 255
        elif f == 2: line = bytearray((a + b) & 255 for a, b in zip(line, up))
        elif f == 3:
            for i in range(len(line)): line[i] = (line[i] + ((line[i - bpp] if i >= bpp else 0) + up[i]) // 2) & 255
        elif f == 4:
            for i in range(len(line)):
                a, b, c = line[i - bpp] if i >= bpp else 0, up[i], up[i - bpp] if i >= bpp else 0
                q = a + b - c; x, y_, v = abs(q - a), abs(q - b), abs(q - c); line[i] = (line[i] + (a if x <= y_ and x <= v else b if y_ <= v else c)) & 255
        up = line
        found += sum(1 for i in range(0, len(line), bpp) if line[i] < 60 and line[i + 1] > 130 and line[i + 2] < 80)
    return found
@test("picture lost")
def a_picture_whose_box_was_lost():
    """Every box is killed while the letter opens: its picture is read again by itself"""
    put_draft("Picture lost")
    app[0].tell(f"draft {app[0].email('Picture lost', 'ana')['id']}"); app[0].tell("wait 800"); full = green(); close()
    if not check(full > 500, "the picture is green", full): return
    h = Hangs(app[0]); over = threading.Event()
    def kills():
        while not over.is_set():
            for p in h.boxes():
                try: os.kill(p, signal.SIGKILL)
                except ProcessLookupError: pass
            time.sleep(.001)
    t = threading.Thread(target=kills, daemon=True); t.start(); time.sleep(.3)
    open_draft("Picture lost"); app[0].tell("wait 700"); app[0].shot("late-picture-lost"); none = green(); over.set(); t.join()
    check(none < 100, "it is not there while the boxes die", none)
    app[0].tell('click "Try again" button')
    becomes(lambda: green() > 500, "it comes by itself", 30); app[0].shot("late-picture-back"); close()
    e = settled("Picture lost"); check(e and not lost(e), "and the draft is whole", e and lost(e))

@test("picture put in")
def a_picture_put_in_and_sent():
    """A picture is pasted and the letter sent, or closed, before its box has answered: it goes along"""
    with open(DIR + "/green.png", "wb") as f: f.write(PNG)
    def begin(s):
        app[0].do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Look ")
        h = Hangs(app[0]); h.__enter__(); app[0].do(f"clip image/png {DIR}/green.png", "key ctrl+v", "wait 300"); return h
    def come(s):
        e = until(lambda: beka.emails(s, full=True), 40)
        return check(e and any(f["type"] == "image/png" for f in e[0]["attachments"]), f"{s}: the picture has gone along", e and (html_of(e[0]), e[0]["attachments"])) and e[0]
    h = begin("Soon there"); app[0].do("key ctrl+enter", "wait 1500"); app[0].shot("late-picture-in"); h.__exit__()
    e = come("Soon there"); check(e and "cid:" in html_of(e), "it came in time, and stands in the text", e and html_of(e))
    h = begin("Too late"); app[0].do("key ctrl+enter"); e = come("Too late"); h.__exit__()
    h = begin("Closed at once"); app[0].do('click "Close and keep the draft" button', "wait 1500"); h.__exit__(); app[0].quiet(); time.sleep(1)
    open_draft("Closed at once"); app[0].tell("wait 800"); app[0].shot("late-picture-closed")
    check(app[0].tell('expect "green.png"')[0] or green() > 100 or app[0].tell('expect "image.png"')[0] or app[0].tell('expect "Picture"')[0], "opened again it is there to be seen", writing())
    app[0].do("key ctrl+enter"); come("Closed at once")

names = sys.argv[1:]
code = kit.run(["two_accounts"] + (names or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]))
world.end()
sys.exit(code)
