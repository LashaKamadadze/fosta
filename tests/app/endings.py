"""What was typed last, at every way out (371): the settings, which write a moment later, a name in the sidebar, a letter, a
form that is not saved, an export (410).  tests/app/endings.sh [part of a test's name ...]"""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
names, sys.argv = sys.argv[1:], [sys.argv[0], "a_home"]
src = open(here + "/closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src, here + "/closing.py", "exec"))
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]

# ── What is typed, and how it is looked for after another start ──
def settings(a, page): a.do("cmd settings", "wait 300", f'click "{page}" tab', "wait 300")
def template(a, word):
    settings(a, "Templates"); a.do('click "Add a template"', "wait 300", 'click "Name"', f"type {word}")
def template_there(a, word):
    settings(a, "Templates"); return a.says(word)
def signature(a, word):
    settings(a, "Accounts"); a.do('click "ana@example.org"', "wait 300"); a.do('click "Edit"', "wait 300", 'click "Signature"', f"type {word}")
def signature_there(a, word):
    return until(lambda: any(word in (i.get("htmlSignature") or "") for i in ana.ask("Identity/get", ids=None)["list"]), 8)
def reply(a, word):
    settings(a, "Automatic reply")
    if not any("vacation" in l for l in script().split("\n")): a.do('click "Reply while I am away"', "wait 300")
    a.do('click "Subject"', "key ctrl+a", f"type {word}")
def script(): # the rules and the reply are one script on the server
    return " ".join(ana.blob(x["blobId"]).decode() for x in ana.ask("SieveScript/get", ids=None)["list"])
def reply_there(a, word): return until(lambda: word in script(), 8)
def rule(a, word):
    settings(a, "Rules"); a.do('click "Add a rule"', "wait 300", 'click "Sender" text', "type somebody", 'click "Action" combobox', "wait 200", 'click "Star" menuitem', "wait 200", 'click "Name of the rule"', f"type {word}")
def rule_there(a, word):
    settings(a, "Rules"); return a.says(word)
# The heading with its plus is there from the first one on, before that a line that makes it
def mailbox(a, word): a.do("cmd go-inbox"); a.tell('move "Mailboxes"'); a.do("wait 200", 'click "New mailbox"', "wait 200", f"type {word}")
def mailbox_there(a, word): return until(lambda: ana.box(name=word), 8) and a.says(word)
def label(a, word): a.do("cmd go-inbox"); a.tell('move "Labels"'); a.do("wait 200", 'click "New label"', "wait 200", f"type {word}")
def label_there(a, word): return a.says(word)
ONLY = os.environ.get("ONLY", "").split()
THINGS = {"template": (template, template_there), "signature": (signature, signature_there), "reply": (reply, reply_there), "rule": (rule, rule_there),
          "mailbox": (mailbox, mailbox_there), "label": (label, label_there)}

# ── The ways out that need no screen ────────────────────────────
def by_command(a): a.p.stdin.write(b"cmd quit\n")
def by_key(a):
    if a.tell("check settings open")[0]: # the keys of the program mean nothing there, and nothing is lost by them
        a.do("key ctrl+q", "wait 200"); check(a.p.poll() is None, "Ctrl+Q in the settings does nothing"); a.do("wait 1200")
        return by_command(a)
    a.p.stdin.write(b"key ctrl+q\n")
def by_signal(a): a.p.send_signal(signal.SIGTERM)
def locked_by_signal(a): a.do("do lock"); a.p.send_signal(signal.SIGTERM)
WAYS = {"the command": by_command, "Ctrl+Q": by_key, "SIGTERM": by_signal}

class Away(Fast): # started without a server
    def __init__(self, name): App.__init__(self, name)
def ended(a, what, seconds=4):
    t = time.time()
    if not check(a.ends(seconds), f"{what}: the program ends"): a.shot("endings-stays"); a.kill(); return
    check(a.p.returncode == 0, f"{what}: well", (a.p.returncode, a.tail(600)))
    return time.time() - t

@test()
def typed_and_ended():
    """Every place that writes a moment later, and every way out: it is there after another start"""
    for n, (thing, (types, there)) in enumerate(THINGS.items()):
        if ONLY and thing not in ONLY: continue
        for k, (way, goes) in enumerate(WAYS.items()):
            a, word = Fast(f"typed-{thing}"), f"Last{'abcdefgh'[n]}{'abc'[k]}"
            types(a, word)
            a.shot(f"endings-{thing}")
            goes(a)
            ended(a, f"{thing}, {way}")
            a = Fast(f"typed-{thing}")
            a.do("wait 500")
            if not check(there(a, word), f"{thing}, {way}: it is there"): a.shot(f"endings-{thing}-gone")
            a.quit()

@test()
def the_server_is_away():
    """Without a server the end does not take longer, and everything goes there when it is back"""
    a = Fast("away")
    server("stop")
    try:
        until(lambda: a.model("none")["accounts"][0]["state"] != 0, 25)
        signature(a, "Faraway"); by_command(a); t = ended(a, "without a server")
        note(f"after {t:.1f} s"); check(t and t < 3, "and soon", t)
        a = Away("away"); mailbox(a, "Island"); by_command(a); ended(a, "without a server, again")
        a = Away("away"); template(a, "Lighthouse"); by_signal(a); ended(a, "without a server, SIGTERM")
        # A line that is open, and nobody answers
    finally: server("start")
    a = Fast("away")
    a.do("wait 1500")
    check(signature_there(a, "Faraway"), "the signature is on the server"); check(mailbox_there(a, "Island"), "the mailbox too")
    check(template_there(a, "Lighthouse"), "the template is here"); a.quit()
    a = Fast("away")
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    os.kill(pid, signal.SIGSTOP)
    try:
        signature(a, "Silence"); by_command(a); t = ended(a, "a server that does not answer", 12); note(f"after {t:.1f} s")
    finally: os.kill(pid, signal.SIGCONT)
    a = Fast("away"); check(signature_there(a, "Silence"), "and it is there later"); a.quit()

@test()
def given_up():
    """A name that was given up with Esc is not kept; one that was changed is"""
    a = Fast("names")
    mailbox(a, "Never"); a.do("key esc", "wait 100"); by_command(a); ended(a, "after Esc")
    a = Fast("names"); a.do("wait 800"); check(not ana.box(name="Never") and a.tell('absent "Never"')[0], "what was given up is not there")
    mailbox(a, "Before"); a.do("key enter"); becomes(lambda: ana.box(name="Before"), "a mailbox")
    a.do('rclick "Before" treeitem', 'click "Rename" menuitem', "wait 200", "type After"); by_signal(a); ended(a, "renaming")
    a = Fast("names"); check(mailbox_there(a, "After") and not ana.box(name="Before"), "the new name is there"); a.quit()

QUESTION = "Leave without saving?"
def asks_once(a, what, still):
    """Quitting asks; to stay keeps the words; to leave ends the program, without another question"""
    a.do("cmd quit", "wait 300")
    if not check(a.p.poll() is None and a.says(QUESTION), f"{what}: it asks"): return
    a.shot(f"endings-asks-{what.split()[-1]}")
    a.do('click "Keep editing" button', "wait 300")
    check(a.p.poll() is None and a.tell(f'absent "{QUESTION}"')[0] and a.tell(still)[0], f"{what}: who stays has it as it was")
    a.do("cmd quit", "wait 300", f'expect "{QUESTION}"')
    a.p.stdin.write(b'click "Leave" button\n'); ended(a, what)

@test()
def forms():
    """A form that is not saved: one question, as with Esc; nothing changed in it: none"""
    a = Fast("forms")
    a.do("cmd go-calendar", "wait 300", "cmd new-event", "wait 400")
    if a.tell('expect "More details" button')[0]: a.do('click "More details" button', "wait 300")
    a.do("type Half a dinner", "wait 100")
    asks_once(a, "an event", 'expect "Title"')
    check(not any("Half a dinner" in json.dumps(e) for e in ana.ask("CalendarEvent/get", ids=None)["list"]) if "urn:ietf:params:jmap:calendars" in ana.using else True, "and the event was not saved by itself")
    a = Fast("forms")
    a.do("cmd go-contacts", "wait 300", "cmd new-contact", "wait 400", "type Half a name")
    asks_once(a, "a contact", 'expect "Add contact"')
    a = Fast("forms"); settings(a, "Rules"); a.do('click "Add a rule"', "wait 300", 'click "Name of the rule"', "type No end")
    asks_once(a, "an unfinished rule", 'expect "Name of the rule"')
    a = Fast("forms"); settings(a, "Accounts"); a.do('click "ana@example.org"', "wait 300", 'click "Add an identity"', "wait 300", 'click "Signature"', "type Nobody's yet")
    asks_once(a, "an identity", 'expect "Signature"')
    for what, opens in (("an empty event", "cmd new-event"), ("an empty contact", "cmd new-contact")):
        a = Fast("forms"); a.do(opens, "wait 400"); by_command(a); ended(a, what)
    a = Fast("forms"); a.do("cmd new-event", "wait 400", "type Half a dinner"); by_signal(a); ended(a, "SIGTERM: nobody is asked, an event")

@test()
def cut_off_export():
    """An export that the end cuts off (410): one question; nothing stands under its final name that is not whole; what stood there before stays"""
    for i in range(12): deliver("ana", f"Crate {i}", text=f"In crate {i}: " + "straw " * 20000 + "\n")
    until(lambda: len([e for e in ana.emails() if e["subject"].startswith("Crate ")]) == 12, 30)
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    d = f"{DIR}/exported"; os.makedirs(d, exist_ok=True); path = f"{d}/Crates.mbox"
    def begins(a, old=""):
        for n in os.listdir(d): os.remove(f"{d}/{n}")
        if old: open(path, "w").write(old)
        becomes(lambda: sum(e["subject"].startswith("Crate ") for e in a.model("Crate ")["emails"]) == 12, "the letters are here", 30)
        os.kill(pid, signal.SIGSTOP)
        a.do(f'do export "Crate *" {path}', "wait 400")
        check(os.listdir(d) == (["Crates.mbox"] if old else []) + ["Crates.mbox.part"] or sorted(os.listdir(d)) == ["Crates.mbox", "Crates.mbox.part"], "it is written beside its place", os.listdir(d))
    def left(a, what, old=""):
        check(os.listdir(d) == (["Crates.mbox"] if old else []) and (not old or open(path).read() == old), f"{what}: nothing half is left, and the old one stands", os.listdir(d))
        check("Sanitizer" not in a.tail(4000), f"{what}: clean", a.tail(900))
    try:
        a = Fast("export"); begins(a, "an older one\n")
        a.do("cmd quit", "wait 300")
        check(a.p.poll() is None and a.says(QUESTION) and a.tell(f'tells "{QUESTION}" The export is not finished. What was written so far')[0], "it asks, and says why"); a.shot("endings-asks-export")
        a.do('click "Keep editing" button' if a.says("Keep editing") else 'click "Cancel" button', "wait 200")
        a.do("cmd quit", "wait 300"); a.p.stdin.write(b'click "Leave" button\n'); ended(a, "left"); left(a, "left", "an older one\n"); os.kill(pid, signal.SIGCONT)
        a = Fast("export"); begins(a, "an older one\n"); by_signal(a); os.kill(pid, signal.SIGCONT); ended(a, "SIGTERM, and the answers come"); left(a, "SIGTERM", "an older one\n")
        a = Fast("export"); begins(a); a.p.kill(); a.p.wait(); os.kill(pid, signal.SIGCONT)
        check(os.listdir(d) == ["Crates.mbox.part"], "killed at once: what is there says that it is a part", os.listdir(d))
        a = Fast("export"); begins(a) # a slow line: the server stands still most of the time
        until_ = time.time() + 60
        while not os.path.exists(path) and time.time() < until_:
            os.kill(pid, signal.SIGCONT); time.sleep(.02); os.kill(pid, signal.SIGSTOP); time.sleep(.25)
        os.kill(pid, signal.SIGCONT)
        whole_ = open(path).read() if os.path.exists(path) else ""
        check(os.listdir(d) == ["Crates.mbox"] and all(f"In crate {i}: " in whole_ for i in range(12)) and whole_.count("\nFrom ") + 1 == 12, "over a slow line it comes whole", (os.listdir(d), len(whole_)))
        by_command(a); ended(a, "and nobody asks when it is done")
    finally: os.kill(pid, signal.SIGCONT)

@test()
def the_account_goes():
    """An account is removed while letters are only here (446): the question says how many are lost, and nothing speaks of them afterwards"""
    q, rest = "Remove ana@example.org?", "The copy of its mail and its password"
    def asks(a): settings(a, "Accounts"); a.do('click "ana@example.org"', "wait 300", "scroll 700 700 0 4000", "wait 300", 'click "Remove" button', "wait 300", f'expect "{q}" dialog')
    def out(a): a.do("key esc", "wait 200", 'click "Close" button', "wait 200", "check settings closed")
    a = Fast("goes"); asks(a)
    check(a.tell(f'tells "{q}" {rest}')[0] and not a.tell(f'tells "{q}" will be lost')[0], "nothing waits: nothing is said of it"); out(a)
    a.do("cmd go-inbox"); write(a, "Farewell", "only here"); a.do("wait 200", "key ctrl+enter", "wait 200"); asks(a); a.shot("endings-account-goes")
    check(a.tell(f'tells "{q}" 1 letter has not been sent yet and will be lost. {rest}')[0], "one that waits for its Undo is said"); out(a)
    a.do("cmd go-inbox", "wait 300"); until(lambda: whole("Farewell", "only here"), 30); check(whole("Farewell", "only here"), "who stays has it sent", on_server("Farewell"))
    server("stop")
    try:
        until(lambda: a.model("none")["accounts"][0]["state"] != 0, 25)
        write(a, "Offline one", "never sent"); a.do("wait 200", "key ctrl+enter", "wait 500")
        write(a, "Offline two", "a draft"); a.do("wait 2500", 'click "Close and keep the draft" button', "wait 800")
        asks(a); a.shot("endings-account-goes-2")
        check(a.tell(f'tells "{q}" 2 letters have not been sent yet and will be lost.')[0], "without a server: a letter and a draft", a.tell(f'tells "{q}" 2 letters'))
        a.do("key tab", 'click "Remove" button', "wait 700"); a.shot("endings-account-gone")
        m = a.model("none"); check(not m["accounts"] and not m["outbox"], "the account is gone, and what waited with it", (m["accounts"], m["outbox"]))
        check(a.not_sent() and a.tell('absent "Open again"')[0], "nothing says that a letter was sent, will be, or lies in Drafts")
        a.quit(); check("Sanitizer" not in a.tail(4000), "clean", a.tail(900))
    finally: server("start")

# ── With windows, a tray and a compositor ───────────────────────
def cross(s): s.d.close_window()
def tray_quit(s): s.d.ask("item.menu.call_event(5, 'clicked', Variant('i', 0), 0)")
def term(s): s.p.send_signal(signal.SIGTERM)
def tray_then_quit(s): s.d.close_window(); desk_until(lambda: not s.d.windows(), 5, "the window to go"); tray_quit(s)
def tray_then_term(s): s.d.close_window(); s.p.send_signal(signal.SIGTERM)
def no_screen(s): os.killpg([p for p in s.d.running if p.args[0] == "sway"][-1].pid, signal.SIGKILL)
DESK = {"the cross, no tray": (False, cross), "Quit in the tray": (True, tray_quit), "SIGTERM": (True, term), "into the tray, and Quit": (True, tray_then_quit),
        "into the tray, SIGTERM at once": (True, tray_then_term), "the compositor is gone": (False, no_screen)}
def in_reach(words, top):
    out = []
    for d, _, files in os.walk(top):
        for f in files:
            try:
                with open(os.path.join(d, f), "rb") as h:
                    if words.encode() in h.read(): out.append(os.path.join(d, f))
            except OSError: pass
    return out
def desk_ended(s, way): return check(until(lambda: s.p.poll() is not None, 10), f"{way}: the program ends", s.p.poll())
def started_again(s, way, tray):
    if way == "the compositor is gone": new_screen(s)
    else:
        s.p = s.d.fosta(); desk_until(s.d.windows, 10, "the window")
    time.sleep(2)
def desk_ways(): return [(n, w, *DESK[w]) for n, w in enumerate(DESK) if not os.environ.get("WAY") or os.environ["WAY"] in w]

@test()
def names_on_a_desk():
    """A template and the name of a calendar, typed right before each way out that needs a desktop"""
    for n, way, tray, goes in desk_ways():
        for thing in ("template", "calendar"):
            s, word = Screen(f"desk{n}{thing}", tray=tray), "last" + "abcdef"[n] + ("x" if thing == "calendar" else "")
            try:
                if thing == "template":
                    s.d.press("Settings"); time.sleep(.4); s.d.press("Templates"); time.sleep(.4); s.d.press("Add a template"); time.sleep(.4)
                    if not s.d.find("Name", "entry"): s.d.shot(os.environ["SHOTS"] + "/endings-desk.png"); note([x[:2] for x in s.d.nodes()][-6:]); s.d.at(s.d.owner, s.d.see("Add a template", "button")[4], "GrabFocus", None, "Component"); time.sleep(.2); s.type("\n"); time.sleep(.4)
                    s.d.at(s.d.owner, s.d.see("Name", "entry")[4], "GrabFocus", None, "Component"); time.sleep(.2)
                else:
                    s.d.press("Calendar", "button"); time.sleep(.6); s.d.press("Add calendar"); time.sleep(.4)
                s.type(word); time.sleep(.1)
                goes(s); desk_ended(s, f"{thing}, {way}")
                started_again(s, way, tray)
                if thing == "template": s.d.press("Settings"); time.sleep(.4); s.d.press("Templates"); time.sleep(.5); check(until(lambda: s.d.find(word), 4), f"{thing}, {way}: it is there")
                else: s.d.press("Calendar", "button"); time.sleep(.6); check(until(lambda: s.d.find(word), 6), f"{thing}, {way}: it is there")
            finally: s.end()

@test()
def letters_to_the_last_word():
    """A letter is no form: at each way out it is kept to its last typed letter; with Encrypt on never in the clear"""
    for n, way, tray, goes in desk_ways():
        for sealed in (False, True):
            what = f"{way}{', Encrypt on' if sealed else ''}"
            s, words = Screen(f"last{n}{int(sealed)}", tray=tray), f"{'umber' if sealed else 'ochre'} lantern {'abcdef'[n]} marmalade" # words of its own: the draft of the run before may come to the server late
            try:
                s.d.fosta("mailto:?subject=Last%20words").wait(8)
                s.d.see("Send", "button"); time.sleep(.8)
                if sealed:
                    s.d.press("More"); time.sleep(.3); s.d.press("Sign and encrypt"); time.sleep(.4); s.d.press("Encrypt"); time.sleep(.4)
                s.d.at(s.d.owner, s.d.see("Letter", "entry")[4], "GrabFocus", None, "Component"); time.sleep(.3)
                s.type(words); time.sleep(.05)
                goes(s); desk_ended(s, what)
                if sealed:
                    check(not in_reach("umber lantern", s.home), f"{what}: no word of it can be read on the disk", in_reach("umber lantern", s.home))
                    check(not any("umber" in body(e) for e in ana.emails(full=True)), f"{what}: nor on the server")
                    if any("ochre" in body(e) for e in ana.emails(full=True)): note(f"{what}: the draft of the run before, without Encrypt, has come late")
                started_again(s, way, tray)
                if not sealed and until(lambda: any(words in body(e) for e in ana.emails(full=True)), 4): check(True, f"{what}: all of it is among the drafts")
                else:
                    if not s.d.find("Letter", "entry"): s.d.press("Last words") # it lies ready at the lower edge
                    check(letter_says(s, words), f"{what}: it lies ready again, whole", [x[2] for x in s.d.nodes() if x[1] == "Letter"])
                if sealed: check(s.d.find("Encrypted"), f"{what}: still to be encrypted"); check(not any("umber" in body(e) for e in ana.emails(full=True)), f"{what}: and still not on the server")
                else: ana.ask("Email/set", destroy=[e["id"] for e in ana.emails("Last words")])
            finally: s.end()

@test()
def locked_and_quit_in_the_tray():
    """Fosta is locked, a form lies open behind it, Quit in the tray: the question names nothing"""
    s = Screen("locked")
    try:
        s.d.press("Settings"); time.sleep(.4); s.d.press("Privacy"); time.sleep(.4); s.d.press("Set a passphrase"); time.sleep(.4)
        s.type("correct horse\tcorrect horse\n"); time.sleep(2.5)
        s.type("\x1b"); time.sleep(.4)
        s.d.press("Calendar", "button"); time.sleep(.5); s.d.press("New event"); time.sleep(.6)
        if s.d.find("More details", "button"): s.d.press("More details"); time.sleep(.4)
        s.type("secret dinner"); time.sleep(.6)
        kept_at = s.d.path("config/fosta/settings")
        with open(kept_at) as f: lines = [l for l in f if not l.startswith("lock_")]
        with open(kept_at, "w") as f: f.writelines(lines + ["lock_on_idle = yes\n", "lock_minutes = 1\n"]) # it reads them again by itself
        s.d.close_window(); desk_until(lambda: not s.d.windows(), 5, "the window to go")
        time.sleep(66)
        tray_quit(s); desk_until(s.d.windows, 5, "the window"); time.sleep(1)
        seen = [str(x[:3]) for x in s.d.nodes()]
        s.d.shot(os.environ["SHOTS"] + "/endings-locked.png")
        check(any(QUESTION in x for x in seen), "it asks", seen)
        check(not any("secret dinner" in x or "this event" in x for x in seen), "and names nothing", seen)
        check(s.p.poll() is None, "it goes on")
        s.d.press("Cancel", "button"); time.sleep(.6)
        check(s.d.find("Unlock") and not s.d.find("secret dinner"), "it was locked all the time", [x[:3] for x in s.d.nodes()])
        tray_quit(s); time.sleep(.8); s.type("\t\t\n"); desk_ended(s, "locked, answered with Tab, Tab, Enter")
    finally: s.end()

sys.exit(kit.run(["a_home"] + names if names else []))
