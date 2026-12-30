"""351, the earlier letter that nobody has loaded, and what is beside it: Send at once, a slow, a silent and a broken line, several earlier letters of which one does
not come, the switch in the person's own hand during that time, and a long ordinary conversation, which nothing may hold up.
  RUN=../audit/earlier_ways.py tests/app/withdraw.sh [part of a test's name ...]"""
import os, sys, time
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import itertools, subprocess
import desks, kit, posting, sealed_doubt
from kit import *
from desks import ana, beka, body
from sealed_doubt import keys
from withdraw import on_its_disk
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
LONG = "An ordinary sentence that says nothing at all. " * 12
SHUT = LONG + "\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nhQEMA\r\n-----END PGP MESSAGE-----"
def lay_down(raw):
    """An old letter, in another mailbox than the inbox: what is younger than 60 days there is fetched ahead, and would lie on the disk already"""
    box = ana.box("Old") or ana.ask("Mailbox/set", create={"x": {"name": "Old"}})["created"]["x"]; up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), raw, "message/rfc822"))
    r = ana.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {box["id"]: True}, "keywords": {"$seen": True}, "receivedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() - 90 * 86400))}}); check(r.get("created"), "an old letter is laid down", r)
def talk(name, texts):
    """A conversation, delivered while the program is closed, so that no earlier letter of it was ever opened. The subject of the last"""
    ids = []
    for i, text in enumerate(texts):
        s = ("Re: " if i else "") + name; more = f"In-Reply-To: {ids[-1]}\r\nReferences: {' '.join(ids)}\r\n" if ids else ""; ids.append(f"<{name.replace(' ', '')}.{i}@example.org>")
        raw = (f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {s}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime(time.time() - 60 * (len(texts) - i) - (90 * 86400 if i < len(texts) - 1 else 0)))}\r\nMessage-ID: {ids[-1]}\r\n{more}"
               f"MIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\n{text}\r\n").encode()
        deliver("ana", s, raw=raw, mail_from="beka@example.org") if i == len(texts) - 1 else lay_down(raw)
    until(lambda: len([e for e in ana.emails() if e["subject"].endswith(name)]) == len(texts), 30)
def fresh(d, name, texts):
    posting.reset(); d.line.set("on"); d.quiet(); d.quit(); talk(name, texts); d.start(); until(lambda: len([e for e in d.a.emails(name)]) == len(texts), 30); time.sleep(1)
    last = max(d.a.emails(name), key=lambda e: e["date"]); d.do("cmd go-inbox", "wait 300"); return last["id"]
def loaded(d, name): return sum(e["body"] == 2 for e in d.a.emails(name))
def answer(d, name, w, line=None):
    row = next((r for r in (f"Beka Test, Re: {name}", f"Beka Test, {name}", f"Beka, {name}") if d.tell(f'expect "{r}" listitem')[0]), None); before = loaded(d, name)
    if line is not None: d.line.set(line)
    d.tell(f'rclick "{row}" listitem'); d.tell("wait 150"); d.tell('click "Reply" menuitem'); ok = until(lambda: d.writing(), 25, .02); t = time.time(); d.tell('click "Letter" text'); d.tell(f"type {w}"); return ok, t, before
mine = lambda d, w: next((v for v in d.writing() if w in v["text"]), None)
arrived = lambda w: [e for e in beka.emails(full=True) if w in body(e)]
def sealed_at_beka(name, w): return [e for e in beka.emails("Re: " + name, full=True) if e["bodyStructure"]["type"] == "multipart/encrypted"]
@test("351")
def the_earlier_one_was_encrypted():
    d = posting.A; keys(d)
    for k, ((texts, how), line, at_once) in part(enumerate(itertools.product((([SHUT, "Did you see it"], "one"), ([LONG, SHUT, LONG, LONG, "Did you see them"], "the second of four")),
            ("on", .3, 1.5, "held", "cut", (1, 0), (2, 0), (3, .01)), (True, False)), 1)):
        name = f"Chain {k}"; w = f"chain{k}words"; fresh(d, name, texts); ok, t, before = answer(d, name, w, line)
        if not check(ok, f"{how}, line {line}: a letter opens"): d.a.shot(f"chain-{k}"); continue
        leak = []; first = (mine(d, w) or {}).get("encrypt")
        if at_once: d.tell("key ctrl+enter")
        end = time.time() + (11 if line in ("held", 1.5) else 5)
        while time.time() < end: leak = leak or on_its_disk(w); time.sleep(.1)
        d.a.shot(f"chain-{k}"); d.line.set("on"); time.sleep(3); v = mine(d, w)
        if v and not at_once: check(v["encrypt"], f"{how}, line {line}: Encrypt is on", v); d.tell("key ctrl+enter")
        elif v: d.tell("key ctrl+enter")  # it was not sent: once more, now that there is a line
        got = until(lambda: sealed_at_beka(name, w) or arrived(w), 40); leak = leak or on_its_disk(w)
        note(f"{how}, line {line}, {'Send at once' if at_once else 'Send later'}: {before} of {len(texts)} loaded before, Encrypt first {first}, still open after the wait {bool(v)}, arrived {[e['bodyStructure']['type'] for e in got or []]}")
        check(not leak and not arrived(w), f"{how}, line {line}: nothing of it in the clear", leak); check(got and len(sealed_at_beka(name, w)) == 1, f"{how}, line {line}: it goes, encrypted, once", (got, d.writing()))
@test("351")
def the_persons_own_choice():
    d = posting.A; keys(d); switch = ('click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "wait 200")
    for k, (secret, press, want) in enumerate(((False, "off", False), (False, "off and on", True), (False, "keep", True), (True, "off", False), (True, "off and on", True), (True, "keep", True))):
        name = f"Choice {k}"; w = f"choice{k}words"; fresh(d, name, [SHUT if secret else LONG, "Did you see it"]); ok, t, before = answer(d, name, w, "held"); d.tell("wait 300"); was = (mine(d, w) or {}).get("encrypt")
        [d.tell(c) for c in switch]; asked = d.tell('expect "Turn Encrypt off?" heading')[0]; d.a.shot(f"choice-{k}-asks")
        d.tell('click "Keep it encrypted" button' if press == "keep" else 'click "Turn it off" button') if asked else None; d.tell("wait 200")
        if press == "off and on": [d.tell(c) for c in (switch[3:] if d.tell('expect "Encrypt" switch')[0] else switch)]
        d.tell("key esc") if d.tell('expect "Encrypt" switch')[0] else None; now = (mine(d, w) or {}).get("encrypt"); took = time.time() - t; d.line.set("on"); time.sleep(6); v = mine(d, w); d.a.shot(f"choice-{k}")
        note(f"{'encrypted' if secret else 'ordinary'} before it, pressed {press}: Encrypt {was}, asked {asked}, then {now} after {took:.1f} s, once it is known {v and v['encrypt']}; {before} loaded before")
        check(was and asked, f"{name}: on by itself, and asked before it goes off", (was, asked)); check(v and v["encrypt"] == want == now, f"{name}: {press}: the person's choice stays", (now, v))
        if want and v:  # and what goes out is what was pressed
            d.tell("key ctrl+enter"); got = until(lambda: sealed_at_beka(name, w) or arrived(w), 30); check(got and got[0]["bodyStructure"]["type"] == "multipart/encrypted", f"{name}: {press}: it goes out encrypted", got and got[0]["bodyStructure"]["type"])
        posting.reset()
def on_by_itself(d, name, w, who="beka"):
    """An answer while the line is silent: Encrypt is on, and nobody has said so"""
    ok, _, _ = answer(d, name, w, "held"); d.tell("wait 1300"); return ok and (mine(d, w) or {}).get("encrypt")
@test("471")
def whatever_the_person_says():
    """Every press by which somebody says that it is to be encrypted, while Encrypt is on by itself only: after it nothing takes it off, whatever becomes known"""
    d = posting.A; keys(d); ask = ('click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "wait 250")
    for k, (press, steps) in enumerate((("Keep, by a click", ('click "Keep it encrypted" button',)), ("Keep, by Enter", ("key enter",)), ("Esc on the question", ("key esc",)), ("Keep, and closed and opened again", ('click "Keep it encrypted" button',)), ("Keep, and a restart", ('click "Keep it encrypted" button',)), ("Keep, and killed", ('click "Keep it encrypted" button',)))):
        name = f"Press {k}"; w = f"press{k}words"; fresh(d, name, [LONG, "Did you see it"])
        if not check(on_by_itself(d, name, w), f"{press}: Encrypt is on by itself"): posting.reset(); continue
        [d.tell(c) for c in ask]; check(d.tell('expect "Turn Encrypt off?" heading')[0], f"{press}: it asks"); [d.tell(c) for c in steps]; d.tell("wait 1500"); d.tell("key esc") if d.tell('expect "Encrypt" switch')[0] else None
        if "opened" in press: d.tell("key esc"); d.tell("wait 700"); d.line.set("on"); d.tell(f'click "Re: {name}" tab') if not d.tell('click "Letter" text')[0] else None
        if "restart" in press: d.quit(); d.line.set("on"); d.start()
        if "killed" in press: d.kill(); d.line.set("on"); d.start()
        d.line.set("on"); leak = []; end = time.time() + 9
        while time.time() < end: leak = leak or on_its_disk(w); time.sleep(.1)
        v = mine(d, w); d.a.shot(f"press-{k}"); note(f"{press}: once it is known Encrypt {v and v['encrypt']}, on the server {bool(leak)}"); check(v and v["encrypt"] and not leak, f"{press}: it stays on, and nothing of it is on the server", (v, leak))
        if v: d.tell(f'click "Re: {name}" tab') if not d.tell('click "Letter" text')[0] else None; d.tell("wait 200"); d.tell("key ctrl+enter"); got = until(lambda: sealed_at_beka(name, w) or arrived(w), 30); check(got and got[0]["bodyStructure"]["type"] == "multipart/encrypted", f"{press}: it goes out encrypted", got and got[0]["bodyStructure"]["type"])
        posting.reset()
@test("471")
def sent_and_taken_back():
    """Send with the mark "Encrypted" to be seen, taken back, and only then it becomes known that the earlier letter was ordinary; and the question left open meanwhile"""
    d = posting.A; keys(d)
    for k, how in enumerate(("sent and taken back", "the question is open")):
        name = f"Back {k}"; w = f"back{k}words"; fresh(d, name, [LONG, "Did you see it"])
        if not check(on_by_itself(d, name, w), f"{how}: Encrypt is on by itself"): posting.reset(); continue
        d.a.shot(f"back-{k}-0"); mark = d.tell('expect "Encrypted"')[0]
        if k: [d.tell(c) for c in ('click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "wait 250")]
        else:
            d.tell("key ctrl+enter"); t = time.time(); back = until(lambda: d.tell('click "Undo" button')[0], 14); note(f"Undo could be pressed {back} after {time.time() - t:.1f} s"); d.tell("wait 500")
        d.line.set("on"); leak = []; end = time.time() + 9
        while time.time() < end: leak = leak or on_its_disk(w); time.sleep(.1)
        v = mine(d, w); d.a.shot(f"back-{k}"); note(f"{how}: the mark was to be seen {mark}, once it is known Encrypt {v and v['encrypt']}, in the clear {bool(leak)}, arrived {[e['bodyStructure']['type'] for e in sealed_at_beka(name, w) or arrived(w)]}")
        check(not leak and not arrived(w) and (not v or v["encrypt"]), f"{how}: it stays on, nothing of it in the clear", (v, leak)); d.tell("key esc") if k else None; posting.reset()
@test("471")
def their_keys_are_taken():
    """The answer goes to somebody whose key came along with his letter and was never checked: "Use their keys" says that it is to be encrypted"""
    d = posting.A; keys(d); other = DIR + "/datohome"; os.makedirs(other, exist_ok=True)
    env = {**os.environ, "HOME": other, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": other + "/config", "XDG_DATA_HOME": other + "/data", "XDG_CACHE_HOME": other + "/cache", "XDG_RUNTIME_DIR": other}
    run = lambda *a: subprocess.run([DIR + "/tool", *a], env=env, capture_output=True, check=True).stdout.decode(); run("generate", "Dato Test", "dato@example.org", ""); field = run("field", "dato@example.org").strip(); note("the field: " + field[:70])
    posting.reset(); d.quit(); lay_down(f"From: Dato Test <dato@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: Taken\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime(time.time() - 90 * 86400))}\r\nMessage-ID: <taken0@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\n{LONG}\r\n".encode())
    auto = field if field.lower().startswith("autocrypt:") else "Autocrypt: " + field
    raw = f"From: Dato Test <dato@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: Re: Taken\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <taken1@example.org>\r\nIn-Reply-To: <taken0@example.org>\r\nReferences: <taken0@example.org>\r\n{auto}\r\nMIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\nDid you see it\r\n".encode()
    deliver("ana", "Re: Taken", raw=raw, mail_from="dato@example.org"); d.start(); until(lambda: len(d.a.emails("Taken")) == 2, 30); time.sleep(1); d.do("cmd go-inbox", "wait 300")
    row = next((r for r in ("Dato Test, Re: Taken", "Dato Test, Taken", "Dato, Taken") if d.tell(f'expect "{r}" listitem')[0]), None); d.tell(f'click "{row}" listitem'); d.tell("wait 1500"); d.tell("key esc"); d.line.set("held")
    d.tell(f'rclick "{row}" listitem'); d.tell("wait 150"); d.tell('click "Reply" menuitem'); until(d.writing, 20); d.tell('click "Letter" text'); d.tell("type takenwords"); d.tell("wait 1500"); a = mine(d, "takenwords"); d.a.shot("taken-0")
    pressed = d.tell('click "Use their keys"')[0]; d.tell("wait 500"); d.a.shot("taken-1"); d.line.set("on"); time.sleep(9); v = mine(d, "takenwords"); d.a.shot("taken-2")
    note(f"Encrypt before {a and a['encrypt']}, 'Use their keys' could be pressed {pressed}, once it is known {v and v['encrypt']}, loaded {[(e['subject'], e['body']) for e in d.a.emails('Taken')]}"); check(a and a["encrypt"] and pressed, "the case was met", (a, pressed)); check(v and v["encrypt"], "their keys taken: it stays on", v)
@test("351")
def a_long_ordinary_conversation():
    d = posting.A; keys(d)
    for k, (n, line) in enumerate(((2, "on"), (40, "on"), (40, .1), (120, "on"))):
        name = f"Long {k}"; w = f"long{k}words"; fresh(d, name, [f"{LONG} {i}" for i in range(n)]); ok, t, before = answer(d, name, w, line); first = mine(d, w); d.tell("key ctrl+enter"); left = until(lambda: not mine(d, w), 30, .02); t1 = time.time() - t
        got = until(lambda: arrived(w), 40, .05); note(f"{n} letters, line {line}: {before} loaded before, Encrypt first {first and first['encrypt']}; from opening to the outbox {t1:.1f} s, to beka {time.time() - t:.1f} s"); d.a.shot(f"long-{k}")
        check(got and got[0]["bodyStructure"]["type"] != "multipart/encrypted", f"{n} letters: an ordinary answer", got and got[0]["bodyStructure"]["type"]); check(left and t1 < (3 if line == "on" else 9), f"{n} letters, line {line}: not held up", t1); d.line.set("on")
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers" or not names or any(n in t[0].__name__ for n in names)]
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
