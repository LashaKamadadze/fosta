"""An account goes: is what the question says true, to the number, and is nothing lost that it did not name? (446) Two accounts, ana's through the moody server.
The seconds of Undo, offline, scheduled, in doubt, a draft that no server has, one still open, one account of two, "Delete everything" with the deletion
itself, a refused sign-in.   RUN=account_lost.py tests/app/withdraw.sh [part of a test's name]    Found by "chaos"."""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
app = mm.app
def gone(s): box = beka.box(role="inbox")["id"]; return [e for e in beka.emails(s) if box in e["mailboxIds"]] # not what she has sent herself
ANA, BEKA = "ana@example.org", "beka@example.org"
def said(who=ANA, esc=True):
    a = app[0]; esc and a.do("key esc", "wait 100"); esc and a.tell('click "Close" button'); a.do("wait 200", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300"); a.tell(f'click "{who}"'); a.do("wait 400", "scroll 700 700 0 5000", "wait 300", 'click "Remove" button', "wait 300", f'expect "Remove {who}?" dialog')
    return a.tell(f'tells "Remove {who}?" no such words')[1]
def names(who, letters, what):
    s = said(who); want = {0: None, 1: "1 letter has not been sent yet and will be lost."}.get(letters, f"{letters} letters have not been sent yet and will be lost.")
    app[0].shot("lost-" + re.sub("[^a-z]+", "-", what.lower())[:40])
    return check(want in s if want else "sent yet" not in s, f"{what}: it says {letters}", s) and s
def keep(): app[0].tell('click "Keep the account" button') if app[0].tell('expect "Keep the account" button')[0] else app[0].tell('click "Cancel" button'); app[0].do("wait 200", 'click "Close" button', "wait 300", "check settings closed")
def remove(): app[0].do('click "Remove" button', "wait 800")
def who_is(): return sorted({x["email"] for x in app[0].model("none")["accounts"] if x["identities"]}) # what beka shares has her address, too, on 1.x, but writes as nobody
def waiting(): return sorted(o["subject"] for o in app[0].model("none")["outbox"])
def once(s, seconds=60): return check(until(lambda: len(gone(s)) >= 1, seconds) and (time.sleep(2) or len(gone(s)) == 1), f"{s}: arrives, once", (len(gone(s)), waiting(), len(drafts(s))))
def undo(seconds):
    app[0].quit(); f = f"{DIR}/one/config/fosta/settings"; t = re.sub(r"undo_send = \\d+", f"undo_send = {seconds}", open(f).read()).replace("undo_send = 3\n", f"undo_send = {seconds}\n"); open(f, "w").write(t); back(); steady()
def ana_in(): # by the ordinary way, then through the moody server
    a = app[0]
    if who_is() and ANA not in who_is(): a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300"); a.tell('click "Add an account" button'); a.tell("wait 400")
    sign_in(a, "ana"); until(lambda: a.tell('expect "Open the inbox"')[0], 20); a.do("wait 300", 'click "Open the inbox"', "wait 300"); until(lambda: a.email("Own 5"), 25); a.quiet(); a.quit()
    f = f"{DIR}/one/data/fosta/accounts.json"; j = json.load(open(f))
    for x in j["accounts"]:
        if x["email"] == ANA: x["url"] = re.sub(r"^\w+://[^/]*", mm.moody.base, x["url"])
    j["accounts"].sort(key=lambda x: x["email"]) # the first one writes
    json.dump(j, open(f, "w")); back(); check(steady(), "ana is in again, through the moody server", app[0].model("none")["accounts"])

def beka_in(): a = app[0]; a.do("key esc", "wait 200", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "beka"); until(lambda: a.tell('expect "Open the inbox"')[0], 20); a.do("wait 300", 'click "Open the inbox"', "wait 300"); check(until(lambda: BEKA in who_is(), 20) and steady(), "beka is in")
@test("446")
def beka_too():
    a = app[0]; a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "beka"); until(lambda: a.tell('expect "Open the inbox"')[0], 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    check(until(lambda: who_is() == [ANA, BEKA], 15) and steady(), "two accounts"); undo(30)
    names(ANA, 0, "nothing waits"); check("will be lost" not in said(), "and nothing else is said to be lost"); keep()

@test("446")
def seconds_of_undo():
    letter("Undo one", "Undowords", True); names(ANA, 1, "in the seconds of Undo"); keep(); check(waiting() == ["Undo one"], "kept, it waits on", waiting()); names(BEKA, 0, "the other account has none"); keep(); once("Undo one", 90)

@test("446")
def offline():
    mm.moody.set("all:503"); app[0].do("key ctrl+r", "wait 400"); letter("Offline one", "Offlinewords", True); letter("Offline draft", "Draftwords", False)
    names(ANA, 2, "offline: a letter and a draft that no server has"); keep(); back("kill"); app[0].tell("wait 1500"); names(ANA, 2, "the same after a kill"); keep()
    mm.moody.set(""); app[0].do("key ctrl+r"); once("Offline one", 90); check(until(lambda: len(drafts("Offline draft")) == 1, 60), "and the draft is on the server, once", len(drafts("Offline draft"))); steady(); names(ANA, 0, "all has gone out"); keep()

@test("446")
def scheduled():
    """Whatever it says must be true: named, or the letter comes in spite of all"""
    a = app[0]
    def plan(s, seconds): a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Laterwords", "wait 200", f"later {seconds}", "wait 500")
    mm.moody.set("all:503"); a.do("key ctrl+r", "wait 400"); plan("Later offline", 3600); names(ANA, 1, "scheduled, and no server has it"); keep(); mm.moody.set(""); a.do("key ctrl+r"); steady(30); a.tell("wait 1500")
    s = said(); note(f"scheduled, and the server has it: {s[:120]}"); held = "will be lost" not in s; app[0].shot("lost-scheduled-held"); keep(); note(f"on the server: {ana.where('Later offline')}, waiting here {waiting()}")
    check(until(lambda: a.tell("take-back Later offline")[0] and writing(), 20), "it can still be called back"); a.tell("wait 1500"); a.tell("key esc"); a.tell("wait 500"); check(not gone("Later offline"), "and has not gone out")
    ana.ask("Email/set", destroy=[e["id"] for e in drafts("Later offline")]); a.tell("wait 1000")

@test("446")
def scheduled_and_removed():
    """The server has it already: if it is said to be lost it must not go out, and if it goes out all the same that must be said"""
    a = app[0]; steady(); a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', "type Later removed", 'click "Letter" text', "type Laterwords", "wait 200", "later 75", "wait 500"); t = time.time()
    until(lambda: ana.where("Later removed") and "drafts" not in ana.where("Later removed"), 20); a.tell("wait 1500"); s = said(); app[0].shot("lost-scheduled-removed"); sub = ana.ask("EmailSubmission/get", ids=None)["list"]; note(f"it says: {s[18:80]}; the server holds: {[(x.get('undoStatus'), x.get('sendAt')) for x in sub if x.get('undoStatus') == 'pending']}")
    remove(); check(ANA not in who_is(), "ana is gone"); lost = "1 letter has not been sent yet and will be lost" in s; time.sleep(max(0, 100 - (time.time() - t))); came = len(gone("Later removed"))
    check(lost != bool(came), "what it said has come true", (s[:200], "arrived", came, "on the server", ana.where("Later removed"))); app[0].tell('click "Close" button'); app[0].quit(); back(); ana_in(); undo(30)

@test("446")
def in_doubt():
    undo(0); mm.moody.set("api:cut"); letter("Doubt one", "Doubtwords", True); app[0].tell("wait 2500"); back("kill"); app[0].tell("wait 3000"); mm.moody.set("all:503"); app[0].tell("wait 3000")
    o = app[0].model("none")["outbox"]; note(f"in doubt: here {[(x['subject'], x['state'], x.get('error')) for x in o]}, arrived {len(gone('Doubt one'))}"); s = said(); app[0].shot("lost-doubt")
    check(("1 letter has not been sent" in s) == bool(o), "it is named as long as it lies here", (s, o)); keep(); mm.moody.set(""); app[0].do("key ctrl+r"); steady(60); time.sleep(2)
    o = app[0].model("none")["outbox"]; check(len(gone("Doubt one")) == 1 or o, "it has arrived once, or is still here and asks", (len(gone("Doubt one")), o)); [app[0].do(f'do outbox-retry "{x["subject"]}"') for x in o if not gone("Doubt one")]; steady(30); undo(30)

@test("446")
def one_of_two():
    """beka's account goes while ana's letter waits, then ana's while beka's waits"""
    mm.moody.set("all:503"); app[0].do("key ctrl+r", "wait 400"); letter("Stays one", "Stayswords", True); names(BEKA, 0, "ana's letter is not counted for beka"); remove(); check(who_is() == [ANA] and waiting() == ["Stays one"], "beka is gone, ana's letter is here", (who_is(), waiting()))
    app[0].tell('click "Close" button'); mm.moody.set(""); app[0].do("key ctrl+r"); once("Stays one", 90); steady(); beka_in()

@test("446")
def one_still_open():
    """A letter is open when its account goes"""
    names(ANA, 0, "before it nothing waits"); keep()
    a = app[0]; mm.moody.set("all:503"); a.do("key ctrl+r", "wait 400"); a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', "type Open one", 'click "Letter" text', "type Openwords", "wait 1500")
    s = said(esc=False); check(writing(), "it is open while it is asked"); app[0].shot("lost-open"); note("with a letter open it says: " + s[:160]); remove(); a.shot("lost-open-after"); check(who_is() == [BEKA], "ana is gone, beka stays", who_is())
    here = any("Openwords" in w["text"] for w in writing()); check(here or "1 letter has not been sent" in s, "what is open stays open, or it was named", (s, writing())); a.tell('click "Close" button'); a.tell("wait 300")
    if here:
        note(f"it is written now as {[(w['subject'], w['trouble'], w['safe']) for w in writing()]}"); back("kill"); app[0].tell("wait 2500"); app[0].shot("lost-open-again"); check(any("Openwords" in w["text"] for w in writing()) or any((d["subject"] or "") == "Open one" for d in beka.emails(box=beka.box(role="drafts")["id"])), "nor is it lost with a kill afterwards", writing())
        app[0].tell("key esc"); app[0].tell("wait 300")
    mm.moody.set(""); app[0].quit(); back(); ana_in(); undo(30)

@test("446")
def refused():
    mm.moody.set("all:401"); app[0].do("key ctrl+r", "wait 400"); letter("Refused two", "Refusedwords", True); app[0].do("wait 20000", "wait 13000"); check(ANA in who_is() and app[0].email("Own 5") and waiting() == ["Refused two"], "refused: nothing goes", (who_is(), waiting()))
    names(ANA, 1, "with a refused sign-in"); keep(); mm.moody.set(""); app[0].do("key ctrl+r", "wait 3000"); st = app[0].model("none")["accounts"][0]["state"]
    if not until(lambda: gone("Refused two"), 40): note(f"it does not go by itself, state {st}; after another start:"); back("quit")
    once("Refused two", 90); steady()

@test("446")
def everything():
    """Delete everything: named, refused once, then done: what is left on the disk, and what arrives"""
    a = app[0]; mm.moody.set("all:503"); a.do("key ctrl+r", "wait 400"); letter("Wiped one", "Wipedwords", True); letter("Wiped draft", "Wipeddraft", False)
    def ask(): a.do("cmd settings", "wait 300", 'click "About" tab', "wait 300", "scroll 700 700 0 5000", "wait 200", 'click "Delete" button', "wait 300")
    Q = "Delete everything on this computer?"; ask(); a.shot("lost-everything"); check(a.tell(f'tells "{Q}" 2 letters have not been sent yet and will be lost.')[0], "it names both", a.tell(f'tells "{Q}" no such')[1])
    a.do('click "Cancel" button', "wait 300"); check(ANA in who_is() and waiting() == ["Wiped one"], "Cancel keeps all", (who_is(), waiting())); a.tell('click "Close" button'); a.tell("wait 300")
    ask()
    try: a.tell('click "Delete everything" button'); a.tell("wait 3000"); a.shot("lost-everything-still")
    except (EOFError, BrokenPipeError): pass
    if not check(until(lambda: a.p.poll() is not None, 15), "it deletes and ends"): note(str((who_is(), waiting()))); a.kill()
    check(a.p.wait() == 0, "in good order", (a.p.returncode, a.tail(900))); mm.moody.set(""); time.sleep(4); found = []
    for d, _, fs in os.walk(f"{DIR}/one"):
        for f in fs:
            p = os.path.join(d, f)
            if f.startswith("log-"): continue
            b = open(p, "rb").read(); hit = [w for w in (b"Wipedwords", b"Wipeddraft", b"ana-secret", b"ana@example.org", b"Outside") if w in b or base64.b64encode(w)[:8] in b]
            found.append((p[len(DIR):], len(b), hit))
    note(f"files left: {found}"); check(not [x for x in found if x[2]], "no word of it is left on the disk", found); check(not gone("Wiped one") and not drafts("Wiped draft"), "nothing was sent behind one's back")
    check(ana.email("Own 5") and ana.email("Own 0"), "what is on the server stays"); back(); check(app[0].tell('expect "Welcome to Fosta"')[0] and not app[0].model("none")["accounts"], "another start begins from nothing")

if __name__ == "__main__":
    code = kit.run(["begins", "beka_too"] + (sys.argv[1:] or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]))
    world.end(); sys.exit(code)
