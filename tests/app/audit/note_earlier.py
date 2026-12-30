"""351: an answer typed into a notification, when an earlier letter of the conversation holds PGP in its text and was never loaded: with a line that is quick, slow,
silent or broken it is not sent in the clear, and its words are not lost; an ordinary long conversation is answered at once.
  ONLY="a_home part ..." RUN=audit/note_earlier.py tests/app/closing.sh"""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
src = open(here + "/note_sealed.py").read().split('\n@test("351")')[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(here + "/note_sealed.py"), 1), "note_sealed.py", "exec"))
LONG = "An ordinary sentence that says nothing at all. " * 12
SHUT = LONG + "\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nhQEMA\r\n-----END PGP MESSAGE-----"
def lay_down(raw):
    """An old letter, in another mailbox than the inbox: what is younger than 60 days there is fetched ahead, and would lie on the disk already"""
    box = ana.box("Old") or ana.ask("Mailbox/set", create={"x": {"name": "Old"}})["created"]["x"]; up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), raw, "message/rfc822"))
    r = ana.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {box["id"]: True}, "keywords": {"$seen": True}, "receivedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() - 90 * 86400))}}); check(r.get("created"), "an old letter is laid down", r)
def talk(name, texts):
    ids, out = [], []
    for i, text in enumerate(texts):
        s = ("Re: " if i else "") + name; more = f"In-Reply-To: {ids[-1]}\r\nReferences: {' '.join(ids)}\r\n" if ids else ""
        out.append((s, (head(s, more=more) + TEXT + text + "\r\n").encode())); ids.append(f"<note{n[0]}@example.org>")
    return out
@test("351")
def earlier_and_a_notification():
    keys(); import desks
    wrap, real = DIR + "/fosta", os.environ["FOSTA"]; os.makedirs(os.environ["SHOTS"], exist_ok=True); done = 0
    cases = [([LONG, SHUT, LONG], "Look", True, line) for line in ("on", .3, 2.5, "held", "cut", (1, 0), (2, 0), (3, 0))] + [([LONG] * 30, "Look", False, "on"), ([LONG] * 30, "Look", False, .1), ([LONG] * 3, "Look", False, "held")]
    for k, (old, last, secret, how) in enumerate(cases):
        name = f"Talk {k}"; words = f"scarlet teapot {k} answers"; mails = talk(name, old + [last])
        for s, raw in mails[:-1]: lay_down(raw)
        until(lambda: len([e for e in ana.emails() if e["subject"].endswith(name)]) == len(old), 30)
        line = desks.Line(f"earlier{k}")
        with open(wrap, "w") as f: f.write(f'#!/bin/sh\nexec unshare -n --kill-child {sys.executable} -B {here}/../live/desks.py inside {line.path} {real} "$@"\n')
        os.chmod(wrap, 0o755); os.environ["FOSTA"] = wrap
        try: s = Screen(f"earlier{k}")
        finally: os.environ["FOSTA"] = real
        d = s.d
        try:
            d.ask("start_notes()"); time.sleep(3); d.close_window(); time.sleep(1.5); had = int(d.ask("len(notes.got)")); deliver("ana", mails[-1][0], raw=mails[-1][1], mail_from="beka@example.org")
            if not check(until(lambda: int(d.ask("len(notes.got)")) > had, 25), f"{name}: a notification comes"): continue
            offered = any("reply" in a for a in eval(d.ask("notes.got[-1]['actions'][::2]"))); line.set(how); t = time.time(); d.ask(f"notes.NotificationReplied(notes.got[-1]['id'], '{words}')")
            shown = lambda: d.windows() and any(words in str(x[2]) for x in d.nodes()); clear = lambda: [e["subject"] for e in beka.emails(full=True) if words in body(e)]
            got = until(lambda: shown() or clear(), 25); after = time.time() - t; opened = bool(shown()); time.sleep(2); d.windows() and d.shot(os.environ["SHOTS"] + f"/earlier-{k}.png"); enc = opened and any(x[1] == "Encrypted" for x in d.nodes())
            line.set("on"); time.sleep(8); leak, went = on_disk(words), clear()
            note(f"{name}, {len(old)} before it, {'one encrypted' if secret else 'ordinary'}, line {how}: Reply offered {offered}, after {after:.1f} s {'a letter is open' if opened else 'it went' if got else 'NOTHING'}, Encrypted {enc}; then in the clear with beka {len(went)}, on the server {bool(leak)}")
            if secret: check(not went and not leak, f"{name}, line {how}: nothing in the clear", (went, leak)); check(opened and enc, f"{name}, line {how}: the words stand in an open letter, to be encrypted", (opened, enc))
            elif how != "held": check(len(went) == 1 and not opened and after < 12, f"{name}, line {how}: an ordinary conversation is answered at once", (after, went, opened))
            else: check(opened or len(went) == 1, f"{name}, line {how}: the words are not lost", (opened, went))
            done += 1
        finally: s.end(); line.set("cut")
    check(done == len(cases), "each case was met", done)
sys.exit(kit.run(os.environ["ONLY"].split() if "ONLY" in os.environ else []))
