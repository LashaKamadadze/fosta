"""The boxes in which letters are read (docs/sandbox.md) are killed, stopped, made slow, or come back late, while somebody reads, writes, answers, sends,
locks and quits. The program is the ordinary one; its boxes are treated so from outside. Afterwards: every word that was typed and every look of a draft is on
the server or still open, the window answers, and no process is left. late.py has the plain hang; this has the rest. Found by "chaos".
  RUN=boxes.py tests/app/withdraw.sh [part of a test's name ...]      HOW=stop,kill,slow,late2,late9   which ways (all)"""
import sys
sys.dont_write_bytecode = True
import html, kit, world, random
from kit import *
from world import *
import t1_start  # signs both accounts in

PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")
SIGN = '<div class="fosta-signature"><div><b>Ana of the mill</b> <a href="https://mill.example/">mill</a></div></div>'
RICH = ('<div>Words <b>heavy</b> and <a href="https://kept.example/x">a link</a></div><ul><li>first point</li><li>second point</li></ul>'
        '<table><tr><td>cell one</td><td>cell two</td></tr></table><div><img src="cid:pic1@example.org" width="40"></div>') + SIGN
LOOKS = {"bold": r"<b>heavy</b>|font-weight[^>]*>heavy", "link": r'href="https://kept\.example/x"', "list": r"<li", "table": r"<td", "picture": r"cid:",
         "signature": r"<b>Ana of the mill|font-weight[^>]*>Ana of the mill", "its link": r"https://mill\.example/"}
WAYS = os.environ.get("HOW", "stop,kill,slow,late2,late9").split(",")

class Boxes(threading.Thread):
    """stop: SIGSTOP, for as long as this holds. kill: each one, a moment after it is seen. slow: runs 3 ms of 40. lateN: stopped, and goes on after N seconds"""
    def __init__(self, pid, how):
        super().__init__(daemon=True)
        self.of, self.how, self.over, self.held, self.t0 = pid, how, threading.Event(), {}, time.time()
    @staticmethod
    def of_program(pid):
        found = []
        for p in os.listdir("/proc"):
            try:
                if p.isdigit() and open(f"/proc/{p}/cmdline").read().startswith("fosta-box\0") and int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1]) == pid: found.append(int(p))
            except (OSError, IndexError): pass
        return found
    def sig(self, p, s):
        try: os.kill(p, s)
        except ProcessLookupError: self.held.pop(p, None)
    def once(self):
        for p in self.of_program(self.of):
            if p not in self.held:
                self.held[p] = time.time()
                if self.how == "kill": self.sig(p, signal.SIGKILL)
                else: self.sig(p, signal.SIGSTOP)
    def run(self):
        while not self.over.is_set():
            self.once()
            if self.how == "slow":
                for p in list(self.held): self.sig(p, signal.SIGCONT)
                time.sleep(.003)
                for p in list(self.held): self.sig(p, signal.SIGSTOP)
                time.sleep(.037)
            elif self.how.startswith("late") and time.time() - self.t0 > float(self.how[4:]): break
            else: time.sleep(.002)
        self.go()
    def go(self):
        for p in list(self.held): self.sig(p, signal.SIGCONT)
    def __enter__(self): self.once(); self.start(); time.sleep(.2); return self
    def __exit__(self, *_): self.over.set(); self.join(); self.go()
def broken(how): return Boxes(app[0].p.pid, how)

def ms(*commands, own=0):
    """How long the window stood beyond what the commands take by themselves (own, in ms), at most, for each"""
    worst = 0
    for c in commands:
        t = time.time(); app[0].tell(c); worst = max(worst, (time.time() - t) * 1000 - own - (float(c[5:]) if c.startswith("wait ") else 0))
    return worst
def came(e): return " ".join(e["bodyValues"].get(p["partId"], {}).get("value", "") for p in e["htmlBody"] if p["type"] == "text/html")
def html_of(e): return re.sub(r'<div class="fosta-raw">([^<]*)</div>', lambda m: html.unescape(m[1]), came(e))  # in a draft what is quoted may be packed, whole, until a box can clean it (400)
def lost(e, looks=LOOKS): return [k for k, r in looks.items() if not re.search(r, html_of(e))] + ([] if "picture" not in looks or any((f["type"] or "").startswith("image/") for f in e["attachments"]) else ["its file"])
def there(subject, s=ana): return [e for e in s.emails(box=s.box(role="drafts")["id"], full=True) if (e["subject"] or "") == subject]
def put_draft(subject, html=RICH, text="Words heavy and a link", to="beka@example.org"):
    up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), PNG, "image/png"))
    made = ana.ask("Email/set", create={"d": {
        "mailboxIds": {ana.box(role="drafts")["id"]: True}, "keywords": {"$draft": True, "$seen": True}, "from": [{"email": "ana@example.org"}], "subject": subject,
        **({"to": [{"email": to}]} if to else {}),
        "bodyStructure": {"type": "multipart/related", "subParts": [{"type": "multipart/alternative", "subParts": [{"type": "text/plain", "partId": "t"}, {"type": "text/html", "partId": "h"}]},
                          {"type": "image/png", "name": "p.png", "cid": "pic1@example.org", "disposition": "inline", "blobId": up["blobId"]}]},
        "bodyValues": {"t": {"value": text}, "h": {"value": html}}}})
    if "d" not in (made.get("created") or {}): raise RuntimeError(made)
    until(lambda: app[0].email(subject, "ana"), 20)
    app[0].tell(f'do body "{subject}"')
def writing(): return json.loads(app[0].tell("writing")[1])
def open_draft(subject):
    e = app[0].email(subject, "ana")
    if not check(e, f"{subject}: it is known"): return False
    app[0].tell(f"draft {e['id']}")
    return check(until(lambda: any(w["subject"] == subject for w in writing()), 12), f"{subject}: it opens")
def close():
    for _ in range(8):
        if not writing(): return True
        app[0].tell("key esc"); app[0].tell("wait 300")
        if app[0].tell('expect "still being loaded"')[0]: until(lambda: not writing() or told() == "Only the words", 17)  # closing waits for what was put in
    if until(lambda: not writing(), 20): return note("it closed by itself when the box was given up") or True # closing waits for what was pasted
    app[0].shot("boxes-will-not-close")
    return check(not writing(), "the letter closes", writing())
def told(): return next((w for w in ("Only the words", "The formatting and the pictures") if app[0].tell(f'expect "{w}"')[0]), None)
def saying(): return [w for w in ("Only the words were put in", "The formatting and the pictures are still") if app[0].tell(f'expect "{w}"')[0]]
def whole_or_said(how, whole, said):
    """What was put in has its looks, or the person was told that it has not (yet); a box that only comes late brings them"""
    check(whole or said, f"{how}: put in with its looks, or it is said", (whole, said))
    if how in ("slow", "late2"): check(whole, f"{how}: and they came", said)
def ready(seconds=30): return until(lambda: not told(), seconds)
def settled(subject, want=1, s=ana):
    app[0].quiet(30); time.sleep(.5)
    d = there(subject, s)
    check(len(d) == want, f"{subject}: {want} on the server", [html_of(e)[:200] for e in d] or [(e["subject"], sorted(e["keywords"])) for e in s.emails(box=s.box(role="drafts")["id"])])
    return d[-1] if d else None
def away(): # nothing of an earlier test is in the way
    for _ in range(4):
        if not writing(): break
        app[0].tell("key esc"); app[0].tell("wait 200"); app[0].tell('click "Throw away" button'); app[0].tell("wait 200")
    app[0].tell("key esc"); app[0].tell("cmd go-inbox"); app[0].tell("wait 200")
def ways(fn):
    """The test once for each way"""
    def all_ways():
        for how in WAYS:
            away()
            if app[0].p.poll() is not None: check(False, f"the program is there before {how}"); app[0] = App("one")
            fn(how)
    all_ways.__name__ = fn.__name__
    all_ways.__module__ = "__main__"
    return test("331")(all_ways)

# ── Writing ─────────────────────────────────────────────────────
@ways
def draft_opened_changed_closed(how):
    """Opened, another subject, words typed when it takes them, closed"""
    s = f"Opened {how}"; put_draft(s)
    with broken(how):
        if not open_draft(s): return
        app[0].tell('click "Letter" text'); app[0].tell("key ctrl+end"); app[0].tell("type typedearly"); app[0].tell("wait 200")
        took = "typedearly" in writing()[0]["text"]
        app[0].do('click "Subject"', "key end", "type -b", "wait 2500"); app[0].shot(f"boxes-open-{how}")
        close()
        e = settled(s + "-b"); check(e and not lost(e), f"{how}: closed again it is whole", e and (lost(e), html_of(e)[:400]))
        check(not took or (e and "typedearly" in html_of(e)), f"{how}: what it took is there", e and html_of(e)[:400])
    if how == "stop": return
    if not e or not open_draft(s + "-b"): return
    ready(); app[0].do('click "Letter" text', "key ctrl+home", "type later ", "wait 2500"); close()
    e = settled(s + "-b"); check(e and not lost(e) and "later" in html_of(e), f"{how}: afterwards it takes words and stays whole", e and (lost(e), html_of(e)[:400]))

@ways
def scheduled_and_called_back(how):
    s = f"For later {how}"; put_draft(s)
    if not open_draft(s): return
    ready(); app[0].do("later 3600", "wait 1500"); app[0].quiet(30)
    if not check(until(lambda: "scheduled" in str(ana.where(s)).lower() or any(o["subject"] == s for o in app[0].model("none")["outbox"]), 20), "it waits for its time", ana.where(s)): return
    with broken(how):
        ok, why = app[0].tell(f"take-back {s}"); app[0].tell("wait 600")
        if not check(ok and until(writing, 15), f"{how}: called back it is open", why): app[0].shot(f"boxes-later-{how}"); return
        app[0].shot(f"boxes-later-{how}"); app[0].tell("wait 2500"); close()
        e = settled(s); check(e and not lost(e), f"{how}: called back it is whole", e and (lost(e), html_of(e)[:400]))
    check(not beka.emails(s), f"{how}: and it has not gone out")

@ways
def pasted(how):
    """HTML from another program, into a letter that has looks already"""
    s = f"Pasted {how}"; put_draft(s)
    with open(DIR + "/clip.html", "w") as f: f.write('<p>From <b>elsewhere</b> with <a href="https://paste.example/p">an address</a></p><ul><li>pasted point</li></ul>')
    if not open_draft(s): return
    ready()
    with broken(how):
        app[0].do('click "Letter" text', "key ctrl+home", f"clip text/html {DIR}/clip.html"); stood = ms("key ctrl+v"); app[0].tell("type andmore "); app[0].tell("wait 3000"); app[0].shot(f"boxes-paste-{how}"); said = saying()
        app[0].quiet(20); close(); e = settled(s); had = html_of(e) if e else ""
        check(e and not lost(e), f"{how}: the letter around it is whole", e and (lost(e), had[:500]))
        check(all(w in had for w in ("From", "elsewhere", "an address", "pasted point", "andmore")), f"{how}: all pasted and typed words are there", had[:600])
        order = [had.find(w) for w in ("elsewhere", "andmore", "Words")]; check(order == sorted(order), f"{how}: in their order", (order, had[:500]))
        whole_or_said(how, bool(re.search('<b>elsewhere|bold[^>]*>elsewhere', had)) and 'paste.example' in had, said)
        note(f"{how}: the window stood {stood:.0f} ms at the paste; whole {'paste.example' in had}, said {said}")

@ways
def pasted_and_sent(how):
    """Pasted and sent in one breath: it goes whole when the box comes; else it stops once and says so, and with the next Send the words go. Closed: the same"""
    with open(DIR + "/clip.html", "w") as f: f.write('<p>From <b>elsewhere</b> with <a href="https://paste.example/p">an address</a></p>')
    s = f"Breath {how}"; app[0].do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Mine ")
    with broken(how):
        app[0].do(f"clip text/html {DIR}/clip.html", "key ctrl+v", "key ctrl+enter"); t = time.time(); app[0].tell("wait 700"); app[0].shot(f"boxes-breath-{how}")
        e = until(lambda: beka.emails(s, full=True) or (writing() and saying() == ["Only the words were put in"] and "stopped"), 30); app[0].shot(f"boxes-breath-{how}-then"); took = time.time() - t
        if e == "stopped":
            time.sleep(1); check(writing() and not beka.emails(s), f"{how}: it has stopped, and is open"); app[0].do('click "Letter" text', "key ctrl+enter"); e = until(lambda: beka.emails(s, full=True), 30); note(f"{how}: it stopped after {took:.0f} s and went with the second Send")
        else: note(f"{how}: gone after {took:.0f} s")
    had = html_of(e[0]) if e else ""; time.sleep(1); check(len(beka.emails(s)) == 1 and all(w in had for w in ("Mine", "elsewhere", "an address")), f"{how}: it arrives once with all words", (len(beka.emails(s)), had[:400], writing()))
    if how in ("slow", "late2"): check("paste.example" in had and took < 14, f"{how}: and whole", had[:400])
    if not e: app[0].shot(f"boxes-breath-{how}-stuck")

TEMPLATE = [False]
def template_there():
    if TEMPLATE[0]: return
    app[0].do("cmd settings", "wait 300", 'click "Templates" tab', "wait 300", 'click "Add a template" button', "wait 300", 'click "Name"', "type Mould", 'click "Text" text', "key ctrl+b", "type boldwords",
              "key ctrl+b", "type andplain", "wait 1500")
    for _ in range(5):
        if app[0].tell("check settings closed")[0]: break
        app[0].tell("key esc"); app[0].tell("wait 300")
    TEMPLATE[0] = True
@ways
def template_put_in(how):
    template_there(); s = f"Moulded {how}"; put_draft(s)
    if not open_draft(s): return
    ready()
    with broken(how):
        app[0].do('click "Letter" text', "key ctrl+home", 'click "More" button', "wait 300", 'click "Templates" menuitem', "wait 400", 'click "Mould"', "wait 3000"); app[0].shot(f"boxes-template-{how}")
        said = saying(); t = writing()[0]["text"]; close(); e = settled(s); had = html_of(e) if e else ""
        check(e and not lost(e), f"{how}: the letter around it is whole", e and (lost(e), had[:500]))
        check("boldwords" in had and "andplain" in had, f"{how}: the template's words are in it", (t[:100], had[:500]))
        whole_or_said(how, bool(re.search('<b>boldwords|bold[^>]*>boldwords', had)), said)

@ways
def answers_begun(how):
    """Reply, reply to all, forward, redirect, forward as a file, begun while the box is broken"""
    n = how
    html = '<p>Their <b>heavy</b> words, <a href="https://kept.example/x">a link</a></p><ul><li>one point</li></ul><table><tr><td>cell one</td></tr></table><img src="cid:pic1@example.org">'
    raw = (f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Asked {n}\r\nMessage-ID: <asked{n}{os.getpid()}@example.net>\r\nDate: Sun, 27 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n"
           f"--m\r\nContent-Type: multipart/related; boundary=r\r\n\r\n--r\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{html}\r\n--r\r\nContent-Type: image/png; name=p.png\r\nContent-ID: <pic1@example.org>\r\nContent-Disposition: inline\r\nContent-Transfer-Encoding: base64\r\n\r\n"
           + base64.b64encode(PNG).decode() + "\r\n--r--\r\n--m\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=plan.bin\r\n\r\n" + "x" * 3000 + "\r\n--m--\r\n")
    deliver("ana", f"Asked {n}", raw=raw)
    if not check(until(lambda: app[0].email(f"Asked {n}", "ana"), 20), "the letter is here"): return
    app[0].do("cmd go-inbox", "wait 300", f'click "Outside, Asked {n}" listitem', "wait 1500")
    for command, prefix, whole in (("reply", "Re: ", False), ("forward", "Fwd: ", True), ("redirect", "", True)):
        with broken(how):
            app[0].tell(f"cmd {command}"); app[0].tell("wait 1200")
            if not check(until(writing, 12), f"{how}: {command}: it is open"): app[0].shot(f"boxes-{command}-{how}"); continue
            app[0].tell('click "Letter" text'); app[0].tell("key ctrl+home"); app[0].tell(f"type mine{command}"); app[0].tell("wait 300")
            took = any(f"mine{command}" in w["text"] for w in writing()); app[0].tell('click "Subject"'); app[0].tell("key end"); app[0].tell("type X"); app[0].tell("wait 2500"); app[0].shot(f"boxes-{command}-{how}")
            subject = writing()[0]["subject"]; close(); e = settled(subject); had = html_of(e) if e else ""
            check(all(w in had for w in ("Their", "heavy", "words", "a link", "one point", "cell one")), f"{how}: {command}: all the words of the other one", had[:700])
            check(not took or f"mine{command}" in had, f"{how}: {command}: and what was typed", had[:300])
            looks = lost(e, {k: LOOKS[k] for k in ("bold", "link", "list", "table", "picture")}) if e else ["all"]
            if whole:
                check(not looks, f"{how}: {command}: what is passed on has its looks and its picture", (looks, had[:700]))
                check(e and any(f["name"] == "plan.bin" for f in e["attachments"]), f"{how}: {command}: and its file", e and [f["name"] for f in e["attachments"]])
            elif looks: note(f"{how}: {command}: the quotation lost {looks}")
        ana.ask("Email/set", destroy=[x["id"] for x in there(subject)]); away(); app[0].do(f'click "Outside, Asked {n}" listitem', "wait 700")

@ways
def new_letter_with_signature(how):
    """The signature is still being read when the letter is written and sent"""
    ids = ana.ask("Identity/get", ids=None)["list"]
    if "of the mill" not in str(ids[0].get("htmlSignature")):
        ana.ask("Identity/set", update={ids[0]["id"]: {"htmlSignature": '<div><b>Ana of the mill</b> <a href="https://mill.example/">mill</a></div>', "textSignature": "Ana of the mill"}}); restart()
    s = f"Signed {how}"
    with broken(how):
        app[0].do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}"); app[0].tell('click "Letter" text'); app[0].tell("type Mywords"); app[0].tell("wait 300")
        app[0].shot(f"boxes-new-{how}"); took = "Mywords" in writing()[0]["text"]; check(took, f"{how}: a new letter takes words at once", writing())
        app[0].do("key ctrl+enter")
        e = until(lambda: beka.emails(s, full=True), 25)
        if not check(e, f"{how}: it goes out", (writing(), app[0].model("none")["outbox"])): app[0].shot(f"boxes-new-{how}-stays"); return
        had = html_of(e[0]); check("Mywords" in had and re.search(LOOKS["signature"], had) and "mill.example" in had, f"{how}: with its words and the whole signature", had[:500])

@ways
def quick_reply(how):
    deliver("ana", f"Quick {how}", headers={"Content-Type": "text/html; charset=utf-8"}, text='<p>A <b>heavy</b> question</p>')
    until(lambda: app[0].email(f"Quick {how}", "ana"), 20); app[0].do("cmd go-inbox", "wait 300", f'click "Outside, Quick {how}" listitem', "wait 1200")
    with broken(how):
        if not check(app[0].tell('click "Reply to Outside" button')[0], f"{how}: the field is there"): app[0].shot(f"boxes-quick-{how}"); return
        app[0].do("wait 200", "type Quickwords", "wait 2500"); app[0].shot(f"boxes-quick-{how}")
        app[0].tell("key ctrl+enter"); app[0].tell("wait 1000")
    e = until(lambda: ana.emails(f"Re: Quick {how}", full=True) and [x for x in ana.emails(f"Re: Quick {how}", full=True) if "$draft" not in x["keywords"]], 30)
    check(e and "Quickwords" in html_of(e[0]) + str(e[0]["bodyValues"]) and "question" in str(e[0]["bodyValues"]), f"{how}: the quick reply goes out with its words and the quotation", (e and str(e[0]["bodyValues"])[:400], writing(), app[0].model("none")["outbox"]))
    if not e: app[0].shot(f"boxes-quick-{how}-after")

@ways
def program_dies_or_ends(how):
    """The program is killed, or ended, with a draft open whose box is broken"""
    for end in ("killed", "ended", "ended by SIGTERM"):
        away(); s = f"Gone {how} {end.split()[-1]}"; put_draft(s)
        with broken(how):
            if not open_draft(s): continue
            app[0].tell('click "Letter" text'); app[0].tell("type early"); app[0].do('click "Subject"', "key end", "type -c", "wait 1600")
            t = time.time()
            if end == "killed": app[0].kill()
            elif end == "ended":
                try: app[0].tell("cmd quit")
                except (EOFError, BrokenPipeError): pass
            else: app[0].p.send_signal(signal.SIGTERM)
            gone = until(lambda: app[0].p.poll() is not None, 20)
            if not check(gone, f"{how}: {end}: the program ends"): app[0].shot(f"boxes-end-{how}"); app[0].kill()
            took = time.time() - t
            if took > 3: note(f"{how}: {end}: it took {took:.1f} s")
        # 5 s are for a busy machine, and still a proof: a box that is waited for is given up after 8 s, one that works after 10 s, so what is gone before went with the program
        left = lambda: [p for p in os.listdir("/proc") if p.isdigit() and box_alive(p)]; until(lambda: not left(), 5); left = left()
        check(not left, f"{how}: {end}: no box is left behind", left)
        app[0] = App("one"); until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 30); time.sleep(1.5); ready(); app[0].quiet(30)
        if writing(): close()
        e = settled(s + "-c") if there(s + "-c") else settled(s); check(e and not lost(e), f"{how}: {end}: the letter is whole after another start", e and (lost(e), html_of(e)[:400]))
def box_alive(p):
    try: return open(f"/proc/{p}/cmdline").read().startswith("fosta-box\0") and open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError: return False

@ways
def undone_and_enlarged(how):
    """Ctrl+Z, Ctrl+Y, larger and smaller while it is late"""
    s = f"Moved {how}"; put_draft(s)
    with broken(how):
        if not open_draft(s): return
        app[0].tell('click "Enlarge" button'); app[0].tell("wait 600"); app[0].tell('click "Letter" text')
        for k in ("ctrl+z", "ctrl+z", "ctrl+y", "ctrl+a", "delete", "ctrl+z"): app[0].tell("key " + k)
        app[0].tell("wait 1500"); app[0].shot(f"boxes-large-{how}"); app[0].tell('click "Make smaller" button'); app[0].tell("wait 600")
        app[0].do('click "Subject"', "key end", "type -d", "wait 2500"); close()
        e = settled(s + "-d"); check(e and not lost(e), f"{how}: whole", e and (lost(e), html_of(e)[:400]))

# ── Reading ─────────────────────────────────────────────────────
@ways
def read_and_scrolled(how):
    """Letter after letter; the window answers all the time, and says what is wrong"""
    big = "".join(f"<p>Paragraph {i} with <b>bold</b> and <a href='https://x.example/{i}'>a link {i}</a></p>" for i in range(1500))
    names = [f"Read {how} {i}" for i in range(4)]
    for i, s in enumerate(names): deliver("ana", s, headers={"Content-Type": "text/html; charset=utf-8"}, text=big if i % 2 else f"<h1>Short {i}</h1><p>shortwords</p>")
    if not check(until(lambda: all(app[0].email(s, "ana") for s in names), 30), "they are here"): return
    app[0].do("cmd go-inbox", "wait 500"); worst = {}
    def step(what, *c): worst[what] = max(worst.get(what, 0), ms(*c))
    with broken(how):
        for s in names * 2:
            step("open", f'click "Outside, {s}" listitem', "wait 100"); step("scroll", "scroll 1000 700 0 600", "wait 40", "scroll 1000 700 0 6000", "wait 40"); step("theme", "theme light", "wait 60", "theme dark"); step("find", "key ctrl+f", "type Paragraph 7", "wait 100", "key esc")
            step("select", "key ctrl+a", "wait 40", "key ctrl+c", "wait 40"); step("size", "size 1200 1000 1", "wait 50", "size 1500 1700 1"); step("rest", "wait 400")
        app[0].do(f'click "Outside, {names[0]}" listitem'); app[0].tell("wait 1500"); app[0].shot(f"boxes-read-{how}")
        if how in ("stop", "kill"):
            says = until(lambda: app[0].tell('expect "Show as plain text" button')[0], 25)
            if check(says, f"{how}: it says that the letter cannot be shown"):
                app[0].tell('click "Show as plain text" button'); app[0].tell("wait 500"); app[0].shot(f"boxes-read-{how}-plain")
                check(app[0].tell('expect "Shown as plain text"')[0], f"{how}: plain text can be had")
    app[0].tell("wait 1500"); app[0].tell('click "Try again" button'); app[0].do(f'click "Outside, {names[1]}" listitem', "wait 2000"); app[0].shot(f"boxes-read-{how}-after")
    ok = app[0].tell('expect "a link 0" link')[0] or app[0].tell('expect "a link 1" link')[0]
    if not ok: app[0].tell('click "Try again" button'); app[0].tell("wait 2500"); ok = app[0].tell('expect "a link 0" link')[0] or app[0].tell('expect "a link 1" link')[0]
    check(ok, f"{how}: with good boxes again it is shown as ever")
    note(f"{how}: the window stood at most, ms: " + ", ".join(f"{k} {v:.0f}" for k, v in worst.items()))
    check(max(v for k, v in worst.items()) < 1200, f"{how}: and never for more than about a second", worst)

@ways
def files_previewed(how):
    """A PDF, a picture, an event, contacts and a letter in a file: shown, or it says so, and Try again brings them; saving never needs a box"""
    media = os.path.dirname(os.path.realpath(__file__)) + "/../../media/"
    ics = b"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:e%s@x\r\nDTSTAMP:20261227T010000Z\r\nDTSTART:20270105T100000Z\r\nDTEND:20270105T110000Z\r\nSUMMARY:Boxmeeting\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n" % how.encode()
    vcf = b"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Vera Card\r\nN:Card;Vera;;;\r\nEMAIL:vera@example.net\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:3.0\r\nFN:Otto Card\r\nN:Card;Otto;;;\r\nEMAIL:otto@example.net\r\nEND:VCARD\r\n"
    files = [("page.pdf", "application/pdf", open(media + "cairo.pdf", "rb").read()), ("pic.webp", "image/webp", open(media + "lossy.webp", "rb").read()), ("day.ics", "text/calendar", ics), ("two.vcf", "text/vcard", vcf),
             ("inner.eml", "message/rfc822", b"From: x@example.net\r\nTo: y@example.net\r\nSubject: Innerletter\r\nContent-Type: text/html\r\n\r\n<p>innerwords <b>heavy</b></p>\r\n")]
    s = f"Files {how}"
    raw = f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {s}\r\nMessage-ID: <f{how}{os.getpid()}@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nFive files.\r\n"
    for name, kind, data in files: raw += f"--m\r\nContent-Type: {kind}; name={name}\r\nContent-Disposition: attachment; filename={name}\r\n" + ("\r\n" + data.decode() if kind == "message/rfc822" else "Content-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(data).decode().replace("\n", "\r\n")) + "\r\n"
    deliver("ana", s, raw=raw + "--m--\r\n")
    if not check(until(lambda: app[0].email(s, "ana"), 20), "the letter is here"): return
    app[0].do("cmd go-inbox", "wait 300", f'click "Outside, {s}" listitem', "wait 1500")
    stands = 0
    with broken(how):
        for name, _, _ in files:
            if name == "day.ics": continue # shown as the event, see invitation_opened
            stands = max(stands, ms(f'click "{name}"', "wait 300", "scroll 700 700 0 300", "wait 900")); app[0].shot(f"boxes-file-{name.replace('.', '-')}-{how}")
            if how == "kill": check(any(app[0].tell(f'expect "{w}"')[0] for w in ("Something in this file stopped", "Something on this page stopped", "Try again", "Show as plain text")), f"{how}: {name}: it says that it cannot be shown")
            app[0].tell("key esc"); app[0].tell("wait 150")
    check(stands < 1200, f"{how}: the window answers", stands)
    for name, sign in (("page.pdf", "Page 1 of"), ("two.vcf", "Vera Card"), ("inner.eml", "innerwords")):
        app[0].do("wait 400", f'click "{name}"', "wait 1500")
        if app[0].tell('expect "Try again" button')[0]: app[0].do('click "Try again" button', "wait 1500")
        seen = app[0].tell(f'expect "{sign}"')[0]; ill = app[0].tell('expect "stopped Fosta"')[0]; app[0].shot(f"boxes-again-{name.replace('.', '-')}-{how}")
        check(not ill, f"{how}: {name}: with good boxes it is shown again"); app[0].tell("key esc")
        if not seen: note(f"{how}: {name}: '{sign}' has no name of its own here")

@ways
def photo_and_contacts(how):
    """A photo for a contact, and a file with contacts to import, in a broken box: nothing halves, nothing is lost, and with good boxes it goes"""
    with open(DIR + "/face.webp", "wb") as f: f.write(open(os.path.dirname(os.path.realpath(__file__)) + "/../../media/lossy.webp", "rb").read())
    with open(DIR + "/many.vcf", "w") as f: f.write("".join(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:{how} Many{i}\r\nN:Many{i};{how};;;\r\nEMAIL:{how}{i}@example.net\r\nEND:VCARD\r\n" for i in range(40)))
    app[0].do("cmd go-contacts", "wait 400", "cmd new-contact", "wait 400")
    with broken(how):
        stands = ms(f'drop "Choose a photo" {DIR}/face.webp', "wait 1500"); app[0].shot(f"boxes-photo-{how}")
        check(stands < 1200, f"{how}: the window answers while a photo is read", stands); app[0].tell("key esc"); app[0].tell("wait 200")
        open_still = app[0].tell('expect "Add contact" button')[0]
    app[0].tell("wait 500")
    if not open_still: app[0].tell("cmd new-contact"); app[0].tell("wait 400")
    app[0].tell(f'drop "Choose a photo" {DIR}/face.webp'); ok = until(lambda: app[0].tell('expect "Fit the photo into the stamp" heading')[0], 15); app[0].shot(f"boxes-photo-{how}-after"); check(ok, f"{how}: with good boxes the photo comes")
    for _ in range(3): app[0].tell("key esc"); app[0].tell("wait 200")
    app[0].tell("cmd go-inbox")

@ways
def invitation_opened(how):
    """An invitation opened for the first time while the box is broken: the event is there, or it says that it could not be read; afterwards it can be had"""
    s = f"Invited {how}"; ics = f"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:inv{how}{os.getpid()}@x\r\nDTSTAMP:20261227T010000Z\r\nDTSTART:20270105T100000Z\r\nDTEND:20270105T110000Z\r\nORGANIZER:mailto:outside@example.net\r\nATTENDEE;PARTSTAT=NEEDS-ACTION;RSVP=TRUE:mailto:ana@example.org\r\nSUMMARY:Meeting {how}\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"
    with broken(how):
        deliver("ana", s, raw=f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {s}\r\nMessage-ID: <i{how}{os.getpid()}@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nPlease come.\r\n--m\r\nContent-Type: text/calendar; method=REQUEST; charset=utf-8; name=invite.ics\r\nContent-Disposition: attachment; filename=invite.ics\r\n\r\n{ics}--m--\r\n")
        if not check(until(lambda: app[0].email(s, "ana"), 20), "it is here"): return
        app[0].do("cmd go-inbox", "wait 300", f'click "Outside, {s}" listitem', "wait 2500"); app[0].shot(f"boxes-invite-{how}")
        until(lambda: app[0].tell('expect "Try again" button')[0] or app[0].tell('expect "Yes" button')[0], 15) # until then "Loading the letter" stands there
        shown = app[0].tell('expect "Accept" button')[0] or app[0].tell('expect "Yes" button')[0]; says = [w for w in ("Try again", "invite.ics", "could not", "stopped Fosta", "Loading the letter") if app[0].tell(f'expect "{w}"')[0]]
        note(f"{how}: meanwhile: answer buttons {shown}, says {says}")
        check(shown or says, f"{how}: an invitation that cannot be read is not passed over in silence")
    app[0].tell("wait 1500"); app[0].do("cmd go-calendar", "wait 200", "cmd go-inbox", "wait 300", f'click "Outside, {s}" listitem', "wait 2000"); app[0].shot(f"boxes-invite-{how}-after")
    if app[0].tell('expect "Try again" button')[0]: app[0].do('click "Try again" button', "wait 2000"); app[0].shot(f"boxes-invite-{how}-again")
    ok = app[0].tell('expect "Accept" button')[0] or app[0].tell('expect "Yes" button')[0]
    check(ok, f"{how}: with good boxes the invitation can be answered")
    if not ok:
        restart(); app[0].do("cmd go-inbox", "wait 500", f'click "Outside, {s}" listitem', "wait 2500"); app[0].shot(f"boxes-invite-{how}-restarted"); note(f"{how}: after another start the answer buttons are there: {app[0].tell('expect "Yes" button')[0]}")

@test("331")
def letters_for_hours():
    """All sample letters (build/letters/eml), one after the other, ROUNDS times: boxes, memory, open files. Then every box is killed 200 times"""
    folder = os.path.dirname(os.path.realpath(__file__)) + "/../../../build/letters/eml/"; n = 0
    if not os.path.isdir(folder): note("there are no sample letters here (tests/tools/letters.sh)"); return
    away(); box = ana.box(role="inbox")["id"]
    for f in sorted(os.listdir(folder)):
        raw = open(folder + f, "rb").read()
        try:
            up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), raw, "message/rfc822"))
            n += "i" in (ana.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {box: True}, "keywords": {}, "receivedAt": "2026-12-27T00:00:00Z"}}).get("created") or {})
        except Exception as e: note(f"{f}: {type(e).__name__}")
    has = lambda: len(app[0].model("")["emails"]); want = len(ana.emails()) + len(beka.emails())
    app[0].tell("cmd refresh") # 0.15.5 does not push what is imported
    t = time.time(); all_here = until(lambda: has() >= want, 60, .5); check(all_here, "all of them come to the program by themselves", (has(), want, app[0].model("none")["accounts"][0]))
    if not all_here: app[0].tell("cmd refresh"); note(f"after Ctrl+R: {until(lambda: has() >= want, 30, .5)} {has()}"); open(f"{os.environ['SHOTS']}/hours-log.txt", "w").write(app[0].tail(60000))
    else: note(f"{want} letters here after {time.time() - t:.0f} s")
    app[0].do("cmd go-inbox", "wait 1500")
    rows, most = [], 0
    def now():
        pid = app[0].p.pid; b = Boxes.of_program(pid)
        return int(next(l for l in open(f"/proc/{pid}/status") if l.startswith("VmRSS")).split()[1]) // 1024, len(os.listdir(f"/proc/{pid}/fd")), len(b), sum(int(next((l for l in open(f"/proc/{x}/status") if l.startswith("VmRSS")), "x 0").split()[1]) for x in b if os.path.exists(f"/proc/{x}/status")) // 1024
    for r in range(int(os.environ.get("ROUNDS", 6))):
        app[0].tell("key esc"); app[0].do("key home", "key enter"); app[0].tell("wait 200"); opened = set()
        for i in range(n):
            app[0].tell("key j"); app[0].tell("wait 60"); app[0].tell("scroll 1000 700 0 2000")
            opened.add(str(app[0].model("none").get("open"))) if i % 10 == 0 else None
            if i % 5 == 0: most = max(most, len(Boxes.of_program(app[0].p.pid)))
        rows.append(now()); app[0].shot(f"boxes-hours-{r}")
    note(f"{n} letters; MB, files open, boxes, their MB after each round: {rows}; most boxes at once {most}")
    check(len(opened) > 10 or opened == {"None"}, "letters were opened", opened)
    check(all(r[2] <= 5 for r in rows), "at rest: the open letter's box and the four that may wait", rows) # while it runs, those of pictures and of the letter before come to it
    check(rows[-1][1] <= rows[1][1] + 3, "open files do not grow", rows); check(rows[-1][0] < rows[1][0] * 1.25, "memory does not grow", rows)
    b = Boxes(app[0].p.pid, "kill"); killed = 0; app[0].tell("key esc"); app[0].do("key home", "key enter")
    for i in range(200):
        for x in Boxes.of_program(app[0].p.pid): b.sig(x, signal.SIGKILL); killed += 1
        app[0].tell("key j"); app[0].tell("wait 80")
    check(killed > 150, "boxes were killed", killed)
    app[0].tell("wait 1500"); after = now(); dead = sum(1 for q in os.listdir("/proc") if q.isdigit() and zombie(q, app[0].p.pid))
    note(f"{killed} boxes killed; afterwards {after}, unburied {dead}"); check(after[1] <= rows[-1][1] + 3 and dead <= 4 and after[2] <= 5, "after hundreds of killed boxes they do not pile up (one that dies while it waits is buried when the next is wanted)", (after, dead))
def zombie(q, pid):
    try: v = open(f"/proc/{q}/stat").read().rsplit(")", 1)[1].split(); return v[0] == "Z" and int(v[1]) == pid
    except (OSError, IndexError): return False

def big_png(w=1100, h=900):
    import zlib, struct
    rnd = random.Random(w); rows = b"".join(b"\0" + rnd.randbytes(w * 3) for _ in range(h))
    part = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
    return b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress(rows, 1)) + part(b"IEND", b"")
@ways
def pictures_and_sent_at_once(how):
    """414: two pictures pasted and the letter sent in the same breath: both arrive, once, and the words"""
    for n, d in (("small", PNG), ("big", big_png())):
        with open(f"{DIR}/{n}.png", "wb") as f: f.write(d)
    def arrives(s, pictures):
        e = until(lambda: beka.emails(s, full=True), 60); time.sleep(.5); e = beka.emails(s, full=True)
        ok = check(len(e) == 1 and "Lookwords" in html_of(e[0]) and sum((f["type"] or "").startswith("image/") for f in e[0]["attachments"]) == pictures, f"{s}: arrives once, with {pictures} pictures and its words", [(html_of(x)[:200], [(f["name"], f["type"], f["size"]) for f in x["attachments"]]) for x in e] or (writing(), app[0].model("none")["outbox"], app[0].model("none")["accounts"][0]["error"]))
        if ok: note(f"{s}: {len(re.findall('cid:', html_of(e[0])))} of {pictures} stand in the text")
        else: app[0].shot(f"boxes-pictures-{how}-{pictures}")
    def begin(s): app[0].do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Lookwords ")
    begin(f"Two {how}")
    with broken(how):
        app[0].do(f"clip image/png {DIR}/small.png", "key ctrl+v", f"clip image/png {DIR}/big.png", "key ctrl+v", "key ctrl+enter"); app[0].tell("wait 1000"); app[0].shot(f"boxes-pictures-{how}"); arrives(f"Two {how}", 2)
    away()
    if how != WAYS[0]: return
    begin("Healthy"); app[0].do(f"clip image/png {DIR}/big.png", "key ctrl+v", "key ctrl+enter"); arrives("Healthy", 1)
    for n, (picture, late, ms_) in enumerate(((False, False, 30), (True, False, 30), (True, True, 30), (True, True, 1000), (True, True, 2500), (True, True, 5000))):
        t = f"Killed {n}"; begin(t); b = broken("stop") if late else None
        if b: b.__enter__()
        app[0].do(*([f"clip image/png {DIR}/big.png", "key ctrl+v"] if picture else []), "key ctrl+enter"); picture or app[0].tell("saved"); app[0].tell(f"wait {ms_}"); app[0].kill()
        if b: b.__exit__()
        app[0] = App("one"); app[0].tell("wait 5000"); app[0].quiet(30); time.sleep(1)
        e, d, w, out = beka.emails(t, full=True), there(t), [w["subject"] for w in writing()], [o["subject"] for o in app[0].model("none")["outbox"]]
        note(f"killed {ms_} ms after Send, picture {picture}, its box {'hangs' if late else 'well'}: arrived {len(e)}, drafts {len(d)}, open {w}, waiting {out}, files {[len(x['attachments']) for x in e + d]}")
        check(e or d or w or out or ms_ < 100 and picture, f"killed {ms_} ms after Send: it has gone or is kept", (picture, late)); away()

@ways
def locked_and_unlocked(how):
    """The lock falls while a draft and a letter are late, and is opened again"""
    if not hasattr(locked_and_unlocked, "set"):
        app[0].do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Set a passphrase"', "type correct horse", "key tab", "type correct horse", "key enter"); app[0].do('expect "Lock now"'); locked_and_unlocked.set = True
        for _ in range(4):
            if app[0].tell("check settings closed")[0]: break
            app[0].tell("key esc"); app[0].tell("wait 300")
    s = f"Locked {how}"; put_draft(s)
    with broken(how):
        if not open_draft(s): return
        app[0].do('click "Subject"', "key end", "type -e", "cmd settings", "wait 300", 'click "Privacy" tab', "wait 200", 'click "Lock now"'); check(app[0].tell('expect "Unlock"')[0], f"{how}: it locks"); app[0].tell("wait 1500"); app[0].shot(f"boxes-locked-{how}")
        app[0].do("type correct horse", "key enter"); check(until(lambda: app[0].tell('absent "Unlock"')[0], 20), f"{how}: it opens"); app[0].tell("wait 1500")
        app[0].tell("key esc"); app[0].tell("wait 300"); close(); e = settled(s + "-e"); check(e and not lost(e), f"{how}: whole", e and (lost(e), html_of(e)[:400]))

names = sys.argv[1:]
if __name__ == "__main__":
    code = kit.run(["two_accounts"] + (names or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]))
    world.end()
    sys.exit(code)
