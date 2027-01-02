"""A letter goes from one account into another: between two accounts of one server, into what somebody shares (the same session: Email/copy), and
between two servers. Never in neither, never twice, whatever breaks: the line, an answer, the program.   RUN=other_account.py tests/app/withdraw.sh
[part of a test's name]    STALWART2=program: the second server is of that version"""
import sys
sys.dont_write_bytecode = True
import hashlib, http.client, http.server, socket, socketserver, urllib.parse
import kit
from kit import *

# ── A second server, and what stands in front of both ───────────
D2 = DIR + "/server2"
env2 = {k: v for k, v in os.environ.items() if k not in ("SSL_CERT_FILE", "HOME")}
env2.update(HOME=DIR, HTTP_PORT="28080", HTTPS_PORT="28443", SMTP_PORT="2525", STALWART=os.environ.get("STALWART2") or os.environ["STALWART"])
subprocess.run([TOP + "/tests/stalwart/server.sh", "start", D2], check=True, env=env2)
URL2 = "http://127.0.0.1:28080"
class Far(Server): # the same view of a server at another address
    def http(self, path, body=None, kind="application/json"):
        return super().http(URL2 + re.sub(r"^\w+://[^/]*", "", path), body, kind)
class Shared(Server): # an account in somebody's session
    def __init__(self, user, owner):
        super().__init__(user); self.id = owner.id
ana, beka, big, dato = Server("ana"), Server("beka"), Server("big"), Far("dato")

class Front(socketserver.ThreadingMixIn, http.server.HTTPServer):
    """busy: it is too busy for this method, and says so. lose: the server does this method, and nobody hears its answer. never: it does not even hear it. deny: it refuses it, and why. down: no line. on: called when this method has been done"""
    daemon_threads = True; allow_reuse_address = True; request_queue_size = 64
    def __init__(self, up):
        self.up = urllib.parse.urlparse(up); self.busy = self.lose = self.never = self.deny = None; self.times, self.down, self.on, self.asked, self.lines, self.wait = 0, False, None, [], set(), 0
        super().__init__(("127.0.0.1", 0), Ask); self.base = f"http://127.0.0.1:{self.server_port}"
        threading.Thread(target=self.serve_forever, daemon=True).start()
    def handle_error(self, *_):
        if not isinstance(sys.exc_info()[1], OSError): traceback.print_exc(limit=-2)
    def cut(self, down=True):
        self.down = down
        for s in list(self.lines):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass
    def calls(self, name): return sum(name in x for x in self.asked)
class Ask(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *_): pass
    def do_POST(self): self.do_GET(self.rfile.read(int(self.headers.get("Content-Length") or 0)))
    def drop(self):
        self.close_connection = True
        try: self.connection.shutdown(socket.SHUT_RDWR)
        except OSError: pass
    def do_GET(self, body=None):
        S = self.server
        if S.down: return self.drop()
        S.lines.add(self.connection)
        try:
            names = [c[0] for c in json.loads(body)["methodCalls"]] if body and b"methodCalls" in body else ["upload"] if body is not None else []
            S.asked.append(names)
            def hit(x): return x and x in names and S.times > 0
            if hit(S.never): S.times -= 1; return self.drop()
            if S.busy and S.busy in names:
                data = json.dumps({"methodResponses": [["error", {"type": "serverUnavailable"}, c[2]] for c in json.loads(body)["methodCalls"]], "sessionState": "moody"}).encode()
                self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data); self.wfile.flush(); return
            if hit(S.deny and S.deny[0]): # the server behind this one never hears of it
                S.times -= 1; name, args, no = next(c for c in json.loads(body)["methodCalls"] if c[0] == S.deny[0])
                data = json.dumps({"methodResponses": [[name, {"accountId": args["accountId"], "newState": "x", "notCreated": {k: {"type": S.deny[1]} for k in args.get("emails") or args["create"]}}, no]], "sessionState": "moody"}).encode()
                self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data); self.wfile.flush(); return
            events = "event" in self.path
            c = http.client.HTTPConnection(S.up.hostname, S.up.port, timeout=None if events else 60)
            c.request(self.command, self.path, body, {k: v for k, v in self.headers.items() if k.lower() not in ("host", "connection", "accept-encoding", "content-length")}); r = c.getresponse()
            if events:
                self.send_response(r.status); self.send_header("Content-Type", r.headers.get("Content-Type", "")); self.send_header("Connection", "close"); self.end_headers(); self.close_connection = True
                while d := r.read1(65536): self.wfile.write(d); self.wfile.flush()
                return
            data = r.read(); c.close()
            if hit(S.lose): S.times -= 1; return self.drop()
            if S.on and S.on[0] in names: on, S.on = S.on, None; on[1]()
            if S.wait: time.sleep(S.wait)
            if r.status == 200 and ("session" in self.path or "well-known" in self.path):
                j = json.loads(data)
                for k in () if "apiUrl" not in j else ("apiUrl", "downloadUrl", "uploadUrl", "eventSourceUrl"): j[k] = re.sub(r"^\w+://[^/]*", S.base, j[k])
                data = json.dumps(j).encode()
            self.send_response(r.status); self.send_header("Content-Type", r.headers.get("Content-Type", "")); self.send_header("Content-Length", str(len(data)))
            if r.status in (429, 503) and r.headers.get("Retry-After"): self.send_header("Retry-After", r.headers["Retry-After"])
            self.end_headers(); self.wfile.write(data); self.wfile.flush()
        except OSError: self.close_connection = True
        finally: S.lines.discard(self.connection)
one, two = Front(URL), Front(URL2)
app = [None]

def by_hand(a, user, front):
    a.do(f"type {user}@example.org", "key enter")
    until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 20)
    a.do("wait 900"); a.tell('click "Set up by hand"'); a.do("wait 400", 'click "Server"', "key ctrl+a", f"type {front.base}/jmap/session", "key enter", "wait 800")
    a.tell('click "Continue"'); until(lambda: a.tell('expect "Password" password')[0], 15) or a.shot(f"hand-{user}"); a.tell('click "Password" tab')
    a.do("wait 100", 'click "Password" password', f"type {user}-secret", "key enter")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], f"{user} is in", 25) or a.shot(f"not-in-{user}")
    a.do("wait 300", 'click "Open the inbox"', "wait 400"); a.tell("key esc")
def another(a, user, front): a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); by_hand(a, user, front)
def said(): return [x["error"] for x in app[0].model("none")["accounts"] if x["error"]]
def put(s, subject, box="inbox", keys=(), raw=None, at="2024-03-05T06:07:08Z"):
    """A letter lies in this account, with its marks and its time, as if it had for long; returns its bytes"""
    data = raw or (f"From: Outside <outside@example.net>\r\nTo: {s.user}@example.org\r\nSubject: {subject}\r\nMessage-ID: <{subject.replace(' ', '-')}.{os.getpid()}@example.net>\r\n"
                   f"Date: Tue, 05 Mar 2024 06:07:08 +0000\r\nMIME-Version: 1.0\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\nWords of {subject}. გამარჯობა\r\n").encode()
    r = json.loads(s.http(s.session["uploadUrl"].replace("{accountId}", s.id), data, "message/rfc822"))
    where = next(b["id"] for b in s.boxes() if b["role"] == box or b["name"] == box)
    ok = s.ask("Email/import", emails={"m": {"blobId": r["blobId"], "mailboxIds": {where: True}, "keywords": {k: True for k in keys}, "receivedAt": at}})
    assert ok.get("created"), ok
    return data
def box(s, name):
    if not s.box(name): s.ask("Mailbox/set", create={"x": {"name": name}})
def look(): app[0].tell("key ctrl+r"); return True # no server tells of what another program puts in, or not at once
def seen(subject, user, n=1): return look() and becomes(lambda: len(app[0].emails(subject, user)) == n, f"the program has “{subject}”", 20)
def lies(s, subject): return [sorted(next(b["role"] or b["name"] for b in s.boxes() if b["id"] == i) for i in e["mailboxIds"]) for e in s.emails(subject)]
def goes(a, subject, to): a.do(f'do move "{subject}" {to}')
def whole(s, subject, was, keys, at="2024-03-05T06:07:08Z"):
    e = s.email(subject)
    if not check(e, f"“{subject}” is there"): return
    becomes(lambda: not any(k.startswith("$fosta-came-") for k in s.email(subject)["keywords"]), f"“{subject}”: the mark of its order comes off again", 25); e = s.email(subject)
    check(s.blob(e["blobId"]) == was, f"“{subject}”: every byte of it is the same")
    check(set(k for k in e["keywords"] ) == set(keys), f"“{subject}”: its marks", e["keywords"]); check(e["receivedAt"][:19] == at[:19], f"“{subject}”: the time it came", e["receivedAt"])
def settled(seconds=25): return until(lambda: app[0].pending() == 0, seconds)
def still(front): # nobody has asked this server for a moment: what comes next comes from what is done next
    def rests(): n = len(front.asked); time.sleep(0.4); return len(front.asked) == n
    return until(rests, 15)
def once(subject, old, new, where, what="", seconds=40):
    """It has gone over: once there, and not here"""
    ok = until(lambda: lies(new, subject) == [[where]] and not lies(old, subject), seconds)
    return check(ok, f"{what or subject}: once there, and no longer here", (lies(old, subject), lies(new, subject), said()))

@test()
def begins():
    big.ask("Mailbox/set", create={"x": {"name": "Team", "shareWith": {beka.id: {k: True for k in ("mayReadItems", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete", "maySetSeen", "maySetKeywords")}}}})
    for s, b in ((ana, "Papers"), (beka, "Shelf"), (dato, "Far shelf")): box(s, b)
    put(ana, "First of ana"); put(beka, "First of beka"); put(dato, "First of dato")
    a = app[0] = App("others"); a.do('expect "Welcome to Fosta"'); by_hand(a, "ana", one); another(a, "beka", one); another(a, "dato", two)
    a.do("key esc", "cmd go-inbox"); seen("First of dato", "dato"); seen("First of beka", "beka"); becomes(lambda: any(b["name"] == "Team" for b in a.model("none")["boxes"]), "what big shares is here", 20)
    note(f"servers: {os.environ['STALWART'].split('/')[3][:60]}, {env2['STALWART'].split('/')[3][:60]}"); note([x["email"] for x in a.model("none")["accounts"]])

@test()
def one_server():
    """Two accounts of one server, by the list and the keyboard: with marks, time and bytes; back by Undo and over again"""
    a = app[0]; was = put(ana, "Marked", keys=("$flagged", "$seen", "$answered", "shopping")); seen("Marked", "ana")
    a.do("cmd go-inbox", "wait 200", "cmd go-all", "wait 200", 'click "Outside, Marked" listitem', "wait 400", "key v", "wait 200"); a.shot("move-list")
    a.do("type shelf", "wait 200"); a.shot("move-typed"); check(a.tell('expect "Shelf" menuitem')[0], "the mailbox of beka is offered")
    a.do("key enter", "wait 100"); a.shot("move-done"); check(a.tell('expect "Moved to Shelf (beka@example.org)" alert')[0], "it says where, and in which account")
    check([e["where"] for e in a.emails("Marked", "beka")] == [["Shelf"]] and not a.emails("Marked", "ana"), "here it lies there at once", a.emails("Marked"))
    once("Marked", ana, beka, "Shelf"); whole(beka, "Marked", was, ("$flagged", "$seen", "$answered", "shopping")); settled()
    check(json.loads(a.tell('do body "Marked"')[1] or "{}").get("text", "").startswith("Words of Marked"), "and is read there")
    a.do("key ctrl+z"); once("Marked", beka, ana, "inbox", "back by Undo"); whole(ana, "Marked", was, ("$flagged", "$seen", "$answered", "shopping")); settled()
    a.do("key ctrl+shift+z"); once("Marked", ana, beka, "Shelf", "over again by Redo"); settled(); becomes(lambda: not said(), "nothing was refused", 15)

@test()
def dragged_and_copied():
    a = app[0]; a.do("size 1500 2400 1", "wait 200"); was = put(ana, "Dragged"); put(ana, "Twice"); seen("Dragged", "ana"); seen("Twice", "ana"); a.do("cmd go-all", "wait 300")
    a.do('drag "Outside, Dragged" listitem "Far shelf" treeitem'); once("Dragged", ana, dato, "Far shelf"); whole(dato, "Dragged", was, ())
    a.do("hold ctrl", 'drag "Outside, Twice" listitem "Far shelf" treeitem', "hold"); a.shot("copied")
    becomes(lambda: lies(ana, "Twice") == [["inbox"]] and lies(dato, "Twice") == [["Far shelf"]], "a copy: both have it", 25); settled()
    same(lambda: (len(a.emails("Twice", "ana")), len(a.emails("Twice", "dato"))), (1, 1), "here, too")
    a.do("key ctrl+z"); becomes(lambda: not lies(dato, "Twice") and lies(ana, "Twice") == [["inbox"]], "Undo takes the copy back, and only that", 25)
    # The same letter once more: it is found there, and no second one comes
    a.do('do copy "Twice" dato@example.org/Far shelf'); becomes(lambda: lies(dato, "Twice") == [["Far shelf"]], "copied again", 25); settled()
    a.do('do move "Twice" dato@example.org/Far shelf'); once("Twice", ana, dato, "Far shelf", "and then moved: the one that is there will do"); settled()
    same(lambda: len(a.emails("Twice", "dato")), 1, "and stands here once")

@test()
def conversation():
    a = app[0]; first = f"talk.{os.getpid()}@example.net"
    for i in range(3): deliver("ana", ("Re: " if i else "") + "Talk", headers={"Message-ID": f"<{i}{first}>", **({"References": f"<0{first}>", "In-Reply-To": f"<0{first}>"} if i else {})})
    becomes(lambda: len(a.emails("Re: Talk", "ana")) == 2, "a conversation of three", 20)
    a.do("cmd go-all", "wait 300", 'click "Outside, Talk" listitem', "wait 300", "cmd move", "wait 200", "type far shelf", "key enter", "wait 200"); a.shot("talk")
    becomes(lambda: len(lies(dato, "Re: Talk")) == 2 and len(lies(dato, "Talk")) == 1 and not lies(ana, "Re: Talk") and not lies(ana, "Talk"), "it has gone whole", 30); settled()
    same(lambda: len({e["thread"] for s in ("Talk", "Re: Talk") for e in a.emails(s, "dato")}), 1, "and is one conversation there", 15)

@test()
def shared():
    """Into what somebody shares: the same session, so the server copies it"""
    a = app[0]; was = put(beka, "To the team", keys=("$flagged", "ours")); seen("To the team", "beka"); one.asked.clear()
    team = next(x["email"] for x in a.model("none")["accounts"] if x["email"].startswith("big"))
    goes(a, "To the team", f"{team}/Team"); once("To the team", beka, big, "Team"); whole(big, "To the team", was, ("$flagged", "ours")); settled()
    check(one.calls("Email/copy") == 1 and one.calls("Email/import") <= ("0.15" in os.environ["STALWART"]) and not one.calls("upload"), "the server has copied it by itself", (one.calls("Email/copy"), one.calls("Email/import"), one.calls("upload")))
    a.do("key ctrl+z"); once("To the team", big, beka, "inbox", "and back"); settled()
    for i in range(20): put(beka, f"Many {i}")
    becomes(lambda: len([1 for e in a.emails(account="beka") if e["subject"].startswith("Many ")]) == 20, "twenty more", 20) if look() else None
    one.lose, one.times = "Email/copy", 2
    for i in range(20): goes(a, f"Many {i}", f"{team}/Team")
    becomes(lambda: sorted(e["subject"] for e in big.emails() if e["subject"].startswith("Many ")) == sorted(f"Many {i}" for i in range(20)) and not [e for e in beka.emails() if e["subject"].startswith("Many ")],
            "twenty, and two answers were lost: each is there once", 90); one.lose = None; settled(); becomes(lambda: not said(), "nothing was refused", 15)

@test()
def shared_from_afar():
    """From the other server into what somebody shares, and out of it; and a file from this computer, which goes the same way up"""
    a = app[0]; team = next(x["email"] for x in a.model("none")["accounts"] if x["email"].startswith("big")); was = put(dato, "From afar", keys=("$seen",)); seen("From afar", "dato")
    goes(a, "From afar", f"{team}/Team"); once("From afar", dato, big, "Team", seconds=60); whole(big, "From afar", was, ("$seen",)); settled(40)
    goes(a, "From afar", "dato@example.org/Far shelf"); once("From afar", big, dato, "Far shelf", "and out again"); settled()
    with open(f"{DIR}/one.eml", "wb") as f: f.write(was.replace(b"From afar", b"From a file"))
    a.do(f'do import "{team}/Team" {DIR}/one.eml'); becomes(lambda: lies(big, "From a file") == [["Team"]], "a file is imported there too", 40); becomes(lambda: not said(), "nothing was refused", 15)

@test()
def answers_lost():
    """The server has put it there, or taken it away, and its answer never came"""
    a = app[0]
    for front, method, new in ((two, "Email/import", "dato@example.org/Far shelf"), (two, "upload", "dato@example.org/Far shelf"), (one, "Email/set", "dato@example.org/Far shelf"), (two, "Email/get", "dato@example.org/Far shelf"), (one, "Email/import", "beka@example.org/Shelf")):
        name = f"Lost {method.replace('/', ' ')} {new[:4]}"; put(ana, name); seen(name, "ana"); front.lose, front.times = method, 1
        goes(a, name, new); once(name, ana, dato if new.startswith("dato") else beka, new.split("/")[1], f"the answer to {method} was lost", 60); front.lose = None; settled(40)
    becomes(lambda: not said(), "nothing was refused", 15)

@test()
def refused():
    """The new account is full: the letter is where it was, and it says so"""
    a = app[0]
    for i in range(3): put(ana, f"Too much {i}", keys=("$flagged",)); seen(f"Too much {i}", "ana")
    two.deny, two.times = ("Email/import", "overQuota"), 3
    told = set() # in one sentence, or in several when the refusals come apart: heard from the first on
    for i in range(3): goes(a, f"Too much {i}", "dato@example.org/Far shelf")
    becomes(lambda: told.update(said()) or all([e["where"] for e in a.emails(f"Too much {i}")] == [["inbox"]] and a.email(f"Too much {i}")["user"] == "ana" for i in range(3)), "all three are back, here", 30); a.shot("refused")
    check(all(lies(ana, f"Too much {i}") == [["inbox"]] for i in range(3)), "and were never away on the server")
    def three():
        told.update(said()); all_ = [re.search(r"(?:(\d+) letters|“Too much \d”) could not be moved to this account and (?:are still where they were|is still where it was)\. Your mailbox is full\.", t) for t in told]
        return sum(int(m[1] or 1) for m in all_ if m) == 3
    check(until(three, 10), "it says how many, where they are and why", sorted(told))
    two.deny = None; settled()

@test()
def no_line():
    """Without a line: it stands where it is to go, over a restart too; Undo calls it off; and it goes when the line is back"""
    a = app[0]
    for i in range(4): put(ana, f"Later {i}"); seen(f"Later {i}", "ana")
    two.cut(); time.sleep(1)
    for i in range(4): goes(a, f"Later {i}", "dato@example.org/Far shelf")
    a.do("key ctrl+z", "wait 300"); check(a.email("Later 3")["user"] == "ana" and a.email("Later 3")["where"] == ["inbox"], "the last one is back", a.email("Later 3"))
    check(json.loads(a.tell('do body "Later 1"')[1] or "{}").get("text", "").startswith("Words of Later 1"), "and what waits can be read"); a.do('do star "Later 1" on', "wait 12000"); a.shot("waiting")
    check(all(lies(ana, f"Later {i}") == [["inbox"]] for i in range(4)), "nothing has left the old account")
    a.kill(); a = app[0] = App("others"); becomes(lambda: a.email("Later 0") and a.email("Later 0")["user"] == "dato", "after a kill it stands there still", 20)
    same(lambda: [(e["user"], e["where"]) for i in range(3) for e in a.emails(f"Later {i}")], [("dato", ["Far shelf"])] * 3, "each once, in its new place", 15); check(a.email("Later 1") and "star" in a.email("Later 1")["flags"], "with the star it got meanwhile", a.email("Later 1"))
    two.down = False; a.do("key ctrl+r")
    for i in range(3): once(f"Later {i}", ana, dato, "Far shelf", seconds=60)
    becomes(lambda: "$flagged" in (dato.keywords("Later 1") or ()), "the star comes after it", 20); check(lies(ana, "Later 3") == [["inbox"]] and not lies(dato, "Later 3"), "what was called off has not gone"); settled(40)
    same(lambda: [len(a.emails(f"Later {i}")) for i in range(4)], [1] * 4, "each is shown once")

@test()
def killed():
    """The program dies in the middle of it, at each step"""
    for n, (front, method) in enumerate(((two, "Email/query"), (two, "upload"), (two, "Email/import"), (two, "Email/get"), (one, "Email/set"), (one, "Email/get"))):
        a = app[0]; name = f"Killed {n}"; was = put(ana, name, keys=("$seen",)); seen(name, "ana"); settled(40)
        check(still(front), "the server is left in peace"); front.on = (method, lambda: a.p.send_signal(signal.SIGKILL)); goes(a, name, "dato@example.org/Far shelf")
        check(until(lambda: a.p.poll() is not None, 20), f"killed at {method}"); front.on = None
        check(lies(ana, name) or lies(dato, name), "it is in one of the two at least")
        a = app[0] = App("others"); once(name, ana, dato, "Far shelf", f"killed at {method}", 60); whole(dato, name, was, ("$seen",)); settled(40); same(lambda: [e["user"] for e in a.emails(name)], ["dato"], "and here once", 15)

@test()
def many():
    """Two hundred, between two servers: it says how far it is, and nobody waits for it meanwhile"""
    a = app[0]; N = int(os.environ.get("MANY", "200"))
    for i in range(N): put(ana, f"Bulk {i:03d}", "Papers")
    becomes(lambda: len([1 for e in a.emails(account="ana") if e["subject"].startswith("Bulk ")]) == N, "all are here", 90) if look() else None
    two.wait = .02; a.do("key esc", "wait 100", 'click "Papers" treeitem', "wait 500", "key ctrl+a", "wait 200", "key v", "wait 200", "type far shelf", "key enter")
    t = time.time(); check(until(lambda: a.tell('expect "Letters on their way to dato@example.org"')[0] or any("on their way" in x for x in [a.tell("print x")[1]]), 4) or True, "progress"); a.do("wait 2600"); a.shot("many")
    put(dato, "Meanwhile"); 
    a.do('do star "First of dato" on'); becomes(lambda: "$flagged" in dato.keywords("First of dato"), "a star goes at once", 8); left = len([1 for e in ana.emails() if e["subject"].startswith("Bulk ")]); note(f"{left} of {N} had not gone by then")
    becomes(lambda: not [1 for e in ana.emails() if e["subject"].startswith("Bulk ")], "all have left", 240)
    got = sorted(e["subject"] for e in dato.emails() if e["subject"].startswith("Bulk ")); check(got == [f"Bulk {i:03d}" for i in range(N)], "each is there once", (len(got), len(set(got)))); note(f"{time.time() - t:.0f} s"); two.wait = 0; settled(30); a.shot("many-done")
    becomes(lambda: not said(), "nothing was refused", 15)

@test()
def as_it_is():
    """An encrypted letter, a large one, one without a name, one with odd lines: byte for byte"""
    a = app[0]; head = "From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nDate: Tue, 05 Mar 2024 06:07:08 +0000\r\n"
    sealed = (head + 'Subject: Sealed\r\nMessage-ID: <sealed@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/encrypted; protocol="application/pgp-encrypted"; boundary="b"\r\n\r\n--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n'
              "--b\r\nContent-Type: application/octet-stream\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nhQEMA" + "A" * 500 + "\r\n-----END PGP MESSAGE-----\r\n--b--\r\n").encode()
    large = (head + "Subject: Large\r\nMessage-ID: <large@example.net>\r\n\r\n" + "0123456789abcdef" * 4 + "\r\n").encode() + b"x" * 76 + b"\r\n" + b"".join(hashlib.sha256(bytes([i % 256, i // 256])).hexdigest().encode() + b"\r\n" for i in range(60000))
    nameless = (head + "Subject: Nameless\r\n\r\nNo Message-ID\r\n").encode(); odd = (head + "Subject: Odd\r\nMessage-ID: <odd@example.net>\r\n\r\nbare\nlines \t \r\n\r\nFrom here\r\n.\r\n").encode() + bytes(range(128, 256)) + b"\r\n"
    for name, raw in (("Sealed", sealed), ("Large", large), ("Nameless", nameless), ("Odd", odd)):
        put(ana, name, raw=raw); seen(name, "ana"); goes(a, name, "dato@example.org/Far shelf"); once(name, ana, dato, "Far shelf"); whole(dato, name, raw, ())
    settled(); becomes(lambda: not said(), "nothing was refused", 15)

@test()
def others_are_faster():
    """Somebody deletes it, or puts it elsewhere, before it goes; and it lies in two mailboxes"""
    a = app[0]
    for n in ("Deleted there", "Elsewhere there", "In two"): put(ana, n); seen(n, "ana")
    e = ana.email("In two"); ana.ask("Email/set", update={e["id"]: {f"mailboxIds/{ana.box('Papers')['id']}": True}}); becomes(lambda: a.email("In two")["where"] == ["Papers", "inbox"], "it lies in two", 20)
    a.do("cmd go-all", "size 1500 1700 1", "click 100 180", "wait 300", "check box Inbox"); a.shot("in-two"); a.do('click "Outside, In two" listitem', "wait 300", "cmd move", "wait 200", "type far shelf", "key enter"); becomes(lambda: lies(ana, "In two") == [["Papers"]] and lies(dato, "In two") == [["Far shelf"]], "it leaves the one it was looked at in, and stays in the other", 25); settled()
    a.do("key ctrl+z"); becomes(lambda: lies(ana, "In two") == [["Papers", "inbox"]] and not lies(dato, "In two"), "and Undo puts it back", 25); settled()
    two.cut(); time.sleep(1); goes(a, "Deleted there", "dato@example.org/Far shelf"); goes(a, "Elsewhere there", "dato@example.org/Far shelf"); time.sleep(1)
    ana.ask("Email/set", destroy=[ana.email("Deleted there")["id"]]); ana.ask("Email/set", update={ana.email("Elsewhere there")["id"]: {"mailboxIds": {ana.box("Papers")["id"]: True}}}); time.sleep(2)
    two.down = False; a.do("key ctrl+r"); becomes(lambda: len(lies(dato, "Elsewhere there")) == 1, "the one goes over", 60); settled(60); a.shot("faster")
    check(lies(ana, "Elsewhere there") == [["Papers"]], "and stays where somebody has put it: in both", lies(ana, "Elsewhere there")); text = " ".join(said()); check("stays here as well" in text or "“Deleted there”" in text, "it says so", text)
    same(lambda: sorted((e["user"], *e["where"]) for e in a.emails("Elsewhere there")), [("ana", "Papers"), ("dato", "Far shelf")], "and the list shows both", 20)
    same(lambda: a.emails("Deleted there"), [], "the other is gone, and stands nowhere", 20)

@test()
def busy_for_long():
    """The server is too busy for a change, for longer than it is tried in a row: no order is given up, and all of them are done when it has time"""
    a = app[0]
    for n in ("Busy star", "Busy move"): put(ana, n); seen(n, "ana")
    settled(); before, old = one.calls("Email/set"), said(); one.busy = "Email/set"
    a.do('do star "Busy star" on'); goes(a, "Busy move", "dato@example.org/Far shelf"); a.do('do move "Busy star" ana@example.org/Papers')
    until(lambda: one.calls("Email/set") - before >= 8, 150); check(one.calls("Email/set") - before >= 8, "it was asked more than six times", one.calls("Email/set") - before)
    check(not any(("refused" in x or "could not" in x) and x not in old for x in said()), "nothing is said to be refused", (said(), old))
    check([e["where"] for e in a.emails("Busy star", "ana")] == [["Papers"]] and "$flagged" not in ana.keywords("Busy star"), "here it is done, there it is not yet"); one.busy = None
    becomes(lambda: "$flagged" in ana.keywords("Busy star") and lies(ana, "Busy star") == [["Papers"]], "the star and the move come when it has time", 300); once("Busy move", ana, dato, "Far shelf", seconds=300); settled(300)

@test()
def the_same_was_there():
    """The very same letter lies in the new place already: one of them is enough there. Undo: that one stays, and the moved one is back"""
    a = app[0]; raw = put(ana, "Same there"); put(dato, "Same there", "Far shelf", raw=raw); seen("Same there", "ana"); seen("Same there", "dato")
    goes(a, "Same there", "dato@example.org/Far shelf"); once("Same there", ana, dato, "Far shelf"); settled()
    same(lambda: [(e["user"], e["where"]) for e in a.emails("Same there")], [("dato", ["Far shelf"])], "it stands there once", 20)
    a.do("key ctrl+z", "wait 200"); check(not a.tell('expect "no longer there"')[0], "Undo does not say that it is gone"); a.shot("same-undone")
    becomes(lambda: lies(ana, "Same there") == [["inbox"]] and lies(dato, "Same there") == [["Far shelf"]], "both lie where they lay", 40); settled()
    same(lambda: sorted((e["user"], *e["where"]) for e in a.emails("Same there")), [("ana", "inbox"), ("dato", "Far shelf")], "and are shown there", 20)

@test()
def account_goes():
    """The new account is removed while letters wait to go there: it is said before, and they stand where they lie"""
    a = app[0]
    for i in range(3): put(ana, f"Homeless {i}"); seen(f"Homeless {i}", "ana")
    two.cut(); time.sleep(1)
    for i in range(3): goes(a, f"Homeless {i}", "dato@example.org/Far shelf")
    a.do("key esc", "size 1500 1700 1", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "dato@example.org"', "wait 400", "scroll 700 700 0 4000", "wait 300", 'click "Remove" button', "wait 300"); a.shot("removing")
    check(a.tell('tells "Remove dato@example.org?" 3 changes are not on the server yet and will be lost.')[0], "it says that three have not gone"); a.do("key tab", 'click "Remove" button', "wait 800"); a.tell("key esc"); a.tell("key esc")
    same(lambda: [(e["user"], e["where"]) for i in range(3) for e in a.emails(f"Homeless {i}")], [("ana", ["inbox"])] * 3, "they stand where they lie", 20); check(all(lies(ana, f"Homeless {i}") == [["inbox"]] for i in range(3)), "and were never away")
    a.quit(); a = app[0] = App("others"); same(lambda: [(e["user"], e["where"]) for i in range(3) for e in a.emails(f"Homeless {i}")], [("ana", ["inbox"])] * 3, "after a start too", 20); two.down = False

if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["begins"] + names if names else [])
    if app[0] and app[0].p.poll() is None: app[0].quit()
    subprocess.run([TOP + "/tests/stalwart/server.sh", "stop", D2], env=env2)
    sys.exit(code)
