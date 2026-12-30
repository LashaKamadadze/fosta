"""Closing and ending in the wrong moment; run by closing.sh. What a letter must be after
each of them: sent, a draft on the server, or a file on this computer. Never nowhere."""
import os, shutil, signal, subprocess, sys, time
APP_TESTS = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [APP_TESTS + "/live", APP_TESTS]
from kit import *
import kit
from desk import Desk, until as desk_until

ana, beka = Server("ana"), Server("beka")
KEYS = dict(zip("qwertyuiop", range(16, 26))) | dict(zip("asdfghjkl", range(30, 39))) | dict(zip("zxcvbnm", range(44, 51))) | {" ": 57, "\t": 15, "\n": 28, "\x1b": 1, ".": 52}
CTRL = 29
SLOW_FILE = f"{DIR}/slow-disk"

def body(e): return " ".join(v["value"] for v in e["bodyValues"].values())
def on_server(subject):
    """Where a letter is: [(mailboxes, text)]"""
    names = {b["id"]: b["role"] or b["name"] for b in ana.boxes()}
    return [(sorted(names[i] for i in e["mailboxIds"]), body(e)) for e in ana.emails(subject, full=True)]
def kept(home): d = f"{home}/data/fosta/letters"; return [f for f in os.listdir(d) if "." not in f] if os.path.isdir(d) else []
def whole(subject, words): return [w for w, text in on_server(subject) if words in text]
def write(a, subject, words):
    a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
class Fast(App):
    """The program with the account of ana; more: into its environment"""
    def __init__(self, name, **more):
        if not os.path.exists(f"{DIR}/{name}"): shutil.copytree(f"{DIR}/base", f"{DIR}/{name}")
        old = {k: os.environ.get(k) for k in more}
        os.environ.update(more)
        try: super().__init__(name)
        finally:
            for k, v in old.items(): os.environ.pop(k) if v is None else os.environ.update({k: v})
        until(lambda: self.model("none")["accounts"][0]["state"] == 0, 15)
    def says(self, text): return self.tell(f'expect "{text}"')[0]
    def sent(self): return self.tell("sees Sent to|Will be sent when you are online")[0]  # the second without a server; both at once, for they stay only some seconds
    def not_sent(self): return all(self.tell(f'absent "{x}"')[0] for x in ("Will be sent when you are online", "Sent to"))  # at once: after four seconds without the disk another road is taken
    def ends(self, seconds=8): return until(lambda: self.p.poll() is not None, seconds)

@test()
def a_home():
    a = App("base")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    a.quit()

@test()
def closed_while_the_postmark_lands():
    """Send, and within the .42 s of the postmark a click on the cross of the sheet"""
    a = Fast("landing")
    write(a, "Landing", "first words")
    a.do("wait 2500", "type , last words", "wait 2000", "key ctrl+enter")
    clicked = a.tell('click "Close and keep the draft" button')
    note(f"the cross: {clicked}; writing: {a.tell('check writing 0')}; toast 'Sent to': {a.sent()}, 'Kept in Drafts': {a.says('Kept in Drafts')}")
    a.shot("closing-landing")
    time.sleep(6)
    is_ = on_server("Landing")
    check(whole("Landing", "last words"), "the whole letter is somewhere", (is_, a.model()["outbox"], kept(a.home)))
    check(any(w == ["sent"] for w, _ in is_), "and it was sent, as asked", is_)
    a.quit()

@test()
def closed_while_the_postmark_lands_new():
    """The same with a letter that was never saved before"""
    a = Fast("landing2")
    a.do("cmd compose", "wait 100", "type beka@example.org", "key enter", 'click "Subject"', "type New one")
    a.do('click "Letter" text', "type quick words", "key ctrl+enter")
    clicked = a.tell('click "Close and keep the draft" button')
    note(f"the cross: {clicked}; 'Sent to': {a.sent()}, 'Kept in Drafts': {a.says('Kept in Drafts')}")
    time.sleep(6)
    is_ = on_server("New one")
    check(whole("New one", "quick words"), "the whole letter is somewhere", (is_, a.model()["outbox"], kept(a.home)))
    check(any(w == ["sent"] for w, _ in is_), "and it was sent, as asked", is_)
    a.quit()

@test()
def quick_reply_and_quit():
    """Words typed under a letter, then the program ends"""
    deliver("ana", "Question", "What do you think?\n", frm="Beka <beka@example.org>")
    a = Fast("quick")
    becomes(lambda: a.email("Question"), "the question is here", 15)
    a.do("cmd go-inbox", "wait 300", "key j", "key enter", "wait 800")
    a.do('click "Reply to"', "wait 200", "type These words were for Beka", "wait 6000")
    a.shot("closing-quick")
    a.p.stdin.write(b"quit\n")
    asked = not a.ends(3)
    note(f"the program asks: {asked}")
    if asked: a.kill()
    a = Fast("quick")
    a.do("wait 1500", "cmd go-inbox", "wait 300", "key j", "key enter", "wait 800")
    a.shot("closing-quick-after")
    somewhere = any("words were for Beka" in body(e) for e in ana.emails(full=True)) or kept(a.home) or a.tell("check writing 1")[0]
    check(asked or somewhere, "the words are somewhere, or it asked")
    a.quit()

@test()
def quick_reply_and_killed():
    """Words typed under a letter with no server, then the program is killed"""
    deliver("ana", "Question four", "Again?\n", frm="Beka <beka@example.org>")
    a = Fast("quick4")
    becomes(lambda: a.email("Question four"), "the question is here", 15)
    a.do("cmd go-inbox", "wait 300", 'click "Beka, Question four"', "wait 800", 'click "Reply to"', "wait 200")
    server("stop")
    try:
        a.do("type Killed under a letter", "wait 2500")
        a.kill()
        check(kept(a.home), "a file has them", kept(a.home))
    finally: server("start")
    a = Fast("quick4")
    check(until(lambda: any("Killed under a letter" in body(e) for e in ana.emails(full=True)), 20), "and they come back")
    a.quit()

@test()
def quick_reply_with_nobody():
    """Under a letter: sent while the line is dead and the disk is full; then killed. What did it say?"""
    deliver("ana", "Question two", "And this?\n", frm="Beka <beka@example.org>")
    a = Fast("quick2", LD_PRELOAD=f"{DIR}/slow.so", SLOW_DISK=SLOW_FILE)
    becomes(lambda: a.email("Question two"), "the question is here", 15)
    server("stop")
    try:
        until(lambda: a.model("none")["accounts"][0]["state"] != 0, 25)
        a.do('click "Question two"') if a.says("Question two") else a.do("key j", "key enter")
        a.do("wait 800", 'click "Reply to"', "wait 200", "type Nobody will ever read this")
        with open(SLOW_FILE, "w") as f: f.write("f")
        a.do("key ctrl+enter", "wait 1500")
        said = a.says("Sent the reply")
        a.shot("closing-quick-nobody")
        a.kill()
        os.unlink(SLOW_FILE)
    finally:
        if os.path.exists(SLOW_FILE): os.unlink(SLOW_FILE)
        server("start")
    a = Fast("quick2")
    becomes(lambda: a.pending() == 0, "all is quiet", 20)
    time.sleep(5)
    there = any("ever read this" in body(e) for e in ana.emails(full=True))
    check(there or not said, "it said that it was sent, and it was", (said, there))
    a.quit()

@test()
def killed_after_sent():
    """'Sent to' with a server that has stopped answering and a full disk, then the power goes"""
    a = Fast("power", LD_PRELOAD=f"{DIR}/slow.so", SLOW_DISK=SLOW_FILE)
    write(a, "Power cut", "these words were called sent")
    becomes(lambda: whole("Power cut", "called sent"), "a draft on the server", 10)
    a.do("type . And the last ones", "wait 1300")
    had = kept(a.home)
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    os.kill(pid, signal.SIGSTOP)
    try:
        with open(SLOW_FILE, "w") as f: f.write("f")
        a.do("key ctrl+enter", "wait 1500")
        said, left = a.sent(), kept(a.home)
        a.kill()
    finally:
        os.unlink(SLOW_FILE)
        os.kill(pid, signal.SIGCONT)
    note(f"files before: {had}, after: {left}; said 'Sent to': {said}")
    a = Fast("power")
    back = a.tell("check writing 1")[0]
    time.sleep(8)
    is_ = on_server("Power cut")
    check(whole("Power cut", "last ones") or back, "the whole letter is somewhere", is_)
    a.quit()

@test()
def sender_goes_away():
    """The account is removed while a letter of it is open; then Send: mail_send answers 0"""
    a = Fast("gone")
    write(a, "Homeless", "written before the account went")
    a.do("wait 1500", "cmd settings", "wait 500")
    a.tell('click "Accounts"')
    a.do("wait 400"); a.shot("closing-accounts")
    a.do('click "ana@example.org"', "wait 400", 'click "Remove" button', "wait 500"); a.shot("closing-remove")
    a.do('click "Remove" button')
    a.do("wait 1000"); a.shot("closing-removed")
    left = len(a.model("none")["accounts"])
    note(f"accounts left: {left}")
    if not check(left == 0, "the account is gone"): a.quit(); return
    a.tell("key esc"); a.do("wait 300")
    n = a.tell("check writing 1")
    note(f"writing 1: {n}")
    check(a.says("Welcome to Fosta"), "without an account there is only the welcome")
    check(a.tell("check writing 1")[0], "the letter stays open")
    check(kept(a.home), "and is on the disk", kept(a.home))
    a.p.stdin.write(b"quit\n"); check(a.ends(), "it ends")
    a = App("gone")
    a.do("wait 1500")
    check(kept(a.home) or a.tell("check writing 1")[0], "it waits for an account")
    a.quit()

@test()
def sender_goes_away_of_two():
    """Another account is there: the letter of the removed one is still open, and Send gets 0 from mail_send"""
    a = Fast("two")
    a.do("cmd settings", "wait 500", 'click "Accounts"', "wait 300", 'click "Add an account"', "wait 600")
    sign_in(a, "beka")
    until(lambda: len(a.model("none")["accounts"]) == 2, 20)
    a.tell('click "Open the inbox"'); a.do("wait 500"); a.tell("key esc"); a.do("wait 500")
    if not check(len(a.model("none")["accounts"]) == 2, "two accounts"): a.shot("closing-two"); a.quit(); return
    a.do("cmd compose", "wait 300", "type dato@example.org", "key enter", 'click "Subject"', "type Homeless two", 'click "Letter" text', "type from an account that goes", "wait 2500")
    a.shot("closing-two-letter")
    where = [w for w, _ in on_server("Homeless two")]
    note(f"the draft lies with ana: {where}")
    a.do("cmd settings", "wait 400"); a.tell('click "Accounts"')
    a.do("wait 300", 'click "ana@example.org"', "wait 400", 'click "Remove" button', "wait 400", 'click "Remove" button', "wait 1200")
    check([x["email"] for x in a.model("none")["accounts"]] == ["beka@example.org"], "ana is gone")
    a.tell("key esc"); a.do("wait 400"); a.shot("closing-two-after")
    a.do('click "Letter" text', "type , more", "wait 1500", "key ctrl+enter")
    sent = a.sent(); a.shot("closing-two-sent")
    note(f"called sent: {sent}, still open: {a.tell('check writing 1')[0]}, says why: {a.says('The letter was not sent')}")
    if sent:
        dato = Server("dato")
        check(until(lambda: dato.email("Homeless two"), 15), "called sent, and it arrived")
    else:
        check(a.tell("check writing 1")[0], "not sent: it stays open"); check(kept(a.home), "and is on the disk", kept(a.home))
    a.p.stdin.write(b"quit\n"); check(a.ends(), "it ends")

@test()
def file_on_its_way_and_closed():
    """A letter is closed while its file still goes up, and opened again, before or after it has arrived: the file arrives, and the letter can be sent"""
    with open(f"{DIR}/film.bin", "wb") as f: f.write(os.urandom(2 << 20))
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    def again(a, n, back):
        if back == "Open again": a.do('click "Open again" button')
        else:  # by name, once a letter from Beka has come, else by address
            a.do("cmd go-drafts", "wait 500")
            check(any(a.tell(f'click "To {who}, Film {n}"')[0] for who in ("Beka", "beka@example.org")), f"Film {n} is among the drafts")
        a.do("wait 500", "check writing 1")
    for n, (back, early) in enumerate((b, e) for b in ("Open again", "Drafts") for e in (False, True)):
        a = Fast(f"film{n}")
        write(a, f"Film {n}", "here is the film")
        a.do("wait 2500")
        os.kill(pid, signal.SIGSTOP)
        try:
            a.do(f'drop "Letter" text {DIR}/film.bin', "wait 700", "key esc", "wait 1000", "check writing 0")
            if early: again(a, n, back)
        finally: os.kill(pid, signal.SIGCONT)
        if not early: a.do("wait 3000"); again(a, n, back)
        a.do("wait 5000"); a.shot(f"closing-film-{n}")
        a.do("key ctrl+enter", "wait 1500")
        there = until(lambda: next((e for e in beka.emails(f"Film {n}", full=True)), None), 20)
        check(there and [f["size"] for f in there["attachments"]] == [2 << 20], f"{back}, {'while it goes up' if early else 'after that'}: sent, with the whole film", (there and there["attachments"], a.says("Waiting for files")))
        a.kill()

@test()
def deleted_elsewhere():
    """The open letter, the only one of its conversation, is deleted on another device: it is closed, and keys mean nothing that is gone"""
    a = Fast("elsewhere")
    for n, size in enumerate(("1300 800 1", "420 800 1")):
        for name in ("Stays", "Goes"): deliver("ana", f"{name} {n}", "Only one letter\n")
        becomes(lambda: a.email(f"Goes {n}") and a.email(f"Stays {n}"), "both are here", 15)
        a.do(f"size {size}", "cmd go-inbox", "wait 300", f'click "Outside, Goes {n}" listitem', "wait 800", "check open yes")
        ana.ask("Email/set", destroy=[ana.email(f"Goes {n}")["id"]])
        becomes(lambda: not a.email(f"Goes {n}"), "the program knows that it is gone", 15)
        a.do("wait 800"); a.shot(f"closing-elsewhere-{n}")
        check(a.tell("check open no")[0], f"{size}: nothing is open any more")
        if n: check(a.tell('expect "Outside, Stays 1" listitem')[0], "in one column the list is back")
        a.do("size 1300 800 1", "cmd go-inbox", "wait 300")
    a.quit()

@test()
def the_engine_says_no():
    """mail_send answers 0. Only with a program that can be made to: PROGRAM linked with --wrap=mail_send, answering 0 while $ZERO exists"""
    zero = f"{DIR}/refuse"
    a = Fast("zero", ZERO=zero)
    write(a, "Refused", "the engine does not want this")
    open(zero, "w").close()
    a.do("key ctrl+enter")
    until(lambda: a.tell("sees Sent to|Will be sent when you are online|The letter was not sent")[0], 20)
    if a.sent(): note("this program cannot be made to refuse: not tested"); os.unlink(zero); a.quit(); return
    a.shot("closing-refused")
    check(a.says("The letter was not sent") and a.tell("check writing 1")[0], "it stays and says that it was not sent")
    a.do("wait 2500")
    check(kept(a.home) and whole("Refused", "does not want this"), "and is kept, here and on the server", (kept(a.home), on_server("Refused")))
    a.p.stdin.write(b"quit\n"); check(a.ends(), "it can be ended")
    os.unlink(zero)
    a = Fast("zero")
    time.sleep(2)
    check(whole("Refused", "does not want this"), "a draft after that", on_server("Refused"))
    a.quit()

@test()
def quit_with_a_disk_that_takes_nothing():
    """No server, a disk that fails: 'Quit without saving' is asked once and ends the program"""
    a = Fast("nothing", LD_PRELOAD=f"{DIR}/slow.so", SLOW_DISK=SLOW_FILE)
    server("stop")
    try:
        until(lambda: a.model("none")["accounts"][0]["state"] != 0, 25)
        with open(SLOW_FILE, "w") as f: f.write("f")
        write(a, "Nothing", "words"); a.do("wait 4000")
        a.p.stdin.write(b"quit\n")
        try:
            a.tell("wait 1500")
            check(until(lambda: a.says("Quit without saving"), 6), "it asks"); a.shot("closing-nothing-1")
            asked = 0
            end = time.time() + 40
            while a.p.poll() is None and asked < 4 and time.time() < end:
                if not a.says("Quit without saving"): continue  # it is on its way out: that may take five seconds with such a disk
                asked += 1
                a.tell('click "Quit without saving" button'); a.tell("wait 3500"); a.shot(f"closing-nothing-{asked + 1}")
        except (EOFError, BrokenPipeError): pass
        a.ends(3)
        check(a.p.poll() is not None and asked == 1, "one answer is enough", asked)
        if a.p.poll() is None: a.kill()
    finally:
        os.unlink(SLOW_FILE); server("start")

def slow(name, then, wait=700):
    a = Fast(name, LD_PRELOAD=f"{DIR}/slow.so", SLOW_DISK=SLOW_FILE)
    server("stop")
    until(lambda: a.model("none")["accounts"][0]["state"] != 0, 25)
    try:
        write(a, name, "a disk that takes its time")
        a.do("wait 2500")
        open(SLOW_FILE, "w").close()
        a.do("type , and more", "key ctrl+enter", f"wait {wait}")
        a.shot(f"closing-{name}-waits")
        if wait < 5000: check(a.not_sent(), "not called sent while the disk has not answered") # after that it is written, and only not confirmed
        then(a)
    finally:
        if os.path.exists(SLOW_FILE): os.unlink(SLOW_FILE)
        server("start")
    check("INTERFACE WAITS" not in a.tail(200000), "the interface does not wait for the disk", a.tail(200000).count("INTERFACE WAITS"))
@test()
def slow_then_good():
    def then(a):
        os.unlink(SLOW_FILE)
        check(a.sent() and a.tell("check writing 0")[0], "it goes as soon as the disk has it")
        a.p.stdin.write(b"quit\n"); check(a.ends(), "ends")
    slow("slow-good", then)
    a = Fast("slow-good")
    becomes(lambda: ["sent"] in whole("slow-good", "and more"), "and arrives later", 30)
    a.quit()
@test()
def slow_then_full():
    def then(a):
        with open(SLOW_FILE, "w") as f: f.write("f")
        check(a.says("The letter was not sent"), "it says that it was not sent"); a.shot("closing-slow-full")
        check(a.tell("check writing 1")[0] and a.not_sent(), "and stays")
        a.kill()
    slow("slow-full", then)
@test()
def slow_for_ever():
    def then(a):
        a.do("wait 5000"); a.shot("closing-slow-ever")
        sent, stays = a.sent(), a.tell("check writing 1")[0]
        note(f"after 5 s more: called sent {sent}, still open {stays}")
        a.p.stdin.write(b"quit\n")
        check(not a.ends(3), "quitting does not lose it silently")
        a.kill()
    slow("slow-ever", then)
@test()
def slow_and_quit():
    """Send, then quit while the disk is still busy: the letter that is not sent says so when the question is taken back"""
    def then(a):
        a.tell("cmd quit")
        check(until(lambda: a.says("Quit without saving"), 6), "it asks"); a.shot("closing-slow-quit")
        os.unlink(SLOW_FILE)
        ended = a.ends(6)
        note(f"with the disk back the program ends by itself: {ended}")
        if not ended: a.kill()
    slow("slow-quit", then)
    a = Fast("slow-quit")
    back = a.tell("check writing 1")[0]
    time.sleep(6)
    check(back or whole("slow-quit", "and more"), "the letter is somewhere", (back, on_server("slow-quit")))
    a.quit()

@test()
def hung_and_quit():
    """The disk does not come back at all: the program ends without it, and the next one has the letter"""
    def then(a):
        t = time.time()
        # The letter was not called sent (247), and no copy of it could be written: then quitting asks first
        try:
            a.tell("cmd quit")
            asked = until(lambda: a.says("Quit without saving"), 8)
            note(f"it asks first: {asked}")
            if asked: a.tell('click "Quit without saving" button')
            again = until(lambda: a.says("Not sent yet"), 4)
            check(not again, "and only once")
        except (EOFError, BrokenPipeError): pass
        ended = a.ends(15)
        check(ended, "it ends though the disk hangs")
        note(f"after {time.time() - t:.1f} s")
        if not ended: a.kill()
    slow("hung-quit", then, 5200)
    a = Fast("hung-quit")
    time.sleep(8)
    check(a.tell("check writing 1")[0] or whole("hung-quit", "and more"), "the letter is somewhere", on_server("hung-quit"))
    a.quit()

# ── With windows, a tray and a compositor ───────────────────────
class Screen:
    def __init__(self, name, tray=True):
        self.d = d = Desk(os.environ["FOSTA"])
        if tray: d.ask("start_watcher()")
        for k in ("config", "data", "cache"):
            shutil.copytree(f"{DIR}/base/{k}", d.path(k), dirs_exist_ok=True)
        self.p = d.fosta()
        desk_until(d.windows, 10, "the window")
        self.new_hands()
        self.home = d.dir
        time.sleep(2.5)
        if tray: desk_until(lambda: d.ask("len(watcher.items)") != "0", 5, "the tray"); d.ask("item.open(watcher.items[-1])")
    def new_hands(self):
        self.hands = subprocess.Popen([os.environ["HANDS"], APP_TESTS + "/../data/keymap/us_ge.xkb"], env=self.d.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        self.hands.stdout.readline()
    def hand(self, line): self.hands.stdin.write(line + "\n"); self.hands.stdout.readline()
    def type(self, text):
        for c in text: self.hand(f"tap {KEYS[c]}"); time.sleep(.012)
    def at_sign(self):
        for l in ("key 42 1", "mods 1 0 0 0", "tap 3", "key 42 0", "mods 0 0 0 0"): self.hand(l)
        time.sleep(.05)
    def ctrl_enter(self):
        for l in (f"key {CTRL} 1", "mods 4 0 0 0", "tap 28", f"key {CTRL} 0", "mods 0 0 0 0"): self.hand(l)
    def end(self):
        self.hands.kill(); self.hands.wait()
        with open(self.d.path("fosta.log"), errors="replace") as f: log = f.read()
        check("Sanitizer" not in log and "runtime error" not in log, "nothing for the sanitizers", log[-3000:])
        self.d.end()

def letter_by_link(s, subject, words):
    """A second start with an address: the letter opens with everything but the last words"""
    s.d.fosta(f"mailto:beka@example.org?subject={subject}").wait(8)
    s.d.see("Send", "button")
    time.sleep(.6)
    s.type(words)

@test()
def sent_and_the_window_closed():
    """Ctrl+Enter and at once the window away, into the tray"""
    for n, pause in enumerate((0, .1, .25)):
        s = Screen(f"tray{n}")
        try:
            subject = f"Tray{n}"
            letter_by_link(s, subject, "sent and closed")
            time.sleep(1.5)
            s.ctrl_enter(); time.sleep(pause)
            s.d.close_window()
            desk_until(lambda: not s.d.windows(), 5, "the window to go")
            check(s.p.poll() is None, "the program goes on in the tray")
            got = until(lambda: ["sent"] in whole(subject, "sent and closed"), 15)
            check(got, f"closed {pause} s after Ctrl+Enter: the letter is sent", (on_server(subject), kept(s.home)))
            if not got:
                s.d.ask("item.sni.call_activate(0, 0)"); desk_until(s.d.windows, 5, "the window again")
                note(f"with the window open again it goes: {bool(until(lambda: ['sent'] in whole(subject, 'sent and closed'), 10))}")
        finally: s.end()

@test()
def waiting_for_files_and_the_window_closed():
    """Send with a file that is still on its way up, then the window away: it goes when the file is there"""
    with open(f"{DIR}/poster.bin", "wb") as f: f.write(os.urandom(3 << 20))
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    s = Screen("files")
    try:
        os.kill(pid, signal.SIGSTOP)
        try:
            s.d.fosta(f"{DIR}/poster.bin").wait(8)
            s.d.see("Send", "button"); time.sleep(.6)
            s.type("beka"); s.at_sign(); s.type("example.org\n"); time.sleep(.2); s.type("\t"); time.sleep(.2)
            s.type("files\twith a poster"); time.sleep(.3)
            s.ctrl_enter(); time.sleep(.8)
            s.d.shot(os.environ["SHOTS"] + "/closing-files.png")
            check(s.d.find("Waiting for files"), "it waits for the file", [n[:2] for n in s.d.nodes() if n[0] == "button"][-12:])
            s.d.close_window()
            desk_until(lambda: not s.d.windows(), 5, "the window to go")
        finally: os.kill(pid, signal.SIGCONT)
        got = until(lambda: ["sent"] in whole("files", "with a poster"), 30)
        check(got, "it is sent when the file is there", (on_server("files"), kept(s.home)))
        if not got:
            s.d.ask("item.sni.call_activate(0, 0)"); desk_until(s.d.windows, 5, "the window again")
            note(f"with the window open again it goes: {bool(until(lambda: ['sent'] in whole('files', 'with a poster'), 15))}")
    finally: s.end()

@test()
def closed_into_the_tray_unsaved():
    """Typed and the window closed at once: the letter goes on without a window"""
    s = Screen("tray-unsaved")
    try:
        letter_by_link(s, "Unsaved", "typed and closed")
        s.d.close_window()
        desk_until(lambda: not s.d.windows(), 5, "the window to go")
        becomes(lambda: whole("Unsaved", "typed and closed") and kept(s.home), "the server and the disk have it", 10)
        s.p.send_signal(signal.SIGTERM)
        check(until(lambda: s.p.poll() is not None, 8) and s.p.returncode == 0, "it ends well", s.p.poll())
        check(whole("Unsaved", "typed and closed"), "and the server still has all of it", on_server("Unsaved"))
    finally: s.end()

@test()
def closed_into_the_tray_and_ended():
    """The same, ended at once"""
    s = Screen("tray-ended")
    try:
        letter_by_link(s, "Ended", "typed closed ended")
        s.d.close_window()
        s.p.send_signal(signal.SIGTERM)
        check(until(lambda: s.p.poll() is not None, 25) and s.p.returncode == 0, "it ends well", s.p.poll())
        check(until(lambda: whole("Ended", "typed closed ended"), 3) or kept(s.home), "the letter is somewhere", (on_server("Ended"), kept(s.home)))
    finally: s.end()

@test()
def own_window_closed_while_sending():
    """A letter in a window of its own: Ctrl+Enter, and the window is closed at once"""
    for n, pause in enumerate((0, .15)):
        s = Screen(f"own{n}")
        try:
            subject = f"Own{n}"
            letter_by_link(s, subject, "in its own window")
            s.d.press("Open in a new window")
            desk_until(lambda: len(s.d.windows()) == 2, 5, "two windows")
            time.sleep(.8)
            s.type(". last words"); time.sleep(n * 2); s.ctrl_enter(); time.sleep(pause)
            subprocess.run(["swaymsg", f"[title=\"{subject}\"]", "kill"], env=s.d.env, capture_output=True)
            desk_until(lambda: len(s.d.windows()) == 1, 8, "the letter's window to go")
            time.sleep(7)
            is_ = on_server(subject)
            check(whole(subject, "last words"), f"closed {pause} s after Ctrl+Enter: the whole letter is somewhere", (is_, kept(s.home)))
            check(any(w == ["sent"] for w, _ in is_), "and it is sent", is_)
        finally: s.end()

@test()
def words_right_before_send():
    """The program stands still for a moment (a slow frame), and words and Ctrl+Enter reach it together"""
    s = Screen("together")
    try:
        letter_by_link(s, "Together", "first words")
        time.sleep(1.5)
        s.p.send_signal(signal.SIGSTOP)
        s.type(" and the last words"); s.ctrl_enter(); time.sleep(.1)
        s.p.send_signal(signal.SIGCONT)
        until(lambda: any(w == ["sent"] for w, _ in on_server("Together")), 12)
        check(["sent"] in whole("Together", "and the last words"), "the letter went with all its words", on_server("Together"))
    finally: s.end()

@test()
def a_short_backlog():
    """A few words"""
    backlog("few", "and a few last words")

@test()
def a_long_backlog():
    """Much"""
    backlog("much", "".join(f"line {'abcdefghij'[i % 10]} of many words " for i in range(60)))

def backlog(name, text):
    """Stopped while it is typed: all of it arrives, in order; also when the letter's window is closed at the end of it, or the main one"""
    for n, end in enumerate(("send", "send and close", "own window", "tray", "asked to end", "asked to end, own window", "compositor dies")):
        s = Screen(f"{name}{n}")
        try:
            subject = f"{name}{n}"
            letter_by_link(s, subject, "begin ")
            if n in (1, 2, 5):
                s.d.press("Open in a new window")
                desk_until(lambda: len(s.d.windows()) == 2, 5, "two windows")
                time.sleep(.8)
            time.sleep(1.2)
            s.p.send_signal(signal.SIGSTOP)
            if n == 6: text = text[:240].strip()  # the socket holds 277 letters; what the compositor could not hand over dies with it
            s.type(text)
            if n < 2: s.ctrl_enter()
            if n in (1, 2): subprocess.run(["swaymsg", f"[title=\"{subject}\"]", "kill"], env=s.d.env, capture_output=True)
            if n == 3: s.d.close_window()
            if n in (4, 5): s.p.send_signal(signal.SIGTERM)
            if n == 6: os.killpg([p for p in s.d.running if p.args[0] == "sway"][-1].pid, signal.SIGKILL)
            time.sleep(1)
            s.p.send_signal(signal.SIGCONT)
            t = time.time()
            want = lambda: [w for w, x in on_server(subject) if "begin " + text.strip() in x and (n > 1 or w == ["sent"])]
            got = until(want, 20)
            if n in (4, 5, 6): check(until(lambda: s.p.poll() is not None, 5), f"{end}: the program ends", s.p.poll())
            note(f"{end}: {len(text)} letters, on the server after {time.time() - t:.1f} s")
            check(got, f"{end}: every word is there", [(w, len(x), x[:60], x[-60:]) for w, x in on_server(subject)])
        finally: s.end()

@test()
def address_and_enter_together():
    """The program stands still for a moment while an address and Enter are typed: the address stays whole"""
    s = Screen("address")
    try:
        s.d.fosta("mailto:?subject=Address").wait(8)
        s.d.see("Send", "button"); time.sleep(.6)
        s.type("beka"); s.at_sign(); s.type("example.o"); time.sleep(.3)
        s.p.send_signal(signal.SIGSTOP)
        s.type("rg\n"); time.sleep(.1)
        s.p.send_signal(signal.SIGCONT); time.sleep(1)
        s.d.shot(os.environ["SHOTS"] + "/closing-address.png")
        seen = [n[:3] for n in s.d.nodes() if "example.o" in str(n[1]) + str(n[2])]
        check(any("beka@example.org" in str(n) for n in seen), "one recipient, beka@example.org", seen)
    finally: s.end()

@test()
def quick_reply_and_the_tray():
    """Words under a letter, the window closed into the tray and opened again"""
    deliver("ana", "Question three", "And that?\n", frm="Beka <beka@example.org>")
    s = Screen("quick3")
    try:
        s.d.press("Beka, Question three") if s.d.find("Beka, Question three") else s.type("j\n")
        time.sleep(1)
        s.d.press("Reply to"); time.sleep(.3)
        s.type("words under a letter"); time.sleep(6)
        there = lambda: any("words under a letter" in str(n[2]) for n in s.d.nodes())
        check(there(), "the words stand there")
        s.d.close_window(); desk_until(lambda: not s.d.windows(), 5, "the window to go")
        s.d.ask("item.sni.call_activate(0, 0)"); desk_until(s.d.windows, 5, "the window again"); time.sleep(1.5)
        s.d.shot(os.environ["SHOTS"] + "/closing-quick-tray.png")
        check(there() or whole("Re: Question three", "words under a letter"), "and they are there when the window is back")
    finally: s.end()

def screen_dies(s):
    os.killpg([p for p in s.d.running if p.args[0] == "sway"][-1].pid, signal.SIGKILL)
    check(until(lambda: s.p.poll() is not None, 6) and s.p.returncode == 1, "the program ends", s.p.poll())
def new_screen(s):
    for f in os.listdir(s.d.path("run")):
        if f.startswith(("wayland-", "sway-ipc")): os.unlink(s.d.path("run/" + f))
    s.d.sway()
    s.p = s.d.fosta()
    desk_until(s.d.windows, 10, "the window")
def letter_says(s, words): return until(lambda: any(words in n[2] for n in s.d.nodes() if n[1] == "Letter"), 8)

@test()
def compositor_dies():
    """The last words before the compositor dies: of a new letter, then of one that was saved before"""
    s = Screen("dies", tray=False)
    try:
        letter_by_link(s, "Dies", "typed just before")
        time.sleep(.2)
        screen_dies(s)
        check(kept(s.home) or whole("Dies", "just before"), "the letter is somewhere", (on_server("Dies"), kept(s.home)))
        new_screen(s)
        check(letter_says(s, "typed just before"), "it lies open again, whole", [n[2] for n in s.d.nodes() if n[1] == "Letter"])
        time.sleep(2)  # saved, all is quiet
        s.d.at(s.d.owner, s.d.see("Letter", "entry")[4], "GrabFocus", None, "Component")
        time.sleep(.3)
        s.hands.kill(); s.hands.wait(); s.new_hands()
        s.type(" and more")
        time.sleep(.2)
        screen_dies(s)
        new_screen(s)
        check(letter_says(s, "and more"), "with the words that came after it was saved", [n[2] for n in s.d.nodes() if n[1] == "Letter"])
    finally: s.end()

@test()
def compositor_dies_at_the_postmark():
    """Ctrl+Enter, and within the .42 s of the postmark the compositor dies"""
    s = Screen("dies2", tray=False)
    try:
        letter_by_link(s, "Dies stamped", "sent and gone")
        time.sleep(1.5)
        s.ctrl_enter(); time.sleep(.1)
        screen_dies(s)
        got = until(lambda: ["sent"] in whole("Dies stamped", "sent and gone"), 3)
        note(f"sent before the program ended: {bool(got)}")
        if not got:
            new_screen(s)
            got = until(lambda: ["sent"] in whole("Dies stamped", "sent and gone"), 15)
        check(got, "what was sent is sent", (on_server("Dies stamped"), kept(s.home)))
    finally: s.end()

@test()
def a_keyring():
    """The real keyring and the program that has locked itself (src/sys/self.c): the passwords move there out of the file, and it finds them there again"""
    s = Screen("keyring")
    d = s.d
    where = lambda: subprocess.run([os.environ["SYS_SECRET_TOOL"], "search", "--all", "xdg:schema", "ge.fosta.Mail"], env=d.env, capture_output=True, text=True).stdout
    file = d.path("data/fosta/secrets/store")
    try:
        status = open(f"/proc/{s.p.pid}/status").read()
        check("NoNewPrivs:\t1" in status and "Seccomp:\t2" in status, "it has locked itself")
        check(os.path.exists(file), "a file without a keyring")
        open(d.path("password"), "w").write("test")
        d.start(["setpriv", "--bounding-set", "-all", "--inh-caps", "-all", "sh", "-c", 'exec "$0" --foreground --unlock --components=secrets <"$1"', os.environ["SYS_KEYRING"], d.path("password")], "keyring.log")
        if not until(lambda: d.has("org.freedesktop.secrets"), 8): raise RuntimeError("no keyring: " + open(d.path("keyring.log")).read())
        time.sleep(1)
        d.press("Settings"); d.press("Accounts", "page tab")
        d.press("Move them to the keyring", "button")
        check(until(lambda: not os.path.exists(file), 8), "the file is gone", os.listdir(d.path("data/fosta/secrets")))
        check("password" in where(), "they are in the keyring", where())
        check(d.stop(s.p, 15) == 0, "it ends well")
        s.p = d.fosta(); desk_until(d.windows, 10, "the window after a new start")  # or the one with the address may be the first, and stays
        letter_by_link(s, "Keyring", "sent with the password out of the keyring")
        s.ctrl_enter()
        check(until(lambda: any(w == ["sent"] for w, _ in on_server("Keyring")), 20), "after a new start it signs in with them", on_server("Keyring"))
    finally: s.end()

names = sys.argv[1:]
for n in names:
    if not any(n in fn.__name__ for fn, _ in kit.tests): sys.exit(f"no test is called {n}")
sys.exit(kit.run(["a_home"] + names if names else []))
