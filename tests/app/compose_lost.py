"""Letters while the disk is full or read-only, or the keyring is locked, with and
without a server. Each home has its data on a tmpfs of its own; run by compose_lost.sh."""
import os, shutil, subprocess, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/live")
sys.dont_write_bytecode = True
from kit import *
import kit

ana = Server("ana")
FULL, READ_ONLY, LOCKED = "Not saved: the disk is full", "Not saved: the disk cannot be written to", "Not saved: your keyring is locked"
base = [None]

def sh(*c): subprocess.run(c, check=True)
class Home(App):
    """A program with the account of ana; its data can be filled up, made read-only, or lose its keyring."""
    def __init__(self, name, **k):
        d = f"{DIR}/{name}/data"
        if not os.path.exists(d):
            shutil.copytree(base[0], f"{DIR}/{name}")
            os.rename(d, d + "-was")
            os.makedirs(d)
            sh("mount", "-t", "tmpfs", "-o", "size=12m", "none", d)
            shutil.copytree(d + "-was", d, dirs_exist_ok=True)
        self.data = d
        self.before(**k)
        super().__init__(name)
    def before(self, trouble=None):
        if trouble == READ_ONLY: sh("mount", "-o", "remount,bind,ro", self.data)
        if trouble == LOCKED: self.lock()
    def lock(self):  # what secret.c notes when something of ours lies in a keyring; none is running here
        with open(self.data + "/fosta/secrets/where", "w") as f: f.write("fosta-where 1 " + "0" * 32 + "\n" + "1" * 32 + " /login\n")
    def unlock(self): os.unlink(self.data + "/fosta/secrets/where")
    def fill(self):  # and keeps it full: what the program frees is taken at once
        self.full = True
        self.fill_once()
        def go():
            while self.full: self.fill_once(); time.sleep(0.02)
        self.filler = threading.Thread(target=go, daemon=True)
        self.filler.start()
    def fill_once(self):
        with open(self.data + "/filler", "ab", buffering=0) as f:
            for size in (1 << 16, 4096, 1):
                try:
                    while True: f.write(b"\0" * size)
                except OSError: pass
    def free(self):
        self.full = False
        self.filler.join()
        os.unlink(self.data + "/filler")
    def says(self, text): return self.tell(f'expect "{text}"')[0]
    def write(self, subject="Kept", words="These words must not be lost"):
        self.do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
    def alive(self): return self.p.poll() is None
    def ends(self, seconds=8): return until(lambda: not self.alive(), seconds)
    def ask_to_quit(self):
        try: self.tell("cmd quit")
        except (EOFError, BrokenPipeError): pass
    def finish(self):
        self.full = False
        if self.alive(): self.p.kill()
        self.p.wait()
        subprocess.run(["umount", "-l", self.data])
def letters(h): return [f for f in os.listdir(h.data + "/fosta/letters") if "." not in f] if os.path.isdir(h.data + "/fosta/letters") else []
def drafts(): return [d["subject"] for d in ana.emails(box=ana.box(role="drafts")["id"])]
def beka_has(subject): return any(d["subject"] == subject for d in Server("beka").emails())
def net(on):
    if on != net.on: server("start" if on else "stop")
    net.on = on
net.on = True
def offline(h): return until(lambda: h.model("none")["accounts"][0]["state"] != 0, 20)

@test()
def a_home():
    a = App("base")
    a.do('expect "Welcome to Fosta"')
    sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    a.quit()
    base[0] = f"{DIR}/base"

def start(name, trouble, online):
    net(online)
    h = Home(name, trouble=trouble if trouble != FULL else None)
    if online: until(lambda: h.model("none")["accounts"][0]["state"] == 0, 20)
    if trouble == FULL: h.fill()
    return h
CASES = {"full": FULL, "read_only": READ_ONLY, "locked": LOCKED}
def without_server(name, trouble):
    h = start("off-" + name, trouble, False)
    offline(h)
    h.write()
    never = [h.says("Saved") for _ in range(8)]
    check(not any(never), "never says that it is saved", never)
    check(h.says(trouble), "but why it is not")
    h.shot(f"lost-{name}")
    # Closing the letter
    h.do("key esc")
    check(h.says("Close without saving"), "closing asks"); h.shot(f"lost-{name}-close")
    h.do('click "Cancel" button', "wait 300", "check writing 1")
    check(not h.says("Kept in Drafts"), "and does not claim that it is kept")
    # Quitting
    h.ask_to_quit()
    check(h.alive() and h.says("Quit without saving"), "quitting asks"); h.shot(f"lost-{name}-quit")
    h.do('click "Cancel" button', "wait 300", "check writing 1")
    if h.alive() and trouble != READ_ONLY:
        h.free() if trouble == FULL else h.unlock()
        if trouble == LOCKED:
            h.do("key esc")
            check(h.says("Kept in Drafts"), "when the keyring is open closing works")
        else:
            check(until(lambda: h.says("Saved"), 14), "when there is room again it is saved by itself")
            check(letters(h), "and there is a file")
        h.ask_to_quit()
        check(h.ends(), "then the program ends without a question")
        h = Home("off-" + name)
        net(True)
        becomes(lambda: "Kept" in drafts(), "and the draft goes to the server when there is one", 40)
        ana.ask("Email/set", destroy=[d["id"] for d in ana.emails("Kept")])
        h.quit()
    else:
        h.ask_to_quit()
        h.says("Quit without saving")
        try: h.tell('click "Quit without saving" button')
        except (EOFError, BrokenPipeError): pass
        check(h.ends(), "there is a way out")
        check(h.p.returncode == 0, "a clean one", h.p.returncode)
    h.finish()
def with_server(name, trouble):
    h = start("on-" + name, trouble, True)
    h.write(f"Online {name}")
    lied = False
    t = time.time()
    while time.time() < t + 10 and not lied:
        said, there = h.says("Saved"), f"Online {name}" in drafts()
        if said:
            lied = not there
            break
    check(said and not lied, "says saved, and only when the server has it", (said, there))
    h.do("type , and more")
    h.do("key esc")
    check(until(lambda: h.tell("check writing 0")[0], 6), "closes by itself") or h.shot(f"online-{name}")
    e = until(lambda: next((d for d in ana.emails(f"Online {name}", full=True) if "and more" in str(d["bodyValues"])), None), 3)
    check(e, "the server has the last words")
    h.write(f"Quit {name}")
    h.ask_to_quit()
    check(h.ends(10), "quitting right after typing ends the program")
    check(until(lambda: f"Quit {name}" in drafts(), 3), "and the server has the letter", drafts())
    h.finish()
@test()
def kept_offline():
    """Nothing is wrong but the connection: closed, quit, started again."""
    h = start("plain", None, False)
    h.write("Plain draft")
    check(h.says("Saved"), "it says saved"); check(letters(h), "and it is")
    h.do("key esc")
    check(h.says("Kept in Drafts") and h.tell("check writing 0")[0], "closes")
    h.ask_to_quit()
    check(h.ends(), "quits")
    h = Home("plain")
    becomes(lambda: h.email("Plain draft"), "the draft is there at the next start, still without a server", 5)
    net(True)
    becomes(lambda: "Plain draft" in drafts(), "and goes to the server when there is one", 40)
    h.quit(); h.finish()

@test()
def before_the_first_account():
    """A letter without an account goes nowhere, and is nowhere else: it stays, over a restart as well (2)."""
    a = App("nobody")
    a.do('expect "Welcome to Fosta"')
    a.p.stdin.write(b"quit\n"); a.p.wait(20)
    home = a.home
    env = {**os.environ, "HOME": home, "FOSTA_HOME_OK": "1", "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config",
           "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    def go(script, *more):
        with open(home + "/script.txt", "w") as f: f.write(script)
        p = subprocess.run([os.environ["PROGRAM"], "--headless", "-", *more], input=script + "\nquit\n", capture_output=True, text=True, env=env, timeout=60)
        return p.returncode, [l for l in p.stdout.splitlines() if l.startswith("bad")], p.stderr[-500:]
    where = home + "/data/fosta/letters"
    count = lambda: len([f for f in os.listdir(where) if "." not in f]) if os.path.isdir(where) else 0
    r = go("wait 1500", "mailto:beka@example.org?subject=Early&body=Written%20too%20early")
    check(r[0] == 0 and not r[1], "a letter begun by a link, and the program ends", r)
    check(count() == 1, "it waits on the disk", count())
    net(True)
    a = App("nobody")
    sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "the first account", 20)
    # Behind that page nothing takes a key, and none of them goes into the letter; nor does what is pressed as the page goes
    a.do("wait 1000", "type stray keys", "key ctrl+enter", "wait 200", "type more", "wait 300"); check(a.tell('expect "Open the inbox"')[0], "the page still stands")
    a.do('click "Open the inbox"', "type z"); a.do("wait 1500", "check writing 1", 'expect "The letter you were writing is back."')
    a.shot("lost-early")
    w = json.loads(a.tell("writing")[1]); check([(x["subject"], x["text"].strip()) for x in w] == [("Early", "Written too early")], "it lies open with its words, and no key that was meant for something else", w)
    a.do('click "Letter" text', "type .", "wait 300"); w = json.loads(a.tell("writing")[1]); check("." in w[0]["text"], "a click, and it takes them", w); a.do("key esc")
    becomes(lambda: "Early" in drafts(), "and is an ordinary draft now", 10)
    a.quit()

@test()
def two_letters():
    """Each letter that would be lost is asked about; taking one back takes all back. (Their own windows: tests/test_compose.c.)"""
    h = start("two", FULL, False)
    offline(h)
    h.write("One"); h.write("Two")
    h.do("wait 500"); h.ask_to_quit()
    check(h.says("Quit without saving"), "quitting asks about the first")
    h.do('click "Quit without saving" button', "wait 500")
    check(h.alive() and h.says("Quit without saving"), "and then about the second")
    h.do('click "Cancel" button', "wait 300", "check writing 2"); h.ask_to_quit()
    h.do("wait 300", 'click "Quit without saving" button', "wait 500")
    check(h.alive() and h.says("Quit without saving"), "after that about both again")
    try: h.tell('click "Quit without saving" button')
    except (EOFError, BrokenPipeError): pass
    check(h.ends(), "then it ends"); check(h.p.returncode == 0, "well", h.p.returncode)
    h.finish()

@test()
def sent_with_a_full_disk():
    """Sent, but neither gone nor on the disk."""
    h = start("sent", FULL, False)
    offline(h)
    with open(DIR + "/long.txt", "w") as f: f.write("Many words that need room on the disk. " * 500)  # more than the last page of a file has left
    h.write("Posted"); h.do(f"clip text/plain {DIR}/long.txt", "key ctrl+v", "wait 300", "key ctrl+enter")
    check(h.says("The letter was not sent") and not h.says("Sent to") and not h.says("Will be sent"), "it is not called sent"); h.shot("lost-sent")
    h.do('click "Keep writing"', "wait 300", "check writing 1")
    h.free()
    check(until(lambda: h.says("Saved"), 14), "with room again it is saved")
    h.do("key ctrl+enter", "wait 1200", "check writing 0")
    h.ask_to_quit(); check(h.ends(), "sent and quit")
    h = Home("sent"); net(True)
    check(until(lambda: ana.where("Posted") == ["sent"], 40), "and it goes when there is a server", ana.where("Posted"))
    h.finish()

@test()
def sent_into_a_dead_line():
    """The server has stopped answering, but nobody knows yet; the disk is full. Sent, then quit. There is room for the order (local.log
    keeps some), so the program need not ask (139): but then the letter goes at the next start, and arrives once."""
    subject = "Into the void"
    h = start("dead", FULL, True)
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    h.write(subject)
    until(lambda: subject in drafts(), 8)
    os.kill(pid, signal.SIGSTOP)
    try:
        h.do("key ctrl+enter", "wait 1000", "check writing 0")
        h.ask_to_quit()
        check(h.ends(12), "it ends without a question")
    finally:
        os.kill(pid, signal.SIGCONT)
    h.full = False
    h.filler.join()
    os.unlink(h.data + "/filler")
    time.sleep(3)  # what the server had still in its ears
    arrived = lambda: [d for d in Server("beka").emails() if d["subject"] == subject]
    check(not arrived(), "nothing has gone yet", len(arrived()))
    again = Home("dead")
    check(until(lambda: ana.where(subject) == ["sent"], 40), "at the next start it goes", ana.where(subject))
    check(until(lambda: len(arrived()) == 1, 20), "and arrives", len(arrived()))
    time.sleep(8)
    check(len(arrived()) == 1 and ana.where(subject) == ["sent"], "once", (len(arrived()), ana.where(subject)))
    check(again.tell("check writing 0")[0], "and does not lie open as well")
    again.ask_to_quit(); check(again.ends(), "and the program ends without a question")
    again.finish()

LONG = "Many words that need room on the disk. " * 40000  # 1.5 MB: more than local.log keeps in reserve
def too_long_for_the_room(quits):
    """The same with a letter that does not fit there: neither gone nor kept. So quitting asks (139), and whatever is answered nothing is lost"""
    name, subject = ("dead-long-quits", "Long and let go") if quits else ("dead-long", "Long and taken back")
    text = lambda d: "".join(v["value"] for v in d["bodyValues"].values())
    whole = lambda role: [d for d in ana.emails(box=ana.box(role=role)["id"], full=True) if d["subject"] == subject and text(d).count("Many words") >= 40000]
    h = start(name, FULL, True)
    with open(os.environ["DIR"] + "/pid") as f: pid = int(f.read())
    with open(DIR + "/longer.txt", "w") as f: f.write(LONG)
    h.write(subject)
    h.do(f"clip text/plain {DIR}/longer.txt", "key ctrl+v", "wait 1500")
    check(until(lambda: whole("drafts"), 40), "the server has all of the draft")
    os.kill(pid, signal.SIGSTOP)
    try:
        h.do("key ctrl+enter", "wait 1500")
        note(f"called sent: {h.says('Sent to')}, still open: {h.tell('check writing 1')[0]}")
        h.ask_to_quit()
        check(not h.ends(1) and until(lambda: h.alive() and h.says("Quit without saving"), 10), "quitting asks"); h.shot("lost-long")
        if quits:
            try: h.tell('click "Quit without saving" button')
            except (EOFError, BrokenPipeError): pass
            check(h.ends(15), "then it ends")
        else:
            h.do('click "Cancel" button', "wait 300")
            check(h.alive(), "and can be taken back")
    finally:
        os.kill(pid, signal.SIGCONT)
    arrived = lambda: [d for d in Server("beka").emails(full=True) if d["subject"] == subject]
    if quits:
        h.free()
        h = Home(name)
        time.sleep(8)
        n, kept, sent = len(arrived()), len(whole("drafts")), len(whole("sent"))
        note(f"after the next start: arrived {n}, whole in Drafts {kept}, whole in Sent {sent}, open {h.tell('check writing 1')[0]}")
        check((n == 1 and sent == 1) or (n == 0 and kept == 1), "every word is there, in one place", (n, kept, sent))
    else:
        # Nothing goes before the disk knows that it was tried, or the next run might send it twice (1126, disk_knows): a letter longer than the room put by waits, and it is said
        check(until(lambda: h.says("The disk is full. Letters wait here until there is room on it."), 20), "the server answers again, and it is said why the letter waits"); h.shot("lost-long-waits")
        time.sleep(45); check(not arrived() and not whole("sent") and whole("drafts"), "as long as the disk is full it stays where it is", (len(arrived()), len(whole("sent")), len(whole("drafts"))))
        h.free(); sh("mount", "-t", "tmpfs", "-o", "remount,size=64m", "none", h.data) # what waits for the disk has several versions of it, and is larger than the 12 MB of this one
        check(until(lambda: len(arrived()) == 1, 60), "with room again it goes by itself", len(arrived()))
        time.sleep(8)
        check(len(arrived()) == 1 and text(arrived()[0]).count("Many words") >= 40000 and len(whole("sent")) == 1, "once, and whole", (len(arrived()), len(whole("sent"))))
        h.ask_to_quit(); check(h.ends(), "and the program ends without a question")
    h.finish()
@test()
def too_long_and_cancel(): too_long_for_the_room(False)
@test()
def too_long_and_quit(): too_long_for_the_room(True)

def reply_to(h, subject):
    """A letter from beka, opened in the program, and the first words of a reply to it"""
    deliver("ana", subject, frm="Beka <beka@example.org>", mail_from="beka@example.org")
    until(lambda: h.email(subject), 10)
    h.do(f'click "Beka, {subject}"', "wait 600", "cmd reply", "wait 400", "type First words")
def after_a_crash(name, offline_too):
    """The letter that comes back still answers the same one, and goes on with the draft that is there already (142)."""
    h = start("crash-" + name, None, True)
    subject = f"Question {name}"
    reply_to(h, subject)
    mine = lambda: [d for d in ana.emails(box=ana.box(role="drafts")["id"], full=True) if d["subject"] == "Re: " + subject]
    becomes(lambda: len(mine()) == 1, "the draft is on the server", 8)
    if offline_too:
        net(False); offline(h)
    h.do("type , more words", "wait 1500")
    if not offline_too: until(lambda: "more words" in str([d["bodyValues"] for d in mine()]), 5) # it may be replaced just between two questions
    h.do("wait 500")
    h.kill()
    h = Home("crash-" + name)
    becomes(lambda: h.tell("check writing 1")[0], "it comes back after the crash")
    h.do("wait 700"); h.shot("crash-" + name)
    check(h.says("Reply to Beka"), "and says whom it answers")
    here = [e for e in h.emails("Re: " + subject) if "draft" in e["flags"]]
    check(len(here) == 1, "there is one draft here, not two", here)
    if offline_too: net(True)
    h.do('click "Letter" text', "key ctrl+end", "type , last words")
    becomes(lambda: "last words" in str([d["bodyValues"] for d in mine()]), "written on, it goes to the server", 40)
    time.sleep(2)
    d = mine()
    asked = ana.emails(subject)[0]
    check(len(d) == 1, "one draft there, too", [(x["id"], x["bodyValues"]) for x in d])
    check(d and d[-1]["inReplyTo"] == asked["messageId"], "which answers the letter it answered", d and d[-1]["inReplyTo"])
    h.do("key ctrl+enter")
    becomes(lambda: "$answered" in ana.keywords(subject), "sent, the letter is marked as answered", 20)
    check(ana.emails("Re: " + subject)[-1]["threadId"] == asked["threadId"], "and both are one conversation")
    check(not mine(), "no draft is left", mine())
    h.quit(); h.finish()
@test()
def after_a_crash_online(): after_a_crash("online", False)
@test()
def after_a_crash_offline(): after_a_crash("offline", True)

@test()
def more_than_the_server_takes():
    """What the server allows is known: over it Send says so and there is no way to send it all the same (179)."""
    h = start("large", None, True)
    caps = ana.session["accounts"][ana.id]["accountCapabilities"]["urn:ietf:params:jmap:mail"]
    most, one = caps["maxSizeAttachmentsPerEmail"], ana.session["capabilities"]["urn:ietf:params:jmap:core"]["maxSizeUpload"]
    note(f"all files of a letter: {most}, one file: {one}")
    n = min(most, one) + 1000000
    with open(DIR + "/poster.pdf", "wb") as f: f.truncate(n)
    h.write("Poster")
    h.do(f'drop "Letter" {DIR}/poster.pdf', "wait 1000", "key ctrl+enter")
    check(h.says("The files are too large") or h.says("“poster.pdf” could not be uploaded"), "it says why"); h.shot("lost-large")
    check(h.says("The files are too large"), "in the words of the limit")
    check(not h.says("Send anyway"), "and does not offer to send it")
    h.do('click "Keep writing" button', "wait 300", "check writing 1")
    check(not beka_has("Poster"), "nothing went")
    h.finish()

@test()
def secret_only_when_it_is():
    """Encrypt is switched on, and an open version lies on the server: nothing says that all is well until it is gone (243)."""
    h = start("secret", None, True)
    h.do("cmd compose", "wait 300", 'click "Subject"', "type Not for all", 'click "Letter" text', "type open words")
    becomes(lambda: "Not for all" in drafts(), "the open version is on the server", 12)
    net(False); offline(h)
    h.do('click "More" button', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 300")
    check(h.says("An unencrypted copy may still be on the server"), "without a connection it says so"); h.shot("secret-offline")
    check(not h.says("Saved on this computer") and not h.says("Kept on this computer"), "and not that all is well")
    h.do("key esc"); check(not h.says("Kept on this computer"), "nor when it is put aside"); h.shot("secret-aside")
    h.kill()
    h = Home("secret")
    h.do("wait 1500", 'click "Not for all" tab', "wait 300")
    check(h.says("An unencrypted copy may still be on the server"), "nor after a crash")
    net(True)
    becomes(lambda: "Not for all" not in drafts(), "with the connection it goes", 40)
    becomes(lambda: h.says("Saved on this computer"), "and only then all is well", 60); h.shot("secret-done")
    check("Not for all" not in drafts(), "really")
    h.quit(); h.finish()

@test()
def sent_without_a_line():
    """The disk has it, the line is dead: it is not called sent, it can be taken back long after, and it goes when there is a line (250)."""
    h = start("line", None, False)
    offline(h)
    h.write("Waits here"); h.do("wait 1200", "key ctrl+enter")
    check(h.says("Will be sent when you are online"), "it says when it goes"); h.shot("sent-offline")
    check(not h.says("Sent to"), "and does not call it sent")
    h.do("wait 5000", "key ctrl+z", "wait 500", "check writing 1")
    h.do("key ctrl+enter", "wait 900", "check writing 0")
    net(True); began = time.time()
    becomes(lambda: ana.where("Waits here") == ["sent"], "with a line it goes, once", 100) # it looks for the line once a minute at the latest
    note(f"it went after {time.time() - began:.0f} s")
    check(len([d for d in ana.emails("Waits here")]) == 1, "and there is one of it", ana.emails("Waits here"))
    h.quit(); h.finish()

for n, t in CASES.items():
    for f in (with_server, without_server):
        def one(f=f, n=n, t=t): f(n, t)
        one.__name__ = f"{f.__name__}_{n}"
        test()(one)

names = sys.argv[1:]
for n in names:  # a name that is no longer there must not look like a test that holds
    if not any(n in fn.__name__ for fn, _ in kit.tests): sys.exit(f"no test is called {n}")
code = kit.run(["a_home"] + names if names else [])
sys.exit(code)
