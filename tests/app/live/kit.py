"""What the tests against a real server stand on: the server as a second eye
sees it (plain JMAP over urllib, none of our own code), the running program,
and a record of what held and what did not."""
import base64, json, os, re, signal, subprocess, sys, threading, time, traceback, urllib.error, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.normpath(HERE + "/../../..")
DIR = os.environ["LIVE_DIR"]                 # of this run, thrown away afterwards
URL, SMTP = os.environ["URL"], os.environ["SMTP"]
assert re.match(r"http://(127\.0\.0\.1|localhost):\d+$", URL), "only a server on this machine"
SLOW = float(os.environ.get("SLOW", "1"))    # patience, for sanitizers and valgrind

# ── How things end ──────────────────────────────────────────────
def ending(code):
    """The exit status of a program in words. desks.py gives a signal on as 128 and its number."""
    n = -code if code < 0 else code - 128 if 128 < code < 193 else 0
    if n:
        try: name = signal.Signals(n).name
        except ValueError: name = "?"
        return f"SIGNAL {n} {name}"
    return f"exit {code}" + (", as when it is asked to end: by quit, or by a SIGTERM" if not code else "")
DOWN = ("scroll 650 400 0 2000", "scroll 750 900 0 2000", "wait 300")  # to the end of a page of the settings, in whatever window
born = time.time()
def stopped(*_):
    # As process 1 of a name space of its own (isolated.sh) this one would not even notice a SIGTERM, but the program ends with it, and
    # would be blamed. A time limit (timeout, a gate) sends it to all of them at once
    print(f"\nSTOPPED FROM OUTSIDE by a SIGTERM after {time.time() - born:.0f} s, in {current[0]}: a time limit, or somebody. The program is not to blame", flush=True)
    os._exit(124)
if threading.current_thread() is threading.main_thread(): signal.signal(signal.SIGTERM, stopped)

# ── The record ──────────────────────────────────────────────────
results, notes, current = [], [], [None]
def check(ok, what, detail=""):
    results.append((current[0], bool(ok), what, detail))
    if not ok:
        where = [f for f in traceback.extract_stack()[:-1] if "/live/" in f.filename][-1]
        print(f"    NOT  {what}  ({os.path.basename(where.filename)}:{where.lineno}) {str(detail)[:600]}", flush=True)
    return bool(ok)
lacks = []  # what this machine does not have, so that a test has nothing to look at
def passed_over(why): lacks.append(why); note(why)
def note(text):
    notes.append((current[0], text))
    print(f"    {text}", flush=True)
def until(fn, seconds=8, step=0.03):
    """Waits until fn() gives something true, and returns it."""
    end = time.time() + seconds * SLOW
    while True:
        v = fn()
        if v or time.time() > end:
            return v
        time.sleep(step)
def becomes(fn, what, seconds=8):
    v = until(fn, seconds)
    return check(v, what) and v
def same(fn, want, what, seconds=8):
    last = [None]
    def right():
        last[0] = fn()
        return last[0] == want
    until(right, seconds)
    return check(last[0] == want, what, f"is {last[0]!r}, should be {want!r}")

# ── The server, past the program ────────────────────────────────
USING = ["urn:ietf:params:jmap:" + c for c in ("core", "mail", "submission", "vacationresponse", "sieve", "quota", "calendars", "contacts", "principals")]
OTHER = os.environ.get("SERVER_IS", "")    # another server than Stalwart: tests/others
class Server:
    def __init__(self, user):
        self.user = user
        self.auth = "Basic " + base64.b64encode(f"{user}{'@example.org' if OTHER else ''}:{user}-secret".encode()).decode()
        self.session = json.loads(self.http("/jmap/" if OTHER == "cyrus" else "/jmap/session"))
        self.using = [u for u in USING if u in self.session["capabilities"]]
        if OTHER: self.using += [u for u in self.session["capabilities"] if "cyrusimap" in u or "james" in u]
        self.id = self.session["primaryAccounts"]["urn:ietf:params:jmap:mail"]
    def http(self, path, body=None, kind="application/json"):
        r = urllib.request.Request(path if path.startswith("http") else URL + path, data=body, headers={"Authorization": self.auth, "Content-Type": kind})
        try:
            return urllib.request.urlopen(r, timeout=30).read()
        except urllib.error.HTTPError as e:
            raise RuntimeError(f"{e.code}: {e.read()[:300]}") from None
    def ask(self, method, **args):
        body = {"using": self.using, "methodCalls": [[method, {"accountId": self.id, **args}, "0"]]}
        name, answer = json.loads(self.http("/jmap" if OTHER == "james" else "/jmap/", json.dumps(body).encode()))["methodResponses"][0][:2]
        if name == "error":
            raise RuntimeError(f"{method}: {answer}")
        return answer
    def boxes(self):
        return [{"role": None, "parentId": None, **b} for b in self.ask("Mailbox/get", ids=None)["list"]]  # James leaves out what is null
    def box(self, name=None, role=None, parent=None):
        for b in self.boxes():
            if (role and b["role"] == role) or (name and b["name"] == name and (parent is None or b["parentId"] == parent)):
                return b
        return None
    def emails(self, subject=None, box=None, full=False):
        ids = self.ask("Email/query", **({"filter": {"inMailbox": box}} if box else {}), sort=[{"property": "receivedAt", "isAscending": True}], limit=1000)["ids"]
        props = ["id", "subject", "keywords", "mailboxIds", "threadId", "receivedAt", "size", "messageId", "inReplyTo", "references", "from", "to", "cc", "bcc", "blobId", "hasAttachment"]
        if full:
            props += ["attachments", "textBody", "htmlBody", "bodyValues", "headers", "bodyStructure"]
        out = []
        step = 5 if OTHER == "james" and full else 100
        for i in range(0, len(ids), step):
            out += self.ask("Email/get", ids=ids[i:i + step], properties=props, **({"fetchAllBodyValues": True} if full else {}))["list"]
        if OTHER: out = [{**dict.fromkeys(props), "keywords": {}, "attachments": [], **e} for e in out]
        for e in out: # Stalwart 1 marks every letter by itself: $hasattachment, $hasnoattachment
            if "keywords" in e: e["keywords"] = {k: v for k, v in e["keywords"].items() if not k.startswith("$has")}
        return [e for e in out if subject is None or e["subject"] == subject]
    def email(self, subject, **more):
        e = self.emails(subject, **more)
        return e[-1] if e else None
    def where(self, subject):
        """The mailboxes of a letter by role or name, sorted."""
        names = {b["id"]: b["role"] or b["name"] for b in self.boxes()}
        e = self.email(subject)
        return sorted(names.get(b, "?") for b in e["mailboxIds"]) if e else None
    def keywords(self, subject):
        e = self.email(subject)
        return set(e["keywords"]) if e else None
    def blob(self, blob, name="x"):
        return self.http(self.session["downloadUrl"].replace("{accountId}", self.id).replace("{blobId}", blob).replace("{name}", name).replace("{type}", "application/octet-stream"))
    def source(self, subject):
        return self.blob(self.email(subject)["blobId"])

letters = [0]
def deliver(to, subject, text="A few words.\n", frm="Outside <outside@example.net>", headers=None, raw=None, mail_from="outside@example.net"):
    """Another server hands in a letter."""
    letters[0] += 1
    head = {"From": frm, "To": f"{to}@example.org", "Subject": subject, "Message-ID": f"<live{letters[0]}.{os.getpid()}@example.net>",
            "Date": time.strftime("%a, %d %b %Y %H:%M:%S +0000", time.gmtime()), "MIME-Version": "1.0", "Content-Type": "text/plain; charset=utf-8", **(headers or {})}
    data = raw or "".join(f"{k}: {v}\r\n" for k, v in head.items()) + "\r\n" + text.replace("\n", "\r\n")
    path = f"{DIR}/letter-{threading.get_ident()}.eml"
    with open(path, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode())
    for attempt in range(6):  # right after its start the server drops a connection now and then
        r = subprocess.run(["curl", "-sS", "--url", f"smtp://{SMTP}/mail.example.net", "--mail-from", mail_from, "--mail-rcpt", f"{to}@example.org", "-T", path], capture_output=True, text=True)
        if not r.returncode:
            break
        time.sleep(0.4)
    if r.returncode:
        raise RuntimeError("delivery: " + r.stderr)
    return head["Message-ID"].strip("<>")

def server(cmd):
    env = {k: v for k, v in os.environ.items() if k not in ("SSL_CERT_FILE", "HOME")}
    subprocess.run([f"{TOP}/tests/others/{OTHER}.sh" if OTHER else TOP + "/tests/stalwart/server.sh", cmd, os.environ["DIR"]], check=True, env={**env, "HOME": DIR})

# ── The program ─────────────────────────────────────────────────
class App:
    count = 0
    def __init__(self, home, program=None, size="1500x1700"):
        self.home = f"{DIR}/{home}"
        os.makedirs(self.home, exist_ok=True)
        App.count += 1
        if not os.path.exists(self.home + "/config/fosta/settings"):
            os.makedirs(self.home + "/config/fosta")
            with open(self.home + "/config/fosta/settings", "w") as f:
                f.write("undo_send = 3\n")
        self.log = open(f"{self.home}/log-{App.count}.txt", "w+b")
        env = {**os.environ, "HOME": self.home, "FOSTA_HOME_OK": "1", "DBUS_SESSION_BUS_ADDRESS": os.environ.get("APP_BUS", "unix:path=/nonexistent"), "FOSTA_LOG": "1", "TZ": "Asia/Tbilisi",
               "XDG_CONFIG_HOME": self.home + "/config", "XDG_DATA_HOME": self.home + "/data", "XDG_CACHE_HOME": self.home + "/cache", "XDG_RUNTIME_DIR": self.home}
        env.pop("WAYLAND_DISPLAY", None)
        self.started = time.time()
        wrap = os.environ.get("WRAP", "").split()
        self.p = subprocess.Popen(wrap + [program or os.environ["PROGRAM"], "--headless", "-", "--size", size], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log, env=env, bufsize=0)
        self.out = b""
        self.line(60 * SLOW)
        if os.path.isdir(self.home + "/data/fosta") and App.count > 1:  # the cache is opened by a thread, some 0.3 s after the window
            until(lambda: int(self.tell("count")[1].split()[0]) > 0, 5)
            self.tell("wait 100")
    def line(self, seconds):
        end = time.time() + seconds
        import select
        while b"\n" not in self.out:
            r, _, _ = select.select([self.p.stdout], [], [], max(0, end - time.time()))
            if not r:
                raise TimeoutError("the program does not answer")
            more = os.read(self.p.stdout.fileno(), 1 << 20)
            if not more:
                self.gone()
            self.out += more
        line, self.out = self.out.split(b"\n", 1)
        return line.decode("utf-8", "replace")
    def gone(self):
        raise EOFError(f"the program has ended: {self.kept()}\n" + self.tail()) from None
    def tail(self, n=2500):
        size = os.fstat(self.log.fileno()).st_size  # by its handle: its directory may be gone already
        return os.pread(self.log.fileno(), n, max(0, size - n)).decode("utf-8", "replace")
    def kept(self):
        """How it ended, and where its whole log lies now: the directory of this run is thrown away afterwards."""
        how = ending(self.p.wait())
        try:
            to = TOP + "/build/live-app/ended"
            os.makedirs(to, exist_ok=True)
            path = f"{to}/{time.strftime('%m%d-%H%M%S')}-{self.p.pid}-{App.count}.txt"
            with open(path, "w") as f:
                f.write(f"{current[0]}, {self.p.args}\n{how}\nafter {time.time() - self.started:.1f} s\n\n{self.tail(1 << 20)}")
            for old in sorted(os.listdir(to))[:-60]: os.unlink(f"{to}/{old}")
        except OSError as e:
            path = f"nowhere ({e})"
        return f"{how}; its log: {path}"
    def tell(self, command, seconds=30):
        """One command; returns (went well, answer)."""
        try: self.p.stdin.write((command.replace("\n", " ") + "\n").encode())
        except BrokenPipeError: self.gone()
        while True:
            line = self.line(seconds * SLOW)
            if line == "ok" or line.startswith("ok "):
                return True, line[3:]
            if line == "bad" or line.startswith("bad "):
                return False, line[4:]
    def do(self, *commands):
        """Commands that must work."""
        for c in commands:
            ok, answer = self.tell(c)
            if not check(ok, f"command: {c}", answer):
                self.shot(f"bad-{len(results)}")
        return answer
    def json(self, command):
        ok, answer = self.tell(command)
        if not ok:
            raise RuntimeError(f"{command}: {answer}")
        return json.loads(answer)
    def model(self, text=""):
        return self.json(("model " + text).strip())
    def pending(self):
        return int(self.tell("count")[1].split()[1])
    def quiet(self, seconds=15):
        """Until everything done has been sent."""
        return until(lambda: self.pending() == 0, seconds)
    def emails(self, subject="", account=None):
        m = self.model(subject)
        ids = {a["id"]: a["email"] for a in m["accounts"]}
        names = {(b["account"], b["jid"]): ROLES.get(b["role"]) or b["name"] for b in m["boxes"]}
        out = []
        for e in m["emails"]:
            e["where"] = sorted(names.get((e["account"], j), "?" + j) for j in e["boxes"])
            e["user"] = ids.get(e["account"], "?").split("@")[0]
            if (not subject or e["subject"] == subject) and (account is None or e["user"] == account):
                out.append(e)
        return out
    def email(self, subject, account=None):
        e = self.emails(subject, account)
        return e[-1] if e else None
    def shot(self, name):
        os.makedirs(os.environ["SHOTS"], exist_ok=True)
        self.tell(f"shot {os.environ['SHOTS']}/{name}.png")
    def quit(self):
        if self.p.poll() is None:
            try:
                self.p.stdin.write(b"quit\n")
                self.p.stdin.close()
            except BrokenPipeError:
                pass
            try:
                self.p.wait(30 * SLOW)
            except subprocess.TimeoutExpired:
                self.p.kill()
                check(False, "the program ends when it is asked to")
        check(self.p.returncode == 0, "the program ended well", self.p.returncode and f"{self.kept()}: {self.tail()}")
        return self.p.returncode
    def kill(self):
        self.p.send_signal(signal.SIGKILL)
        self.p.wait()
ROLES = {1: "inbox", 2: "archive", 3: "drafts", 4: "sent", 5: "trash", 6: "junk", 7: "snoozed", 8: "scheduled", 9: "templates"}

def agree(app):
    """DNS names a server under another name ("localhost" for example.org): the person has to say yes."""
    asked = until(lambda: app.tell('expect "Use this server"')[0] or app.tell('expect "Open the inbox"')[0], 15)
    if asked and app.tell('expect "Use this server"')[0]:
        app.do("wait 900", 'click "Use this server"')
    return asked
def sign_in(app, user, secret=None):
    """From the address alone, as a person would."""
    app.do(f"type {user}@example.org", "key enter")
    until(lambda: app.tell('expect "Use this server"')[0] or app.tell('expect "Your name"')[0], 15)
    if app.tell('expect "Use this server"')[0]:
        app.do("wait 900", 'click "Use this server"')
    becomes(lambda: app.tell('expect "Your name"')[0], "it asks for the name and the password", 15) or app.shot("no-name")
    app.do("wait 200", 'click "Your name"', "key ctrl+a", f"type {user.capitalize()} Test")
    app.tell('click "Password" tab')  # where the server has a page of its own, that one is offered first
    app.do("wait 100", 'click "Password" password', f"type {secret or user + '-secret'}", "key enter")
    agree(app)

tests = []
def test(*ids):
    def wrap(fn):
        tests.append((fn, ids))
        return fn
    return wrap
def part(all_):
    """What of a long loop is for this run: with PART=2/5 every fifth, from the second on (tests/gate/split.txt)"""
    all_ = list(all_); k, n = map(int, os.environ.get("PART", "1/1").split("/")); mine = all_[k - 1::n]
    if n > 1: note(f"PART {k}/{n}: {len(mine)} of {len(all_)}"); check(mine, "a share of the loop")
    return mine
def run(names):
    for fn, ids in list(tests):  # a test may bring in another file, whose tests are not meant
        if names and not any(n in fn.__name__ for n in names):
            continue
        current[0] = fn.__name__
        t = time.time()
        print(f"{fn.__name__}  {' '.join(ids)}", flush=True)
        try:
            fn()
        except Exception as e:
            check(False, f"went to its end: {type(e).__name__}", str(e)[:1500])
            traceback.print_exc(limit=-3)
            if fn is tests[0][0]:
                break  # nothing else could work
        mine = [r for r in results if r[0] == fn.__name__]
        print(f"    {sum(r[1] for r in mine)} of {len(mine)} held, {time.time() - t:.1f} s", flush=True)
    bad = [r for r in results if not r[1]]
    print(f"\n{len(results) - len(bad)} of {len(results)} held")
    for name, _, what, detail in bad:
        print(f"  {name}: {what}  {str(detail)[:200]}")
    if not results and not lacks: print("FAILED  nothing was looked at: no test has such a name")
    return 1 if bad or not (results or lacks) else 0
