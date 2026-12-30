"""351: what is typed into a notification never leaves in the clear when something encrypted is answered. The program itself, a mock of the
notifications and a real server; an answer is given even where none is offered, as an old notification or another desktop could do it.
  RUN=audit/note_sealed.py tests/app/closing.sh       FOSTA=another program: the old behaviour"""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
sys.argv = [sys.argv[0], "a_home"]
src = open(here + "/../closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(os.path.dirname(here) + "/closing.py")), "closing.py", "exec"))
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
home = f"{DIR}/base"
def tool(*args, stdin=b""):
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config", "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    r = subprocess.run([DIR + "/tool", *args], input=stdin, env=env, capture_output=True)
    if r.returncode: raise RuntimeError(f"tool {args}: {r.stderr[-300:]}")
    return r.stdout
n = [0]
def head(subject, frm="Beka Test <beka@example.org>", more=""):
    n[0] += 1
    return f"From: {frm}\r\nTo: Ana Test <ana@example.org>\r\nSubject: {subject}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <note{n[0]}@example.org>\r\nMIME-Version: 1.0\r\n{more}"
TEXT = "Content-Type: text/plain; charset=utf-8\r\n\r\n"
def with_file(subject, name, frm="Beka Test <beka@example.org>", kind="application/octet-stream", data="abcdef"):
    return (head(subject, frm) + f"Content-Type: multipart/mixed; boundary=f\r\n\r\n--f\r\n{TEXT}The plan is in the file\r\n--f\r\nContent-Type: {kind}\r\nContent-Disposition: attachment; filename=\"{name}\"\r\n\r\n{data}\r\n--f--\r\n").encode()
def on_disk(words):
    out = []
    for d, _, files in os.walk(os.environ["DIR"] + "/data"):
        for f in files:
            with open(os.path.join(d, f), "rb") as h:
                if words.encode() in h.read(): out.append(f)
    return out
SEEN = ["amber", "bronze", "copper", "denim", "ebony", "fawn", "garnet", "hazel", "indigo", "jade", "khaki"]
def keys():
    if os.path.exists(DIR + "/tool"): return
    subprocess.run(f"gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o {DIR}/tool tests/pgp/tool.c src/pim/pgp*.c src/pim/smime*.c src/pim/mime*.c src/mail/plain.c src/mail/parts.c src/pim/charset.c src/draw/image*.c src/draw/inflate.c src/base/base.c src/base/loop.c src/sys/*.c src/crypto/*.c "
                   "-lm -lpthread", shell=True, check=True, cwd=TOP)
    for who in ("ana", "beka"): tool("generate", who.capitalize() + " Test", f"{who}@example.org", "")
os.makedirs(os.environ["SHOTS"], exist_ok=True)
@test("351")
def answered_in_the_notification():
    keys()
    s = Screen("notes"); d = s.d
    out = "Outside <outside@example.net>"
    seal = lambda subject, more="": tool("letter", "pgp", "se", "beka@example.org", "", "ana@example.org", stdin=(head(subject, more=more) + TEXT + "Inside of it\r\n").encode())
    inner = seal("Inner one").decode()
    chain = seal("Chain"); its = f"<note{n[0]}@example.org>"
    kinds = [ # subject, raw, secret, somebody with a key
        ("Plain one", (head("Plain one") + TEXT + "Nothing special\r\n").encode(), False, True),
        ("Sealed one", seal("Sealed one"), True, True),
        ("File gpg", with_file("File gpg", "plan.pdf.gpg"), True, True),
        ("File asc", with_file("File asc", "plan.pdf.asc"), True, True),
        ("File p7m", with_file("File p7m", "plan.p7m"), True, True),
        ("Stranger file", with_file("Stranger file", "plan.pdf.gpg", out), True, False),
        ("Chain", chain, True, True),
        ("Re: Chain", (head("Re: Chain", more=f"In-Reply-To: {its}\r\nReferences: {its}\r\n") + TEXT + "I forgot one thing\r\n").encode(), True, True),
        ("Attached whole", with_file("Attached whole", "old letter.eml", kind="message/rfc822", data=inner), True, True),
    ]
    try:
        d.ask("start_notes()")
        time.sleep(1); d.close_window(); time.sleep(1.5)
        for i, (subject, raw, secret, key) in enumerate(kinds):
            words = f"{SEEN[i]} teapot answers"
            had = int(d.ask("len(notes.got)"))
            deliver("ana", subject, raw=raw, mail_from="beka@example.org" if key else "outside@example.net")
            if not check(until(lambda: int(d.ask("len(notes.got)")) > had, 15), f"{subject}: a notification comes"): continue
            actions = eval(d.ask("notes.got[-1]['actions'][::2]")); said = d.ask("notes.got[-1]['body']")
            offered = any("reply" in a for a in actions)
            check(offered != secret, f"{subject}: an answer is {'not ' if secret else ''}offered", actions)
            check("Inside" not in said, f"{subject}: no words from inside", said)
            d.ask(f"notes.NotificationReplied(notes.got[-1]['id'], '{words}')")
            time.sleep(1.5)
            if secret: opened = until(lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()), 8)
            else: opened = False; time.sleep(3)
            enc = bool(d.windows()) and any(x[1] == "Encrypted" for x in d.nodes())
            notes_ = [x[1] for x in d.nodes() if "encrypt" in x[1].lower()] if d.windows() else []
            os.makedirs(os.environ["SHOTS"], exist_ok=True); d.shot(os.environ["SHOTS"] + "/note-" + subject.replace(" ", "-").replace(":", "") + ".png")
            time.sleep(12)  # longer than the time in which it can be taken back
            sent = [e["subject"] for e in (beka if key else ana).emails(full=True) if words in body(e) and "draft" not in e["keywords"] and "$draft" not in e["keywords"]]
            leak = on_disk(words)
            if secret:
                check(not sent, f"{subject}: not sent in the clear", sent)
                check(opened, f"{subject}: the words stand in an open letter")
                if key: check(enc and not leak, f"{subject}: to be encrypted, and nothing of it on the server", (enc, leak))
                else: check(any("unencrypted" in x for x in notes_), f"{subject}: it says that it goes out unencrypted", notes_)
            else: check(sent, f"{subject}: sent, as ever")
            if d.windows():
                for _ in range(3):
                    if not d.find("Throw away", "button"): break
                    d.press("Throw away", "button"); time.sleep(.6)
                d.close_window(); time.sleep(1)
    finally: s.end()
@test("351")
def answered_while_the_letter_cannot_be_loaded():
    """The files of a letter come with its words, a step after what the notification shows. The line breaks between the two: what is typed
    must not go out in the clear only because nobody knows yet that an encrypted file is in it"""
    keys()
    import desks
    wrap = DIR + "/fosta"
    tried = 0
    for say in (2, 3, 4, 1, 5):  # after which of its questions the line breaks: the one for the words of the letter is looked for
        line = desks.Line(f"note{say}")
        with open(wrap, "w") as f: f.write(f'#!/bin/sh\nexec unshare -n --kill-child {sys.executable} -B {here}/../live/desks.py inside {line.path} {os.environ["FOSTA"]} "$@"\n')
        os.chmod(wrap, 0o755)
        subject, words = f"Broken line {say}", f"scarlet teapot {SEEN[say]} answers"
        real = os.environ["FOSTA"]; os.environ["FOSTA"] = wrap
        try: s = Screen(f"broken{say}")
        finally: os.environ["FOSTA"] = real
        d = s.d
        try:
            d.ask("start_notes()"); time.sleep(3); d.close_window(); time.sleep(1.5)
            line.how = (say, 0)
            deliver("ana", subject, raw=with_file(subject, "plan.pdf.gpg"), mail_from="beka@example.org")
            if not until(lambda: int(d.ask("len(notes.got)")) > 0, 6): note(f"line broken after question {say}: no notification"); continue
            offered = d.ask("notes.got[-1]['actions'][::2]")
            d.ask(f"notes.NotificationReplied(notes.got[-1]['id'], '{words}')")
            opened = until(lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()), 12)
            d.windows() and d.shot(os.environ["SHOTS"] + f"/note-broken-{say}.png")
            enc = bool(d.windows()) and any(x[1] == "Encrypted" for x in d.nodes())
            how, line.how = line.how, "on"
            sent = until(lambda: [e["subject"] for e in beka.emails(full=True) if words in body(e)], 45 if not opened else 14)
            note(f"line broken after question {say} ({how}): offered {offered}, opened {bool(opened)}, Encrypted {enc}, arrived in the clear {sent}, words on the server {on_disk(words)}")
            check(not sent, f"question {say}: not sent in the clear", sent)
            tried += 1
        finally: s.end(); line.set("cut")
    check(tried, "the case was met")
@test("437")
def answered_out_of_a_shared_inbox():
    """beka shares her inbox with ana, and the letter comes in there: an answer from the notification is ana's own, and of an encrypted letter nothing lies in the open, with neither of them"""
    keys(); tool("generate", "Dato Test", "dato@example.org", "")
    dato, who, frm = Server("dato"), "dato@example.org", "Dato Test <dato@example.org>"
    inbox = next(b for b in beka.boxes() if b["role"] == "inbox")
    r = beka.ask("Mailbox/set", update={inbox["id"]: {"shareWith": {ana.id: {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords")}}}})
    if not check(inbox["id"] in (r.get("updated") or {}), "beka shares her inbox", r): return
    with open(home + "/config/fosta/settings", "a") as f: f.write("".join(f"notify.account.{k} = yes\n" for k in range(2, 6)))  # what others share is quiet until asked for
    s = Screen("shared"); d = s.d
    seal = lambda subject: tool("letter", "pgp", "se", who, "", "ana@example.org", stdin=(head(subject, frm) + TEXT + "Inside of it\r\n").encode())
    try:
        d.ask("start_notes()"); time.sleep(3); os.makedirs(os.environ["SHOTS"], exist_ok=True); d.shot(os.environ["SHOTS"] + "/note-shared-start.png")
        d.close_window(); time.sleep(1.5); t = time.time()  # Stalwart does not push what happens in a shared mailbox: Fosta looks once a minute
        deliver("beka", "Shared first", frm=frm, mail_from=who)
        until(lambda: int(d.ask("len(notes.got)")) > 0, 100); note(f"the first letter in what was shared just now is told of after {time.time() - t:.0f} s")
        hers = len(beka.emails())
        for i, (subject, raw, secret) in enumerate([("Shared plain", (head("Shared plain", frm) + TEXT + "Nothing special\r\n").encode(), False), ("Shared sealed", seal("Shared sealed"), True), ("Shared gpg", with_file("Shared gpg", "plan.pdf.gpg", frm), True)]):
            words, had = f"{SEEN[i]} kettle answers", int(d.ask("len(notes.got)"))
            deliver("beka", subject, raw=raw, mail_from=who); hers += 1
            t = time.time()
            if not check(until(lambda: int(d.ask("len(notes.got)")) > had, 90), f"{subject}: a notification comes"): continue
            note(f"{subject}: after {time.time() - t:.0f} s")
            actions = eval(d.ask("notes.got[-1]['actions'][::2]"))
            check(any("reply" in x for x in actions) != secret, f"{subject}: an answer is {'not ' if secret else ''}offered", actions)
            d.ask(f"notes.NotificationReplied(notes.got[-1]['id'], '{words}')")
            opened = until(lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()), 8) if secret else False
            time.sleep(12)
            has = lambda x: [e["subject"] for e in x.emails(full=True) if words in body(e)]
            if not secret:
                got = until(lambda: next((e for e in dato.emails(full=True) if words in body(e)), None), 15)
                check(got and got["from"][0]["email"] == "ana@example.org", f"{subject}: sent, from oneself", got)
                check(until(lambda: has(ana), 10) and not has(beka), f"{subject}: the copy lies with oneself", (has(ana), has(beka)))
                continue
            os.makedirs(os.environ["SHOTS"], exist_ok=True); d.shot(os.environ["SHOTS"] + "/note-" + subject.replace(" ", "-") + ".png")
            check(opened and any(x[1] == "Encrypted" for x in d.nodes()), f"{subject}: the words stand in an open letter, to be encrypted")
            check(not has(ana) and not has(beka) and not has(dato) and not on_disk(words), f"{subject}: nothing of it on the server, with nobody", on_disk(words))
            check(len(beka.emails()) == hers, f"{subject}: nothing is left with beka", (hers, len(beka.emails())))
            d.press("Send", "button"); time.sleep(1); d.shot(os.environ["SHOTS"] + "/note-" + subject.replace(" ", "-") + "-sent.png")
            got = until(lambda: next((e for e in dato.emails(full=True) if subject in e["subject"]), None), 25)
            if check(got, f"{subject}: it goes when it is sent"):
                raw = dato.blob(got["blobId"]); path = DIR + "/got.eml"
                with open(path, "wb") as f: f.write(raw)
                check(b"multipart/encrypted" in raw and words.encode() in tool("open", path) and got["from"][0]["email"] == "ana@example.org", f"{subject}: encrypted, from oneself, and it can be read", raw[:300])
            check(not on_disk(words), f"{subject}: and still nothing in the open", on_disk(words))
            if d.windows(): d.close_window(); time.sleep(1)
    finally: s.end()
sys.exit(kit.run(os.environ["ONLY"].split() if "ONLY" in os.environ else []))
