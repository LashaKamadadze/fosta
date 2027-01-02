"""The same drafts on two computers, each with a line of its own that can be cut, held or slow; a tally of every word that was
typed, which has to be somewhere afterwards. Found by "chaos" for 282 and 284.
  RUN=desks.py tests/app/withdraw.sh [part of a test's name ... | random:SEED:ROUNDS:STEPS | narrow:SEED:ROUNDS:STEPS | files:SEED:ROUNDS:STEPS]"""
import sys
sys.dont_write_bytecode = True
import os, random, signal, socket, subprocess, threading, time
if sys.argv[1:2] != ["inside"]:
    import kit
    from kit import *

PORTS = (18080, 18443)

# Each computer has a network of its own (a namespace), in which the server's ports are answered by a forwarder; it hands what comes to
# the Line of this computer over a socket in the file system. So nothing can go past the line. This half runs in there, as WRAP:
#   desks.py inside PATH program ...
def inside(path, args):
    import ctypes
    die = lambda: ctypes.CDLL(None).prctl(1, signal.SIGKILL)
    die()
    subprocess.run(["ip", "link", "set", "lo", "up"], check=True)
    def pump(a, b):
        try:
            while d := a.recv(65536): b.sendall(d)
        except OSError: pass
        for s in (a, b):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass
    def serve(port):
        l = socket.socket(); l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); l.bind(("127.0.0.1", port)); l.listen(64)
        while True:
            c, _ = l.accept()
            u = socket.socket(socket.AF_UNIX)
            try: u.connect(path); u.sendall(f"{port:05d}".encode())
            except OSError: c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b"\1\0\0\0\0\0\0\0"); c.close(); continue
            for x, y in ((c, u), (u, c)): threading.Thread(target=pump, args=(x, y), daemon=True).start()
    for port in PORTS: threading.Thread(target=serve, args=(port,), daemon=True).start()
    time.sleep(.1)
    p = subprocess.Popen(args, preexec_fn=die)
    signal.signal(signal.SIGTERM, lambda *_: p.send_signal(signal.SIGTERM))
    code = p.wait()
    os._exit(code if code >= 0 else 128 - code)

if sys.argv[1:2] == ["inside"]: inside(sys.argv[2], sys.argv[3:])
ana, beka = Server("ana"), Server("beka")

class Line(threading.Thread):
    """Between one computer and the server. how: on, cut (nobody there), held (nothing passes), seconds of delay, deaf (what the program says arrives, what the
    server answers is lost), a number of bytes of the answers that still pass before the connection breaks,
    or (n, seconds): it breaks so long after the n-th thing that the program says, while the server is still at it;
    (n, seconds, True): and nothing that the server answers to it arrives"""
    def __init__(self, name):
        super().__init__(daemon=True)
        self.path, self.how, self.pairs, self.bytes = f"{DIR}/line-{name}", "on", [], 0
        self.s = socket.socket(socket.AF_UNIX); self.s.bind(self.path); self.s.listen(64)
        self.start()
    def run(self):
        while True:
            c, _ = self.s.accept()
            try:
                if self.how == "cut": raise OSError
                port = int(c.recv(5, socket.MSG_WAITALL)); o = socket.create_connection(("127.0.0.1", port), 5); o.settimeout(None)
            except (OSError, ValueError): c.close(); continue
            self.pairs.append((c, o))
            for a, b in ((c, o), (o, c)): threading.Thread(target=self.pump, args=(a, b, a is o), daemon=True).start()
    def pump(self, a, b, answers):
        try:
            while d := a.recv(65536):
                if answers and self.how == "deaf": continue
                if answers and type(self.how) is int:
                    n, self.how = self.how, max(0, self.how - len(d))
                    b.sendall(d[:n])
                    if n < len(d): self.set("cut"); break
                    continue
                if not answers and type(self.how) is tuple:
                    n, after, *lost = self.how
                    if n > 1: self.how = (n - 1, after, *lost)
                    elif lost: self.how = "deaf"
                    b.sendall(d)
                    if n > 1: continue
                    time.sleep(after); self.set("cut"); break
                while self.how == "held": time.sleep(.02)
                if self.how == "cut": break
                if isinstance(self.how, float): time.sleep(self.how)
                self.bytes += len(d)
                b.sendall(d)
        except OSError: pass
        for s in (a, b):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass
    def set(self, how):
        self.how = how
        if how != "cut": return
        for p in self.pairs:
            for s in p:
                try: s.shutdown(socket.SHUT_RDWR)
                except OSError: pass
        self.pairs = []

class Desk:
    """One computer: its home, its line, the program when it runs"""
    def __init__(self, name):
        self.name, self.line, self.a = name, Line(name), None
        a = App(name)
        a.do('expect "Welcome to Fosta"'); sign_in(a, "ana")
        becomes(lambda: a.tell('expect "Open the inbox"')[0], f"{name} is signed in", 20)
        a.do("wait 300", 'click "Open the inbox"', "wait 300"); a.quit()
        self.start()
    def start(self, wait=True):
        os.environ["WRAP"] = f"unshare -n --kill-child {sys.executable} -B {os.path.abspath(__file__)} inside {self.line.path}"
        try: self.a = App(self.name)
        finally: del os.environ["WRAP"]
        if wait: until(lambda: self.a.model("none")["accounts"][0]["state"] == 0, 15)
    def alive(self): return self.a.p.poll() is None
    def quit(self): self.a.quit()
    def kill(self): self.a.kill()
    def tell(self, *c): return self.a.tell(*c)
    def do(self, *c): return self.a.do(*c)
    def writing(self): # a program from before this command was there says "bad"
        ok, said = self.a.tell("writing")
        return json.loads(said) if ok else []
    def drafts(self, subject=None): return [e for e in self.a.emails(subject or "") if "draft" in e["flags"]]
    def front(self, text): # the text field of the letter in front; one that was put aside stands as a tab
        for w in self.writing() if not self.tell('click "Letter" text')[0] else ():
            if self.tell(f'click "{w["subject"]}" tab')[0]: self.tell("wait 400"); break
        word, taken = text.strip(), lambda: any(text.strip() in w["text"] for w in self.writing())
        self.do('click "Letter" text', "key ctrl+end", f"type {text}")
        if not self.writing() or taken(): return
        # A letter just opened takes no words until its looks are there, and says so after 0.4 s. Only then is it typed once more: a word that goes without that line is lost, and counts
        loading = lambda: self.tell('expect "The formatting and the pictures are still being loaded."')[0]
        if not until(loading, 1.5, .05): return
        if check(until(lambda: not loading(), 30), f"{self.name}: the letter is ready before '{word}'", self.writing()):
            note(f"{self.name}: '{word}' waited for the letter to be ready")
            self.do('click "Letter" text', "key ctrl+end", f"type {text}"); check(taken(), f"{self.name}: and then it takes '{word}'", self.writing())
    def open(self, words, seconds=10):
        """The draft with these words, as the server shows it; opened here by its id"""
        def one():
            jids = [e["id"] for e in drafts() if words in body(e)]
            return next((e for e in self.drafts() if e["jid"] in jids), None)
        e = until(one, seconds)
        if not check(e, f"{self.name} sees the draft with \"{words}\"", [(d["jid"], d["subject"]) for d in self.drafts()]): return None
        n = len(self.writing())
        self.tell(f"draft {e['id']}")
        until(lambda: len(self.writing()) > n or any(words in w["text"] for w in self.writing()), 8)
        return next((w for w in self.writing() if words in w["text"]), None)
    def close(self):
        for _ in range(6):
            if not self.writing(): return True
            self.tell("key esc"); self.tell("wait 300")
        return not self.writing()
    def quiet(self, seconds=20): return until(lambda: self.a.pending() == 0 and all(w["safe"] or w["encrypt"] for w in self.writing()), seconds)

def body(e): return " ".join(v.get("value", "") for v in e["bodyValues"].values())
def drafts(): return ana.emails(box=ana.box(role="drafts")["id"], full=True)
def words_there(): return " | ".join(body(e) for e in ana.emails(full=True))
def shown(): return [(e["id"], e["subject"], body(e)[:90], (e["messageId"] or [""])[0][-22:-12], [f["name"] for f in e["attachments"]]) for e in drafts()]
def missing(words, *desks):
    """The words that are neither on the server nor in a letter that lies open"""
    def lost():
        all_ = words_there() + " ".join(w["text"] for d in desks if d.alive() for w in d.writing())
        return [w for w in words if w not in all_]
    until(lambda: not lost(), 8)
    return lost()

A = B = None
@test()
def two_desks():
    global A, B
    A, B = Desk("left"), Desk("right")
    before = A.line.bytes
    A.do("wait 200"); deliver("ana", "Hello")
    t = time.time(); becomes(lambda: A.a.email("Hello") and B.a.email("Hello"), "both hear of a new letter", 40); note(f"after {time.time() - t:.1f} s")
    check(A.line.bytes > before, "over their own lines", (before, A.line.bytes))
    A.line.set("cut")
    becomes(lambda: A.a.model("none")["accounts"][0]["state"] != 0, "one can be cut off", 25)
    check(B.a.model("none")["accounts"][0]["state"] == 0, "alone")
    A.line.set("on")
    becomes(lambda: A.a.model("none")["accounts"][0]["state"] == 0, "and comes back", 40)

def clean():
    for d in (A, B):
        d.line.set("on")
        if not d.alive(): d.start()
        for _ in range(6):
            if not d.writing(): break
            d.tell("key esc"); d.tell("wait 200")
            if d.writing(): d.tell('click "Throw away" button'); d.tell("wait 200")
    for d in (A, B): d.quiet()  # what was changed without a line is still on its way, and would come after the mailbox was emptied
    ids = [e["id"] for e in ana.emails()]
    if ids: ana.ask("Email/set", destroy=ids)
    until(lambda: not A.drafts() and not B.drafts(), 15)
def begin(subject, words="begun", to="beka@example.org"):
    A.do("cmd go-inbox", "wait 100", "cmd compose", "wait 300", *([f"type {to}", "key enter"] if to else []), 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
    return becomes(lambda: any(e["subject"] == subject and words in body(e) for e in drafts()), "it is saved", 12)
def conflict(subject):
    """Two versions of one draft lie side by side: 'aleft' was typed on the left one, 'bright' on the right one"""
    clean()
    if not begin(subject): return False
    A.close()
    if not (A.open("begun") and B.open("begun")): return False
    B.front(" bright"); until(lambda: "bright" in words_there(), 12)
    A.front(" aleft"); until(lambda: "aleft" in words_there(), 12)
    for d in (A, B): d.quiet(); d.close()
    time.sleep(1)
    s = shown()
    return check(len(s) == 2 and not missing(["aleft", "bright"]), "two versions lie side by side", s)

def side_by_side(d, theirs, ours, again):
    if again: d.quit(); d.start()
    if not d.open(theirs): return
    d.front(" further"); becomes(lambda: "further" in words_there(), "it is saved", 12)
    d.quiet(); time.sleep(1.5)
    check(not missing([ours, theirs, "further"]), f"{d.name} goes on with the other one's version: its own is still there", (missing([ours, theirs, "further"]), shown()))
@test("284")
def the_other_version_is_opened():
    if conflict("Side"): side_by_side(A, "bright", "aleft", False)
@test("284")
def the_other_version_is_opened_later():
    if conflict("Side later"): side_by_side(A, "bright", "aleft", True)
@test("284")
def the_other_version_is_opened_on_the_right():
    if conflict("Side right"): side_by_side(B, "aleft", "bright", True)

@test("284")
def one_of_two_is_thrown_away():
    for again in (False, True):
        if not conflict(f"Bin {again}"): continue
        if again: A.quit(); A.start()
        if not A.open("bright"): continue
        A.do('click "Throw away" button'); time.sleep(16)
        check(not missing(["aleft"]), f"thrown away the other one's version{', in a later run' if again else ''}: ours, which was not open, is still there", shown())
        check("bright" not in words_there(), "and that one has gone", shown())
@test("284")
def one_of_two_is_sent():
    for again in (False, True):
        if not conflict(f"Post {again}"): continue
        if again: A.quit(); A.start()
        if not A.open("bright"): continue
        A.do("key ctrl+enter"); until(lambda: beka and any("bright" in body(e) and "$draft" not in e["keywords"] for e in ana.emails(full=True)), 15)
        A.quiet(); time.sleep(2)
        check(not missing(["aleft", "bright"]), f"sent the other one's version{', in a later run' if again else ''}: ours is still there", (missing(["aleft", "bright"]), shown()))

@test("282")
def opened_while_the_other_one_writes():
    """The right computer opens the draft again and again while a new version is saved on the left every second: never without its words, never saved over what it has not read"""
    clean()
    if not begin("Moving", "first"): return
    typed, bad, opened = ["first"], [], 0
    for i in range(24):
        w = f"mov{i:02d}"
        A.front(f" {w}"); typed.append(w)
        A.do("wait 900" if i % 3 else "wait 100")
        d = next((e for e in B.drafts("Moving")), None)
        if not d: continue
        B.tell(f"draft {d['id']}"); B.tell("wait 300")
        for l in B.writing():
            opened += 1
            if "first" not in l["text"]: bad.append((i, l)); B.a.shot(f"desks-empty-{i}")
        if i % 6 == 5 and B.writing():
            B.front(f" rig{i:02d}"); typed.append(f"rig{i:02d}"); B.do("wait 1500")
        B.close()
    note(f"opened {opened} times")
    check(opened > 8, "it could be opened"); check(not bad, "never without its words", bad[:3])
    A.quiet(); B.quiet(); time.sleep(2)
    check(not missing(typed, A, B), "every word is somewhere", (missing(typed, A, B), shown()))

@test("282")
def opened_on_a_slow_line():
    """The words of the draft come late, or not at all"""
    clean()
    if not begin("Slow", "the work of a whole day"): return
    A.close(); B.quit(); B.start()
    until(lambda: B.drafts("Slow"), 10)
    for how in (1.5, "held"):
        B.line.set(how)
        d = B.drafts("Slow")[0]
        B.tell(f"draft {d['id']}")
        B.a.shot("desks-slow")
        for l in B.writing(): check("whole day" in l["text"], f"line {how}: not open without its words", l)
        n = len(B.writing())
        B.tell("type xyz")
        B.tell("wait 7000")
        for l in B.writing(): check("whole day" in l["text"], f"line {how}: not open without its words later", l)
        B.line.set("on"); B.tell("wait 2000"); B.close(); B.quit(); B.start(); until(lambda: B.drafts("Slow"), 10)
    check(not missing(["the work of a whole day"]), "nothing is lost", shown())

def offline(d):
    d.line.set("cut")
    return until(lambda: d.a.model("none")["accounts"][0]["state"] != 0, 40)
def both_open(subject, words="begun", to="beka@example.org"):
    clean()
    if not begin(subject, words, to): return False
    A.close()
    return A.open(words) and B.open(words)
def files_there(): return {f["name"]: f["size"] for e in ana.emails(full=True) for f in e["attachments"]}

@test("284")
def both_without_a_line():
    """Both write on without a connection, close, are started again there, and come back one after the other"""
    for first in (0, 1):
        if not both_open(f"Offline {first}"): continue
        note(f"seen to be offline: {bool(offline(A))} {bool(offline(B))}")
        A.front(" aone"); B.front(" bone"); time.sleep(3)
        A.front(" atwo"); B.front(" btwo"); time.sleep(3)
        A.close(); B.close()
        for d in (A, B): d.quit(); d.start(False); time.sleep(1.5)
        for d, w in ((A, "athree"), (B, "bthree")):
            l = next(iter(d.drafts(f"Offline {first}")), None)
            if check(l, f"{d.name}: the draft is there without a line"):
                d.tell(f"draft {l['id']}"); time.sleep(1)
                check(any(d.name[0] == "l" and "atwo" in x["text"] or "btwo" in x["text"] for x in d.writing()), f"{d.name}: with what was typed last", d.writing())
                d.front(f" {w}"); time.sleep(3)
        for d in ((A, B) if first == 0 else (B, A)): d.line.set("on"); d.quiet(60); time.sleep(3)
        want = ["begun", "aone", "atwo", "athree", "bone", "btwo", "bthree"]
        check(not missing(want), f"{'left' if first == 0 else 'right'} back first: every word is on the server", (missing(want), shown()))

@test("284")
def attachments_on_both():
    """A draft with a file, open on both: the version that holds the file is replaced on one, then the other one saves"""
    clean()
    with open(f"{DIR}/plan.bin", "wb") as f: f.write(os.urandom(300000))
    with open(f"{DIR}/photo.bin", "wb") as f: f.write(os.urandom(200000))
    if not begin("Files", "begun"): return
    A.do(f'drop "Letter" text {DIR}/plan.bin')
    if not check(until(lambda: files_there().get("plan.bin") == 300000, 15), "the draft with its file is saved", files_there()): return
    A.quiet(); A.close()
    if not (A.open("begun") and B.open("begun")): return
    A.front(" aleft"); until(lambda: "aleft" in words_there(), 12); A.quiet(); time.sleep(2)
    B.front(" bright"); until(lambda: "bright" in words_there(), 20)
    check(not missing(["aleft", "bright"]), "the words of both are there", shown())
    v = [e for e in drafts() if "bright" in body(e)]
    check(v and [(f["name"], f["size"]) for f in v[0]["attachments"]] == [("plan.bin", 300000)], "and the right one's still has the file", (shown(), B.writing()))
    if v and v[0]["attachments"]: check(ana.blob(v[0]["attachments"][0]["blobId"], "plan.bin") == open(f"{DIR}/plan.bin", "rb").read(), "byte for byte")
    B.do(f'drop "Letter" text {DIR}/photo.bin'); A.front(" amore")
    until(lambda: "photo.bin" in files_there() and "amore" in words_there(), 20); B.quiet(); A.quiet()
    check(files_there() == {"plan.bin": 300000, "photo.bin": 200000}, "a second file on the right, a word on the left", files_there())
    check(all(not w["file_error"] for d in (A, B) for w in d.writing()), "no letter complains", (A.writing(), B.writing()))

@test("284")
def encrypt_on_one_side():
    """Encrypt on the left: its words go from the server; what was typed on the right, and is open there, stays"""
    if not both_open("Sealed", to=None): return
    B.front(" bright"); until(lambda: "bright" in words_there(), 12); B.quiet()
    A.front(" aleft"); until(lambda: "aleft" in words_there(), 12); A.quiet()
    A.do('click "More" button', "wait 300", 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "wait 500"); A.a.shot("desks-encrypt")
    if not check(any(w["encrypt"] for w in A.writing()), "Encrypt is on", A.writing()): return
    until(lambda: "aleft" not in words_there(), 15); time.sleep(3)
    check("aleft" not in words_there(), "the left one's words are not on the server any more", shown())
    check(not missing(["bright"]), "the right one's are", shown())
    A.do("key esc"); A.front(" asecret"); B.front(" bmore"); until(lambda: "bmore" in words_there(), 12); time.sleep(3)
    check("asecret" not in words_there(), "nothing more of the left one goes there")
    check(not missing(["bright", "bmore", "aleft", "asecret"], A, B), "every word is somewhere", (missing(["bright", "bmore", "aleft", "asecret"], A, B), shown()))
    A.a.shot("desks-sealed"); A.quit(); A.start()
    check(until(lambda: any("asecret" in w["text"] and w["encrypt"] for w in A.writing()), 10), "the left one comes back in the next run, still to be encrypted", A.writing())

@test("284")
def sent_while_it_is_open_elsewhere():
    if not both_open("Gone out"): return
    B.front(" bright"); time.sleep(.4)
    A.front(" aleft"); A.do("key ctrl+enter")
    until(lambda: any("aleft" in body(e) and "$draft" not in e["keywords"] for e in ana.emails(full=True)), 20)
    time.sleep(3); B.front(" bmore"); until(lambda: "bmore" in words_there(), 12); B.quiet()
    check(not missing(["aleft", "bright", "bmore"]), "sent on the left; what is typed on the right stays a draft", (missing(["aleft", "bright", "bmore"]), shown()))
    B.do("key ctrl+enter"); time.sleep(6)
    sent = [body(e) for e in ana.emails(full=True) if "$draft" not in e["keywords"]]
    check(len(sent) == 2 and any("bmore" in x for x in sent), "and can be sent as well", sent)
    check(not drafts(), "no draft is left", shown())

@test("284")
def thrown_away_while_it_is_open_elsewhere():
    for late in (False, True):
        if not both_open(f"Away {late}"): continue
        if not late: B.front(" bright"); until(lambda: "bright" in words_there(), 12)
        A.do('click "Throw away" button')
        if late: time.sleep(14)
        B.front(" bmore"); until(lambda: "bmore" in words_there(), 12); time.sleep(16)
        B.quiet()
        want = ["begun", "bmore"] + ([] if late else ["bright"])
        check(not missing(want), f"thrown away on the left {'before' if late else 'after'} a word was typed on the right: that stays", (missing(want), shown()))

@test("284")
def killed_in_between():
    """Killed at any moment of saving, on either side, while the other one writes. A word counts as lost when it was on the disk or on the
    server when the program died, or had been standing for two seconds"""
    r = random.Random(7)
    if not both_open("Killed"): return
    must, stands = ["begun"], {A: [], B: []}  # stands: (word, since when) not known to be saved
    for i in range(16):
        d, o = (A, B) if i % 2 else (B, A)
        w, v = f"kil{i:02d}", f"oth{i:02d}"
        d.front(f" {w}"); stands[d].append((w, time.time())); o.front(f" {v}"); stands[o].append((v, time.time()))
        pause = r.choice((.05, .3, .9, 1.1, 1.3, 1.6, 2.2, 3))
        time.sleep(pause)
        text = [x["text"][-60:] for x in d.writing()]
        d.kill(); now = time.time()
        must += [x for x, t in stands[d] if now - t > 2]; stands[d] = []
        files = [f for f in os.listdir(f"{DIR}/{d.name}/data/fosta/letters") if "." not in f] if os.path.isdir(f"{DIR}/{d.name}/data/fosta/letters") else []
        d.start(); until(lambda: d.writing(), 4)
        back = [x["text"][-60:] for x in d.writing()]
        lost = missing(must, A, B)
        note(f"{i} {d.name} killed after {pause}: had {text}, {len(files)} files, came back with {back}{', LOST ' + str(lost) if lost else ''}")
        if lost:
            note(str(shown())); d.a.shot(f"desks-killed-{i}")
            check(False, "every word that was saved is somewhere", lost); return
        if not d.writing(): d.open("begun")
    must += [x for l in stands.values() for x, _ in l]
    for d in (A, B): d.quiet(30)
    time.sleep(3)
    check(not missing(must, A, B), "every word that was saved is somewhere", (missing(must, A, B), shown(), A.writing(), B.writing()))
    note(f"drafts at the end: {len(shown())}")

@test("284")
def file_of_a_version_that_is_gone():
    """The version that holds the file is replaced on the left; the right one, still open with it, writes on, is closed, and started again"""
    clean()
    with open(f"{DIR}/plan.bin", "wb") as f: f.write(os.urandom(300000))
    if not begin("Plan", "begun"): return
    A.do(f'drop "Letter" text {DIR}/plan.bin')
    if not check(until(lambda: files_there().get("plan.bin") == 300000, 15), "the draft with its file is saved"): return
    A.quiet(); A.close()
    if not (A.open("begun") and B.open("begun")): return
    A.front(" aleft"); until(lambda: "aleft" in words_there(), 12); A.quiet(); time.sleep(2)
    B.front(" bright"); time.sleep(8)
    B.a.shot("desks-file-open")
    note(f"8 s later: said to be saved {B.tell('expect \"Saved\"')[0]}, on the server {'bright' in words_there()}, {B.writing()}")
    B.close(); B.a.shot("desks-file-closed")
    note(f"closed; pending {B.a.pending()}, drafts here {[(d['jid'], d['preview'][:40]) for d in B.drafts('Plan')]}, files {os.listdir(f'{DIR}/right/data/fosta/letters')}")
    time.sleep(40)
    note(f"40 s later: pending {B.a.pending()}, on the server {'bright' in words_there()}, error {B.a.model('none')['accounts'][0]['error']!r}, drafts here {[(d['jid'], d['preview'][:40]) for d in B.drafts('Plan')]}")
    B.a.shot("desks-file-later")
    B.quit(); B.start(); time.sleep(6)
    note(f"started again: writing {[w['text'] for w in B.writing()]}, drafts here {[(d['jid'], d['preview'][:40]) for d in B.drafts('Plan')]}, server {shown()}")
    B.a.shot("desks-file-again")
    check("bright" in words_there() or any("bright" in w["text"] for w in B.writing()) or any("bright" in d["preview"] for d in B.drafts("Plan")), "the words are somewhere", shown())

@test("284")
def one_without_a_line():
    clean()
    if not begin("Alone"): return
    A.close(); A.open("begun")
    t = time.time(); A.line.set("cut")
    A.front(" aone")
    for _ in range(12):
        time.sleep(4); note(f"{time.time() - t:.0f} s: state {A.a.model('none')['accounts'][0]['state']}, pending {A.a.pending()}, server has it: {'aone' in words_there()}, connections {len(A.line.pairs)}")
    A.close(); A.quit(); A.start(False); time.sleep(2)
    note(f"started without a line: state {A.a.model('none')['accounts'][0]['state']}, drafts {[(d['id'], d['jid'], d['body'], d['preview'][:40]) for d in A.drafts()]}, writing {A.writing()}")
    for d in A.drafts():
        A.tell(f"draft {d['id']}"); time.sleep(1)
        note(f"opened {d['jid']}: {[w['text'] for w in A.writing()]}"); A.a.shot(f"desks-alone-{d['id']}")
    A.line.set("on")

@test("303")
def file_and_saved_twice():
    """Nobody else writes: a draft with a file is opened in a later run, or on the other computer, and written on with pauses, so that it is saved more than once"""
    for who in ("the same computer, a later run", "the other computer"):
        clean()
        with open(f"{DIR}/plan.bin", "wb") as f: f.write(os.urandom(300000))
        if not begin("Twice", "begun"): continue
        A.do(f'drop "Letter" text {DIR}/plan.bin')
        if not check(until(lambda: files_there().get("plan.bin") == 300000, 15), "the draft with its file is saved"): continue
        A.quiet(); A.close(); A.quit(); A.start()
        d = A if who.startswith("the same") else B
        if not d.open("begun", 30): continue
        for w in ("one", "two", "three"):
            d.front(f" {w}"); got = until(lambda: w in words_there(), 12); time.sleep(1.5)
            check(got, f"{who}: '{w}' reaches the server", (d.writing(), d.a.model("none")["accounts"][0]["error"]))
        d.close(); time.sleep(1); d.quit(); d.start(); time.sleep(3); d.quiet()
        check(not missing(["begun", "one", "two", "three"], A, B), f"{who}: every word is there after another start", (missing(["begun", "one", "two", "three"], A, B), shown()))
        check(files_there().get("plan.bin") == 300000, f"{who}: and the file", files_there())

@test("291")
def killed_after_encrypt():
    """The program dies at any moment after the switch, with a disk that is good, hangs, fails, or is full: afterwards the letter comes back with Encrypt
    on, and no word of it goes to the server in the open. SLOW_SO: the shim of closing.sh"""
    slow, data = f"{DIR}/slow-disk", f"{DIR}/left/data"
    clean(); A.quit()
    os.rename(data, data + "-was"); os.makedirs(data)
    subprocess.run(["mount", "-t", "tmpfs", "-o", "size=24m", "none", data], check=True)
    subprocess.run(["cp", "-a", data + "-was/.", data], check=True)
    env = {"LD_PRELOAD": os.environ["SLOW_SO"], "SLOW_DISK": slow} if os.environ.get("SLOW_SO") else {}
    def start():
        os.environ.update(env)
        try: A.start()
        finally: [os.environ.pop(k, None) for k in env]
    def fill():
        with open(data + "/filler", "ab", buffering=0) as f:
            for size in (1 << 16, 4096, 1):
                try:
                    while True: f.write(b"\0" * size)
                except OSError: pass
    start(); r, bad = random.Random(5), []
    for i, (disk, pause) in enumerate([(d, p) for d in ("good", "hangs", "fails", "full") for p in (0, .01, .03, .08, .2, .6, 1.5, 4)]):
        if disk in ("hangs", "fails") and not env: continue
        w = f"open{i:02d}"
        if not begin(f"Seal {i}", w, None): break
        A.quiet(); time.sleep(.5)
        A.do('click "More" button', "wait 250", 'click "Sign and encrypt" menuitem', "wait 250")
        if disk == "full": fill()
        elif disk != "good":
            with open(slow, "w") as f: f.write("f" if disk == "fails" else "")
        try: A.a.p.stdin.write(b'click "Encrypt" switch\n')
        except OSError: pass
        time.sleep(.12 + pause); on = pause < .5 or any(x["encrypt"] for x in (A.writing() if not A.a.line(5) == "" else []))
        A.kill()
        for f in (slow, data + "/filler"):
            if os.path.exists(f): os.unlink(f)
        start(); until(lambda: A.writing(), 5); time.sleep(1)
        l = next((x for x in A.writing() if w in x["text"]), None)
        there = w in words_there()
        if l:
            A.front(f" sec{i:02d}"); time.sleep(3.5)
            leaked = f"sec{i:02d}" in words_there()
            said = l["encrypt"]
        else: leaked, said = None, None
        # Before the switch was taken in, all may be as it was: then the letter is an ordinary draft, on the server, and says so
        ok = l and ((said and not leaked) or (not said and pause < .1))
        if not ok or i % 4 == 0: note(f"{disk} disk, killed {pause} s after: back {bool(l)}, Encrypt {said}, the open one on the server {there}, new words leak {leaked}")
        if not ok: bad.append((disk, pause, l, there, leaked)); A.a.shot(f"desks-291-{i}")
        A.tell("key esc"); [A.tell('click "Throw away" button') for _ in A.writing()]
        ids = [e["id"] for e in ana.emails()]
        if ids: ana.ask("Email/set", destroy=ids)
        time.sleep(.5)
    check(not bad, "it always comes back secret", bad)
    A.quit(); subprocess.run(["umount", "-l", data]); os.rmdir(data); os.rename(data + "-was", data); A.start()

@test("303")
def pictures_and_passed_on_files():
    """A picture in the text, two files of the same name, a forwarded letter with a file whose original is deleted meanwhile, and one that is answered: each
    opened in a later run, saved several times, on both computers in turn"""
    shutil_png = open(TOP + "/tests/media/p2-8.png", "rb").read()
    def picture():
        begin("Kind picture"); A.do(f"clip image/png {TOP}/tests/media/p2-8.png", 'click "Letter" text', "key ctrl+end", "key ctrl+v", "wait 1500")
    def namesakes():
        begin("Kind namesakes")
        for n in (1, 2):
            os.makedirs(f"{DIR}/n{n}", exist_ok=True)
            with open(f"{DIR}/n{n}/same.bin", "wb") as f: f.write(os.urandom(50000))
            A.do(f'drop "Letter" text {DIR}/n{n}/same.bin', "wait 500")
    def forwarded():
        raw = b"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Original\r\nMessage-ID: <orig@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nbegun there\r\n--b\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=passed.bin\r\n\r\n" + b"x" * 40000 + b"\r\n--b--\r\n"
        deliver("ana", "Original", raw=raw); until(lambda: A.a.email("Original"), 15)
        A.do("cmd go-inbox", "wait 300", 'click "Outside, Original" listitem', "wait 800", "cmd forward", "wait 800", 'click "Letter" text', "type begun", "wait 2500")
        A.quiet(); ana.ask("Email/set", destroy=[ana.email("Original")["id"]])
    for name, make in (("picture", picture), ("namesakes", namesakes), ("forwarded", forwarded)):
        clean(); make()
        d0 = until(lambda: next((e for e in drafts() if "begun" in body(e) and (e["attachments"] or "cid:" in body(e))), None), 15)
        if not check(d0, f"{name}: the draft and its files are saved", shown()): A.a.shot(f"desks-kind-{name}"); continue
        want = sorted((f["name"] or "", f["size"]) for f in d0["attachments"]); typed = ["begun"]
        A.quiet(); A.close()
        for k, d in enumerate((A, B, A)):
            d.quit(); d.start()
            if not d.open(typed[-1], 30): break
            for j in range(2):
                w = f"k{k}{j}{name[:3]}"; d.front(f" {w}"); typed.append(w)
                got = until(lambda: w in words_there(), 12); time.sleep(1.2)
                check(got, f"{name}: {d.name}, '{w}' reaches the server", d.writing())
            d.quiet(); d.close(); time.sleep(.5)
        now = [e for e in drafts() if typed[-1] in body(e)]
        check(not missing(typed, A, B), f"{name}: every word", (missing(typed, A, B), shown()))
        check(len(now) == 1 and sorted((f["name"] or "", f["size"]) for f in now[0]["attachments"]) == want, f"{name}: and the files", (want, shown()))
        if now and name == "picture": check(any(ana.blob(f["blobId"]) == shutil_png for f in now[0]["attachments"]) or len(want) == 1, "the picture byte for byte")

@test("303")
def refused_for_as_long_as_it_takes():
    """The mailbox is full: every save is refused. The words stay here and in Drafts, over a restart and a crash, and go when there is room"""
    def quota(n):
        r = subprocess.run(["curl", "-sS", "-u", "admin:admin-secret", "-H", "Content-Type: application/json", "-X", "PATCH", f"{URL}/api/principal/ana", "-d",
                            json.dumps([{"action": "set", "field": "quota", "value": n}])], capture_output=True, text=True)
        return r.stdout[:200]
    clean()
    if not begin("Refused", "begun"): return
    note(quota(1000))
    try:
        for i, how in enumerate(("closed and ended", "killed", "ended with the letter open")):
            if not A.writing(): A.tell(f"draft {next(d['id'] for d in A.drafts('Refused'))}"); A.tell("wait 500")
            if not check(A.writing(), f"{how}: it can be opened", [(d['jid'], d['preview']) for d in A.drafts()]): A.a.shot(f"desks-refused-{i}"); break
            A.front(f" full{i}"); time.sleep(6)
            w = A.writing()
            note(f"{how}: on the server {f'full{i}' in words_there()}, says Saved {A.tell('expect ' + chr(34) + 'Saved' + chr(34))[0]}, trouble {[x.get('trouble') for x in w]}, account {A.a.model('none')['accounts'][0]['error']!r}, pending {A.a.pending()}")
            A.a.shot(f"desks-refused-{i}")
            if how.startswith("closed"): check(A.close(), "it closes"); A.quit()
            elif how == "killed": A.kill()
            else:
                try: A.tell("cmd quit")
                except (EOFError, BrokenPipeError): pass
                if not until(lambda: not A.alive(), 15): A.a.shot("desks-refused-ends"); check(False, "it ends"); A.kill()
            A.start(); time.sleep(3)
            here = " ".join(x["text"] for x in A.writing()) + " ".join(d["preview"] for d in A.drafts())
            check(all(f"full{k}" in here for k in range(i + 1)), f"{how}: the words are here after another start", (A.writing(), [(d["jid"], d["preview"]) for d in A.drafts()], shown()))
    finally: note(quota(2000000000))
    # Tried again 10, 40 and 160 s after one another (stays, jmap_send.c): on a slow machine the third pause may only just have begun
    t = time.time(); got = until(lambda: all(f"full{k}" in words_there() for k in range(3)), 200)
    check(got, "with room again all of it goes to the server", (shown(), A.a.pending(), A.writing()))
    note(f"after {time.time() - t:.0f} s")
    check(len(shown()) == 1, "as one draft", shown())

@test("262")
def numbers_after_a_kill():
    """Without a line things are made, a mailbox, a letter moved into it, a draft; killed at once, and the next run makes the next ones. With the line
    back each letter lies in its own mailbox and each draft has its own words"""
    for wait in (0, .05, .3, .9):
        clean(); N = 6; tag = f"n{int(wait * 100)}"
        for i in range(N): deliver("ana", f"Mover {tag}{i}")
        if not check(until(lambda: all(A.a.email(f"Mover {tag}{i}") for i in range(N)), 25), "the letters are here"): continue
        time.sleep(1); A.line.set("cut"); until(lambda: A.a.model("none")["accounts"][0]["state"] != 0, 30)
        for i in range(N):
            A.do(f'do box-new "ana@example.org::Shelf {tag}{i}"', f'do move "Mover {tag}{i}" ana@example.org/Shelf {tag}{i}')
            if i % 2: A.do("cmd compose", "wait 200", 'click "Subject"', f"type Draft {tag}{i}", 'click "Letter" text', f"type words{tag}{i}", "wait 1500")
            time.sleep(wait); A.kill(); A.start(False); until(lambda: i == N - 1 or A.a.email(f"Mover {tag}{i + 1}"), 30); time.sleep(.9)
        A.line.set("on"); A.quiet(60); A.close(); A.quiet(30); time.sleep(3)
        where = {i: ana.where(f"Mover {tag}{i}") for i in range(N)}
        made = [b["name"] for b in ana.boxes()]
        # What was done in the last moment before a kill may not have been written; but nothing lies where it was not put
        wrong = {i: w for i, w in where.items() if w not in (["inbox"], [f"Shelf {tag}{i}"])}
        check(not wrong, f"killed after {wait} s: no letter lies in another one's mailbox", (wrong, made))
        done = sum(w == [f"Shelf {tag}{i}"] for i, w in where.items())
        note(f"killed after {wait} s: {done} of {N} moved, mailboxes {sum(n.startswith('Shelf ' + tag) for n in made)}")
        if wait >= .3: check(done == N, f"killed after {wait} s: each in its own", where)
        d = {e["subject"]: body(e) for e in drafts()}
        for i in range(1, N, 2): check(f"words{tag}{i}" in d.get(f"Draft {tag}{i}", ""), f"draft {i} has its own words", d.get(f"Draft {tag}{i}"))
        check(len(set(made)) == len(made), "no mailbox twice", made)
        ana.ask("Mailbox/set", destroy=[b["id"] for b in ana.boxes() if b["name"].startswith("Shelf")], onDestroyRemoveEmails=True)

# ── At random, by seed ──────────────────────────────────────────
def session(seed, steps, narrow=False):
    """Two computers, up to three drafts, everything at any moment. The tally: a word has to be somewhere at the end unless somebody threw
    away the very letter it stood in, or the program was killed within two seconds of it. 'Saved' over a letter whose words are nowhere counts too"""
    r = random.Random(seed)
    must, stands, log, n = {}, {A: [], B: []}, [], 0  # must: word: the letter's text it was typed into
    if narrow: # two versions lie side by side from the first
        if not conflict("Letter 1"): return False
        n = 1; must.update({"aleft": "left", "bright": "right"})
    else: clean()
    if narrow == "files": # and each has a file of its own
        for d, w in ((A, "aleft"), (B, "bright")):
            if not d.open(w): return False
            with open(f"{DIR}/own-{d.name}.bin", "wb") as f: f.write(os.urandom(60000))
            d.do(f'drop "Letter" text {DIR}/own-{d.name}.bin'); d.quiet(); d.close()
    def say(x): log.append(f"{len(log):02d} {x}")
    def settle_(d):
        now = time.time()
        for w, t in stands[d]:
            if now - t > 2: must[w] = d.name
        stands[d] = [(w, t) for w, t in stands[d] if now - t <= 2]
    def everything(): return words_there() + " ".join(w["text"] for d in (A, B) if d.alive() for w in d.writing())
    def forgive(text): # what stood in a letter that a person threw away, and nowhere else
        for w in list(must):
            if w in text: must.pop(w)
        for d in (A, B): stands[d] = [(w, t) for w, t in stands[d] if w not in text]
    for i in range(steps):
        d = r.choice((A, B))
        settle_(A); settle_(B)
        open_ = d.writing()
        what = r.choices(("type", "new", "open", "close", "line", "wait", "kill", "quit", "bin", "send", "file"), (30, 0 if n else 9, 24, 16, 8, 14, 4, 5, 2, 0, 9 if narrow == "files" else 0) if narrow else (30, 5, 16, 9, 12, 12, 4, 4, 3, 2, 3))[0]
        if what == "type" and open_:
            w = f"w{seed % 100:02d}x{i:03d}"; d.tell('click "Letter" text'); d.tell("key ctrl+end"); d.tell(f"type  {w}")
            if any(w in l["text"] for l in d.writing()): stands[d].append((w, time.time()))
            say(f"{d.name} types {w}")
        elif what == "new" and len(open_) < 2 and len(d.drafts()) < 4:
            n += 1; d.tell("cmd compose"); d.tell("wait 250"); d.tell('click "Subject"'); d.tell(f"type Letter {n}"); d.tell('click "Letter" text'); d.tell(f"type new{seed % 100:02d}x{n}")
            stands[d].append((f"new{seed % 100:02d}x{n}", time.time())); say(f"{d.name} begins Letter {n}")
        elif what == "open" and len(open_) < (1 if narrow else 2) and d.drafts():
            e = r.choice(d.drafts()); d.tell(f"draft {e['id']}"); d.tell("wait 200")
            say(f"{d.name} opens {e['subject']} {e['jid']}: {[l['text'] for l in d.writing()]}")
        elif what == "close" and open_:
            d.tell("key esc"); d.tell("wait 200"); say(f"{d.name} closes, {len(d.writing())} open")
        elif what == "line":
            how = r.choice(("on", "on", "cut", "held", .15, .6)); d.line.set(how); say(f"{d.name}'s line: {how}")
        elif what == "wait":
            t = r.choice((.2, .7, 1.2, 2.5, 5)); time.sleep(t); say(f"{t} s")
        elif what == "kill":
            say(f"{d.name} killed with {[l['text'] for l in open_]}"); d.kill(); stands[d] = []; d.start(False); time.sleep(1.2); say(f"  back with {[l['text'] for l in d.writing()]}")
        elif what == "quit":
            say(f"{d.name} ends with {[l['text'] for l in open_]}")
            try: d.tell("cmd quit")
            except (EOFError, BrokenPipeError): pass
            if not until(lambda: not d.alive(), 12): d.a.shot(f"desks-ends-{seed}"); say("  it asks, or hangs"); d.kill()
            stands[d], keep = [], stands[d]
            for w, _ in keep: must[w] = d.name
            d.start(False); time.sleep(1.2); say(f"  back with {[l['text'] for l in d.writing()]}")
        elif what == "bin" and open_:
            before = d.writing(); d.tell('click "Throw away" button'); d.tell("wait 200"); after = [l["num"] for l in d.writing()]
            for l in before:
                if l["num"] not in after: forgive(l["text"]); say(f"{d.name} throws away {l['text']!r}")
        elif what == "send" and open_ and d.line.how != "cut":
            d.tell('click "To" text'); d.tell("type beka@example.org"); d.tell("key enter"); d.tell("key ctrl+enter"); d.tell("wait 700"); say(f"{d.name} sends, {len(d.writing())} open")
            d.tell("key esc")
        elif what == "file" and open_:
            with open(f"{DIR}/f{i}.bin", "wb") as f: f.write(os.urandom(r.choice((2000, 90000))))
            d.tell(f'drop "Letter" text {DIR}/f{i}.bin'); say(f"{d.name} attaches f{i}.bin")
        for l in d.writing(): # a letter that says "Saved" with a text that is empty although the draft has words
            if not l["text"].strip() and l["email"] and l["saved"]:
                e = next((x for x in d.drafts() if x["id"] == l["email"]), None)
                if e and e["preview"].strip(): say(f"  EMPTY: {l} {e}")
    for d in (A, B): settle_(d)
    for d in (A, B): must.update({w: d.name for w, _ in stands[d]}); d.line.set("on")
    for d in (A, B): d.quiet(60)
    for d in (A, B): d.close()
    for d in (A, B): d.quiet(60)
    # What lies only on one computer is there after another start, and goes to the server
    for d in (A, B): d.quit(); d.start()
    time.sleep(3)
    for d in (A, B): d.quiet(30)
    lost = missing(must, A, B)
    lost = [w for w in lost if not any(w in e["preview"] for d in (A, B) for e in d.drafts())]
    ok = check(not lost and not any("EMPTY" in x for x in log), f"seed {seed}: all {len(must)} words are somewhere", lost)
    if not ok:
        with open(f"{os.environ['SHOTS']}/desks-{seed}.log", "w") as f: f.write("\n".join(log) + f"\nLOST {[(w, must[w]) for w in lost]}\n" + "\n".join(map(str, shown())) + "\n")
    return ok

names = sys.argv[1:]
# random: many letters, files, sending. narrow: one letter, and its versions on both computers. files: the same with files
if names and names[0].startswith(("random:", "narrow:", "files:")):
    how, seed, rounds, steps = names[0].split(":")
    @test("random")
    def at_random():
        bad = 0
        for i in range(int(rounds)):
            t = time.time()
            try: ok = session(int(seed) + i, int(steps), how != "random" and how)
            except (EOFError, BrokenPipeError, TimeoutError) as e: ok = check(False, f"seed {int(seed) + i}: the program ended: {e}"); [d.start() for d in (A, B) if not d.alive()]
            bad += not ok
            print(f"    seed {int(seed) + i}: {'good' if ok else 'BAD'}, {time.time() - t:.0f} s", flush=True)
        note(f"{rounds} rounds of {steps} steps, {bad} bad")
    names = ["at_random"]
if __name__ == "__main__":
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in mine if t[0].__name__ == "two_desks" or not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    for d in (A, B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
