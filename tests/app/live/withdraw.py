"""Encrypt is switched on in a letter whose draft the server has already: the draft has to go from there at
once, no key brings it back, and nothing of the letter goes there in the open afterwards, whatever the line
was doing just then. Seen from the server. Started by tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs both accounts in

SECRET = "the vault opens at nine"
def with_words(words=SECRET):
    """Every letter of ana's, in any mailbox, that shows the words."""
    out = []
    for e in ana.emails(full=True):
        if words in " ".join(v.get("value", "") for v in e["bodyValues"].values()):
            out.append((e["id"], e["subject"], sorted(e["mailboxIds"])))
    return out
def on_its_disk(words):
    """Whether the words were ever handed to the server: what it stores, its journal and the copy of a deleted letter included."""
    found = []
    for d, _, names in os.walk(os.environ["DIR"] + "/data"):
        for n in names:
            with open(os.path.join(d, n), "rb") as f:
                if words.encode() in f.read(): found.append(n)
    return found
def write(subject, text=SECRET):
    app[0].do("cmd compose", "wait 300", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {text}")
def encrypt():
    app[0].do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch')
def make_keys(*people):
    """OpenPGP keys in the home of the program, made by tests/pgp/tool.c as tests/app/seal.sh does it."""
    tool, home = DIR + "/tool", app[0].home
    app[0].quit()
    subprocess.run(f"gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o {tool} tests/pgp/tool.c src/pim/pgp*.c src/pim/smime*.c src/pim/mime*.c src/mail/plain.c src/mail/parts.c src/pim/charset.c src/draw/image*.c src/draw/inflate.c "
                   "src/base/base.c src/base/loop.c src/sys/*.c src/crypto/*.c -lm -lpthread", shell=True, check=True, cwd=TOP)
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config",
           "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    for who in people:
        subprocess.run([tool, "generate", who.capitalize() + " Test", f"{who}@example.org", ""], env=env, check=True, stdout=subprocess.DEVNULL)
    app[0] = App("one")
    until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
def stays_away(seconds, what):
    """Not there now, and not there at any time in the seconds after."""
    end, seen = time.time() + seconds, []
    while time.time() < end and not seen:
        seen = with_words()
        time.sleep(0.1)
    return check(not seen, what, seen)
def clean():
    app[0].tell("key esc")
    for _ in range(3):
        if app[0].tell("check writing 0")[0]: break
        app[0].tell('click "Throw away" button')
    ana.ask("Email/set", destroy=[e[0] for e in with_words()])
    time.sleep(1)
def freeze(on):
    os.kill(int(open(os.environ["DIR"] + "/pid").read()), signal.SIGSTOP if on else signal.SIGCONT)

@test("another sender")
def from_the_other_account():
    """The draft is on ana's server; the letter becomes one of beka's. Ids are small numbers there: the same one can
    be a letter in both mailboxes."""
    for i in range(6): deliver("beka", f"Beka keeps {i}")
    becomes(lambda: len([e for e in beka.emails() if e["subject"].startswith("Beka keeps")]) == 6, "beka has six letters")
    app[0].do("wait 1000")
    write("Moves")
    d = until(lambda: with_words(), 12)
    if not check(d, "the open draft is on ana's server"): return
    twin = [e["subject"] for e in beka.emails() if e["id"] == d[0][0]]
    note(f"its id is {d[0][0]}; in beka's mailbox that is {twin}")
    before = sorted(e["id"] for e in beka.emails())
    app[0].do('click "From" button', "wait 200")
    app[0].shot("sender")
    app[0].do('click "beka@example.org" option', "wait 300", 'click "Letter" text', "key ctrl+end", "type , and more", "wait 3500")
    app[0].shot("sender-after")
    lost = [i for i in before if i not in [e["id"] for e in beka.emails()]]
    check(not lost, "no letter of beka's is gone", (lost, twin))
    check([e for e in beka.emails(subject="Moves")], "the draft is among beka's now")
    check(not with_words(), "and no longer among ana's", with_words())
    encrypt()
    time.sleep(3)
    check(not with_words() and not beka.emails(subject="Moves"), "Encrypt takes it from both", (with_words(), beka.emails(subject="Moves")))
    clean()

@test("at rest")
def saved_then_encrypted():
    write("Rest")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    check(on_its_disk(SECRET), "and can be found in what the server stores: the measure of a later test")
    encrypt()
    t = time.time()
    becomes(lambda: not with_words(), "it goes from the server", 6)
    note(f"gone after {time.time() - t:.2f} s")
    stays_away(2, "and stays away")
    app[0].shot("withdraw-on")
    app[0].do("key esc", "wait 200", 'click "Letter" text', "key ctrl+z", "wait 100", "key ctrl+z")
    stays_away(3, "Ctrl+Z in the letter does not bring it back")
    app[0].do("key esc", "wait 400")
    app[0].tell("cmd undo")
    app[0].do("key ctrl+z", "wait 300", "key ctrl+z")
    stays_away(14, "nor does Ctrl+Z outside of it, for longer than an undo lasts")
    check(not app[0].email("Rest", "ana"), "the program does not show it among the drafts", app[0].email("Rest", "ana"))
    clean()

@test("on its way")
def while_the_newer_one_is_on_its_way():
    write("Way")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    time.sleep(1)
    freeze(True)
    try:
        app[0].do("type , and closes at ten", "wait 2600")  # the newer version has been handed to the line
        encrypt()
        app[0].do("wait 300")
    finally:
        freeze(False)
    until(lambda: app[0].pending() == 0, 15)
    time.sleep(2)
    stays_away(4, "neither version is left on the server")
    clean()

@test("no line")
def without_a_connection():
    write("Line")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    time.sleep(1)
    kit.server("stop")
    app[0].do("wait 1500", "type , and closes at ten", "wait 3000")
    encrypt()
    app[0].do("wait 500")
    kit.server("start")
    until(lambda: app[0].pending() == 0, 60)
    time.sleep(2)
    stays_away(4, "neither version is left on the server")
    clean()

@test("never there")
def begun_without_a_connection():
    app[0].do("wait 500")
    kit.server("stop")
    app[0].do("wait 1500")
    words = "a violet umbrella behind the door"
    write("Never", words)
    app[0].do("wait 3000")
    encrypt()
    app[0].do("wait 500")
    kit.server("start")
    until(lambda: app[0].pending() == 0, 60)
    time.sleep(2)
    check(not with_words(words), "the letter is not on the server", with_words(words))
    check(not on_its_disk(words), "and it was never handed to it, not even for a moment", on_its_disk(words))
    clean()

@test("sealed")
def sealed_and_sent():
    """With keys for both: what lies on the server on the way, after taking it back, and at the end."""
    words = "the lantern is under the third stair"
    make_keys("ana", "beka")
    a = app[0]
    a.do("key esc", "wait 300")
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", "wait 100", 'click "Subject"', "type Sealed", 'click "Letter" text', f"type {words}")
    a.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200", 'expect "Encrypted"')
    a.shot("sealed-before")
    until(lambda: not with_words(words), 5)
    before = len(ana.emails())
    a.do('click "Send" button', "check writing 0", "wait 600")
    a.do('click "Undo"', "wait 300", "check writing 1", 'expect "Encrypted"', "wait 5000")
    check(not with_words(words), "taken back, it does not lie on the server", with_words(words))
    check(len(ana.emails()) == before, "nothing of it does", [e["subject"] for e in ana.emails()])
    a.do('click "Send" button', "check writing 0")
    e = until(lambda: beka.email("Sealed", full=True), 15)
    if check(e, "it arrives"):
        for s in (ana, beka):
            raw = s.source("Sealed")
            check(b"multipart/encrypted" in raw and b"BEGIN PGP MESSAGE" in raw and words.encode() not in raw, f"sealed in the mailbox of {s.user}", raw[:300])
    same(lambda: ana.where("Sealed"), ["sent"], "in ana's sent mail")

@test("killed")
def encrypted_after_a_kill():
    """Each version of a draft has its files under names of its own, and with the version they go. The copy on this computer may say those of the version before (1005).
    The picture that is quoted and the file that is passed on come home all the same, also where their bytes lie nowhere but on the server"""
    import shutil
    from email.message import EmailMessage
    png, tide = open(f"{TOP}/tests/media/n2-8.png", "rb").read(), os.urandom(30000)
    m = EmailMessage(); m["From"], m["To"], m["Subject"], m["Message-ID"] = "Outside <outside@example.net>", "ana@example.org", "Quoted", "<quoted@example.net>"
    m.set_content("quoted words"); m.add_alternative('<p>quoted <b>words</b></p><p><img src="cid:one@x" width=20></p>', subtype="html")
    m.get_payload()[1].add_related(png, "image", "png", cid="<one@x>", filename="one.png"); m.add_attachment(tide, maintype="application", subtype="octet-stream", filename="tide.bin")
    deliver("ana", "Quoted", raw=m.as_bytes(policy=m.policy.clone(linesep="\r\n")))
    make_keys("ana", "beka")
    for how, kept in (("reply", True), ("reply", False), ("forward", True), ("forward", False)):
        a = app[0]; until(lambda: a.email("Quoted", "ana"), 15); subject = f"Named {how} {kept}"; files = 1 if how == "reply" else 2
        a.do("key esc", "cmd go-inbox", "wait 300", 'click "Outside, Quoted" listitem', "wait 900", f"cmd {how}", "wait 600")
        if how == "reply": a.do('click "To" text', "key backspace", "key backspace")
        a.do("type beka@example.org", "key enter")
        a.do('click "Subject"', "key ctrl+a", f"type {subject}")
        for i in range(3): # each time a version is saved, and the one before it goes
            a.do('click "Letter" text', "key ctrl+home", f"type turn{i} ", "wait 3000"); a.quiet()
        was = a.json("writing")
        there = until(lambda: next((e for e in ana.emails(subject, full=True) if "$draft" in e["keywords"]), None), 10)
        note(f"{subject}: here {was and was[-1]['each']}, there {there and [(x['name'], x['blobId']) for x in there['attachments']]}")
        a.kill()
        if not kept: shutil.rmtree(a.home + "/cache", ignore_errors=True)
        app[0] = a = App("one"); until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 20)
        if a.tell(f'expect "{subject}" tab')[0]: a.do(f'click "{subject}" tab', "wait 500")
        if not check(until(lambda: a.json("writing"), 6), f"{subject}: it lies open again"): continue
        note(f"{subject}: after the kill {a.json('writing')[-1]['each']}")
        a.do('click "More" button', "wait 200", 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 4000"); a.shot(f"withdraw-killed-{how}-{kept}")
        w = a.json("writing")[-1]
        check(w["encrypt"] and len(w["each"]) == files and all("error -" in f and "data 0" not in f for f in w["each"]), f"{subject}: Encrypt is on, and every file is here", (w["encrypt"], w["each"]))
        until(lambda: a.pending() == 0, 10)
        a.do("key ctrl+enter"); sent = until(lambda: not a.json("writing"), 10)
        if not check(sent, f"{subject}: it goes", a.tell("sheet")[1][-900:]): a.shot(f"withdraw-killed-stays-{how}-{kept}"); a.do("key esc", "wait 300"); clean(); continue
        check(until(lambda: beka.email(subject), 20) and b"multipart/encrypted" in beka.source(subject), f"{subject}: it arrives, encrypted")

@test("signed")
def signed_after_a_kill():
    """A signed letter is built here, so its files are fetched as soon as it lies open again after a sudden end: at a time when it is not known yet what it was saved as, and the
    names in the copy on this computer are those of a version that is gone (as_it_stands.py seed 6202)"""
    import shutil
    from email.message import EmailMessage
    m = EmailMessage(); m["From"], m["To"], m["Subject"], m["Message-ID"] = "Outside <outside@example.net>", "ana@example.org", "Pictured", "<pictured@example.net>"
    m.set_content("quoted words"); m.add_alternative('<p>quoted <b>words</b></p><p><img src="cid:one@x" width=20></p>', subtype="html")
    m.get_payload()[1].add_related(open(f"{TOP}/tests/media/n2-8.png", "rb").read(), "image", "png", cid="<one@x>", filename="one.png")
    deliver("ana", "Pictured", raw=m.as_bytes(policy=m.policy.clone(linesep="\r\n")))
    make_keys("ana", "beka")
    for turn in range(4):
        a = app[0]; until(lambda: a.email("Pictured", "ana"), 15); subject = f"Signed {turn}"
        a.do("key esc", "cmd go-inbox", "wait 300", 'click "Outside, Pictured" listitem', "wait 900", "cmd reply", "wait 600", 'click "To" text', "key backspace", "key backspace", "type beka@example.org", "key enter")
        a.do('click "Subject"', "key ctrl+a", f"type {subject}", 'click "More" button', "wait 200", 'click "Sign and encrypt" menuitem', "wait 200", 'click "Sign" switch', "key esc")
        for i in range(3): a.do('click "Letter" text', "key ctrl+home", f"type turn{i} ", "wait 3000"); a.quiet()
        a.kill(); shutil.rmtree(a.home + "/cache", ignore_errors=True)
        app[0] = a = App("one")
        if not check(until(lambda: a.json("writing"), 10), f"{subject}: it lies open again"): continue
        seen = []
        def here():
            seen.append(a.json("writing")[-1]["each"]); return all("data 0" not in f for f in seen[-1])
        until(here, 20)
        check(here() and not any("error -" not in f for each in seen for f in each), f"{subject}: its picture comes, and nothing else is said meanwhile", seen[-1])
        if a.tell(f'expect "{subject}" tab')[0]: a.do(f'click "{subject}" tab', "wait 500")
        a.do("key ctrl+enter"); check(until(lambda: not a.json("writing"), 15), f"{subject}: it goes", a.tell("sheet")[1][-600:])
        check(until(lambda: beka.email(subject), 20) and b"multipart/signed" in beka.source(subject), f"{subject}: it arrives, signed")

@test("twins")
def two_of_one_name():
    """Two files of one name and one size with other bytes, in a letter that is passed on; after a kill, where the copy here knows both by names that are gone: each comes home
    as itself, in its place, and so they arrive"""
    import email, email.policy, shutil
    from email.message import EmailMessage
    from ways_out import tool
    one, two = os.urandom(3000), os.urandom(3000)
    m = EmailMessage(); m["From"], m["To"], m["Subject"], m["Message-ID"] = "Outside <outside@example.net>", "ana@example.org", "Twins", "<twins@example.net>"
    m.set_content("twin words"); m.add_alternative("<p>twin words</p>", subtype="html")
    for b in (one, two): m.add_attachment(b, maintype="application", subtype="octet-stream", filename="same.bin")
    deliver("ana", "Twins", raw=m.as_bytes(policy=m.policy.clone(linesep="\r\n")))
    make_keys("ana", "beka")
    def out_with_the_first(a, subject):
        names = lambda: [re.search(r"blob (\S+)", f)[1] for f in a.json("writing")[-1]["each"]]
        was = names(); x, y, w, h = map(float, a.tell("where same.bin file")[1].split()) # the last one; the first stands beside it, on the left, 8 apart, and its button 16 from its edge. Not by the name of the button: with Encrypt on another one is called so
        a.tell(f"click {int(x - 24)} {int(y + h / 2)}")
        return was, names
    encrypt_now = ('click "More" button', "wait 100", 'click "Sign and encrypt" menuitem', "wait 100", 'click "Encrypt" switch')
    # out: the first of them is taken out before, and that is saved; or Encrypt comes at once after it, while the server has both of them still, and then the end
    for kept in (True, False):
        for out in ("none", "before", "at once", "at once, kept"):
            a = app[0]; until(lambda: a.email("Twins", "ana"), 15); subject = f"Same {kept} {out}"; want = [one, two] if out == "none" else [two]
            a.do("key esc", "cmd go-inbox", "wait 300", 'click "Outside, Twins" listitem', "wait 900", "cmd forward", "wait 600", "type beka@example.org", "key enter")
            a.do('click "Subject"', "key ctrl+a", f"type {subject}")
            if out == "before": a.do("wait 2500"); was, names = out_with_the_first(a, subject); a.do("wait 300"); check(names() == was[1:], f"{subject}: the first one is out", (was, names()))
            for i in range(3): a.do('click "Letter" text', "key ctrl+home", f"type turn{i} ", "wait 3000"); a.quiet()
            d = until(lambda: next((e for e in ana.emails(subject, full=True) if "$draft" in e["keywords"]), None), 10)
            there = [ana.blob(x["blobId"]) for x in d["attachments"]]; check(there == ([one, two] if out.startswith("at once") else want), f"{subject}: the draft on the server has them", [(g == one, g == two) for g in there])
            if out.startswith("at once"):
                was, names = out_with_the_first(a, subject); a.do(*encrypt_now); w = a.json("writing")[-1]
                check(len(w["each"]) == 1 and w["encrypt"], f"{subject}: the first one is out, and Encrypt is on", w)
                if "kept" in out: until(lambda: a.tell('expect "Saved on this computer"')[0], 15); a.do("wait 300")
            a.kill()
            if not kept: shutil.rmtree(a.home + "/cache", ignore_errors=True)
            app[0] = a = App("one"); until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 20)
            if a.tell(f'expect "{subject}" tab')[0]: a.do(f'click "{subject}" tab', "wait 500")
            if not check(until(lambda: a.json("writing"), 6), f"{subject}: it lies open again"): continue
            w = a.json("writing")[-1]
            if out.startswith("at once"): # nothing is put right here: what was chosen has to be there.
                check(w["encrypt"], f"{subject}: Encrypt is on after the end", w)
                check(len(w["each"]) == 1, f"{subject}: and the first one is out, however quickly the end came", w["each"])
            else: a.do('click "More" button', "wait 200", 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc")
            here = lambda: a.json("writing")[-1]["each"]
            check(until(lambda: len(here()) == len(want) and all("error -" in f and "data 3000" in f for f in here()), 20), f"{subject}: every file is here", here())
            a.do("wait 300", "key ctrl+enter"); check(until(lambda: not a.json("writing"), 15), f"{subject}: it goes", a.tell("sheet")[1][-600:])
            if not check(until(lambda: beka.email(subject), 20), f"{subject}: it arrives"): continue
            path = f"{DIR}/twins.eml"; open(path, "wb").write(beka.source(subject))
            inner = email.message_from_bytes(tool("open", path), policy=email.policy.default)
            got = [p.get_payload(decode=True) for p in inner.walk() if p.get_filename() == "same.bin"]
            check(got == want, f"{subject}: to the byte, each in its place", [(len(g), g == one, g == two) for g in got])
            until(lambda: a.pending() == 0, 10); check(not [e for e in ana.emails(subject) if "$draft" in e["keywords"]], f"{subject}: nothing open is left on the server")

@test("alike")
def one_in_the_text_one_attached():
    """A picture in the text and an attached one, of one name, type and size, and an empty file beside them: each save gives all of them new names, and after that, Encrypt and a
    kill each is itself and in its place. Encrypted and in the open"""
    import email, email.policy, shutil, struct, zlib
    from email.message import EmailMessage
    from ways_out import tool
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    png = lambda red: b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 24, 24, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress((b"\0" + bytes([red, 90, 40]) * 24) * 24, 0)) + chunk(b"IEND", b"")
    text, beside = png(200), png(60)  # they differ in what one sees: what stands behind the end of a picture goes, for it may say where it was taken
    assert len(text) == len(beside) and text != beside
    m = EmailMessage(); m["From"], m["To"], m["Subject"], m["Message-ID"] = "Outside <outside@example.net>", "ana@example.org", "Alike", "<alike@example.net>"
    m.set_content("alike words"); m.add_alternative('<p>alike <b>words</b></p><p><img src="cid:one@x" width=20></p>', subtype="html")
    m.get_payload()[1].add_related(text, "image", "png", cid="<one@x>", filename="image.png")
    m.add_attachment(beside, maintype="image", subtype="png", filename="image.png"); m.add_attachment(b"", maintype="application", subtype="octet-stream", filename="empty.bin")
    deliver("ana", "Alike", raw=m.as_bytes(policy=m.policy.clone(linesep="\r\n")))
    make_keys("ana", "beka")
    for secret in (False, True):
        a = app[0]; until(lambda: a.email("Alike", "ana"), 15); subject = f"Alike {secret}"
        a.do("key esc", "cmd go-inbox", "wait 300", 'click "Outside, Alike" listitem', "wait 900", "cmd forward", "wait 600", "type beka@example.org", "key enter", 'click "Subject"', "key ctrl+a", f"type {subject}")
        for i in range(3):
            a.do('click "Letter" text', "key ctrl+home", f"type turn{i} ", "wait 3000"); a.quiet()
            d = until(lambda: next((e for e in ana.emails(subject, full=True) if "$draft" in e["keywords"] and f"turn{i}" in " ".join(v["value"] for v in e["bodyValues"].values())), None), 10)
            is_ = {ana.blob(x["blobId"]): x["disposition"] for x in d["attachments"]} if d else {}
            check(is_ == {text: "inline", beside: "attachment", b"": "attachment"}, f"{subject}: saved {i + 1} times, each is itself", [(len(k), k == text, k == beside, v) for k, v in is_.items()])
        if secret: a.do('click "More" button', "wait 100", 'click "Sign and encrypt" menuitem', "wait 100", 'click "Encrypt" switch')
        a.kill(); shutil.rmtree(a.home + "/cache", ignore_errors=True)
        app[0] = a = App("one"); until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 20)
        if not check(until(lambda: a.json("writing"), 10), f"{subject}: it lies open again"): continue
        if a.tell(f'expect "{subject}" tab')[0]: a.do(f'click "{subject}" tab', "wait 500")
        here = lambda: a.json("writing")[-1]["each"]
        if secret: check(until(lambda: len(here()) == 3 and all("error -" in f and "progress 1" in f for f in here()), 20), f"{subject}: every file is here", here())
        a.do("wait 300", "key ctrl+enter"); check(until(lambda: not a.json("writing"), 15), f"{subject}: it goes", a.tell("sheet")[1][-600:])
        if not check(until(lambda: beka.email(subject), 20), f"{subject}: it arrives"): continue
        path = f"{DIR}/alike.eml"; open(path, "wb").write(beka.source(subject))
        inner = email.message_from_bytes(tool("open", path) if secret else beka.source(subject), policy=email.policy.default)
        got = sorted((p.get_content_disposition(), p.get_filename(), p.get_payload(decode=True)) for p in inner.walk() if p.get_filename())
        check(got == sorted([("inline", "image.png", text), ("attachment", "image.png", beside), ("attachment", "empty.bin", b"")]), f"{subject}: to the byte, each in its place", [(d, n, len(b), b[-11:]) for d, n, b in got])
        until(lambda: a.pending() == 0, 10); check(not [e for e in ana.emails(subject) if "$draft" in e["keywords"]], f"{subject}: nothing open is left on the server")

@test("exchanged")
def another_file_at_its_path():
    """A file is attached and saved with the draft; then another one of the same length is written to its path. Encrypt or Sign, and Send: what was attached arrives, once after a kill as well"""
    import email, email.policy
    from ways_out import tool
    make_keys("ana", "beka"); path = f"{DIR}/tide.bin"
    for how in ("Encrypt", "Sign", "Encrypt killed"):
        a = app[0]; subject = f"Exchanged {how}"; was, other = os.urandom(3000), os.urandom(3000)
        with open(path, "wb") as f: f.write(was)
        a.do("key esc", "cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', "type words", f'drop "Letter" text {path}', "wait 1500"); a.quiet()
        check(until(lambda: [ana.blob(x["blobId"]) for e in ana.emails(subject, full=True) for x in e["attachments"]] == [was], 15), f"{subject}: the draft on the server has it")
        with open(path, "wb") as f: f.write(other)
        a.do('click "More" button', "wait 100", 'click "Sign and encrypt" menuitem', "wait 100", f'click "{how.split()[0]}" switch', "wait 300", "key esc")
        if "killed" in how:
            until(lambda: not [e for e in ana.emails(subject) if "$draft" in e["keywords"]], 15); a.kill()
            app[0] = a = App("one"); until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 20); until(lambda: a.json("writing"), 10)
            if a.tell(f'expect "{subject}" tab')[0]: a.do(f'click "{subject}" tab', "wait 500")
        a.do('click "Letter" text', "wait 300", "key ctrl+enter"); check(until(lambda: not a.json("writing"), 20), f"{subject}: it goes", a.tell("sheet")[1][-500:])
        if not check(until(lambda: beka.email(subject), 20), f"{subject}: it arrives"): continue
        out = f"{DIR}/exchanged.eml"; open(out, "wb").write(beka.source(subject))
        inner = email.message_from_bytes(beka.source(subject) if how == "Sign" else tool("open", out), policy=email.policy.default)
        got = [p.get_payload(decode=True) for p in inner.walk() if p.get_filename() == "tide.bin"]
        check(got == [was], f"{subject}: what was attached", [g == other for g in got])
        check(until(lambda: not [e for e in ana.emails(subject) if "$draft" in e["keywords"]], 15), f"{subject}: nothing open is left on the server")

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
