"""A server that answers badly for a moment (an empty session, half an answer, 500, 503, a page of HTML), and shares that are taken back and given again,
while somebody sends, writes, stars and moves. Afterwards nothing of the person's own account is lost: what waited goes out, once; drafts, letters, stars and
mailboxes are the same here and on the server.   RUN=moody.py tests/app/withdraw.sh [part of a test's name]    MOODS=...  END=stay,quit,kill    Found by "chaos"."""
import sys
sys.dont_write_bytecode = True
import http.client, http.server, random, socket, socketserver, struct, urllib.parse, zlib
import kit, world
from kit import *
from world import *
UP = urllib.parse.urlparse(URL)

class Moody(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True; allow_reuse_address = True; request_queue_size = 64
    def __init__(self):
        self.mood, self.turn, self.met, self.streams, self.lies = "", 0, 0, set(), []
        super().__init__(("127.0.0.1", 0), Ask); self.base = f"http://127.0.0.1:{self.server_port}"
        threading.Thread(target=self.serve_forever, daemon=True).start()
    def handle_error(self, *_): pass
    def set(self, mood):
        """Another mood; the program looks for a new session (the number in sessionState), and what listens is cut off"""
        self.mood, self.turn, self.met = mood, self.turn + 1, 0
        for s in list(self.streams):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass

class Ask(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *_): pass
    def say(self, code, body, kind="application/json", more=(), cut=False):
        self.send_response(code); self.send_header("Content-Type", kind); self.send_header("Content-Length", str(len(body)))
        for k, v in more: self.send_header(k, v)
        if getattr(self.server, "closes", False): self.send_header("Connection", "close"); self.close_connection = True # closes.py: each connection, behind its answer
        self.end_headers(); self.wfile.write(body[:len(body) // 2] if cut else body); self.wfile.flush()
        if cut: self.close_connection = True; self.connection.shutdown(socket.SHUT_RDWR)
    def do_POST(self): self.do_GET(self.rfile.read(int(self.headers.get("Content-Length") or 0)))
    def do_GET(self, body=None):
        S = self.server; mood = S.mood; path = self.path
        what = "session" if re.search(r"session|well-known", path) else "api" if body is not None and "upload" not in path else "upload" if body is not None else "events" if "event" in path else "blob"
        side, _, how = mood.partition(":")
        hit = side in (what, "all")
        if hit: S.met += 1; S.lies.append((what, how))
        if hit and how in ("500", "502", "503", "401", "403", "404", "429"): return self.say(int(how), b'{"type":"about:blank","status":%s,"detail":"moody"}' % how.encode(), "application/problem+json", [("Retry-After", "1")] if how in ("503", "429") else [])
        if hit and how == "html": return self.say(200, b"<html><body>Please sign in to the hotel network</body></html>", "text/html")
        if hit and how == "nothing": return self.say(200, b"")
        if hit and how == "braces": return self.say(200, b"{}")
        if hit and how == "hang": time.sleep(getattr(S, "hang", 4)); self.close_connection = True; return
        if hit and how == "late": time.sleep(2) # and then as it should be
        if hit and how == "words" and body and b"BodyValues" in body: time.sleep(4) # only the words of letters come late
        c = http.client.HTTPConnection(UP.hostname, UP.port, timeout=None if what == "events" else 60)
        try:
            c.request(self.command, path, body, {k: v for k, v in self.headers.items() if k.lower() not in ("host", "connection", "accept-encoding", "content-length")}); r = c.getresponse()
            if what == "events":
                self.send_response(r.status); self.send_header("Content-Type", r.headers.get("Content-Type", "")); self.send_header("Connection", "close"); self.end_headers(); self.close_connection = True
                S.streams.add(self.connection)
                try:
                    while d := r.read1(65536): self.wfile.write(d); self.wfile.flush()
                except OSError: pass
                S.streams.discard(self.connection); return
            data = r.read()
            if body and getattr(S, "answer", 0) and b"Email/set" in body: time.sleep(S.answer) # done, and the answer takes its time
            if body and r.status == 400 and os.environ.get("ASKED"): print("    asked:", body[:900], "\n    answer:", data[:300], flush=True)
            if hit and how == "slow": # half of it, and the rest later
                self.send_response(r.status); self.send_header("Content-Length", str(len(data))); self.send_header("Connection", "close"); self.end_headers(); self.close_connection = True
                self.wfile.write(data[:len(data) // 2]); self.wfile.flush(); time.sleep(12); self.wfile.write(data[len(data) // 2:]); return
        except OSError: self.close_connection = True; return
        finally: c.close()
        kind = r.headers.get("Content-Type", "application/json")
        if r.status == 200 and what == "session":
            j = json.loads(data)
            for k in ("apiUrl", "downloadUrl", "uploadUrl", "eventSourceUrl"): j[k] = re.sub(r"^\w+://[^/]*", S.base, j[k])
            j["state"] = f"{j.get('state')}-{S.turn}"; mine = j["primaryAccounts"].get("urn:ietf:params:jmap:mail")
            if hit:
                if how == "nobody": j["accounts"] = {}; j["primaryAccounts"] = {}
                if how == "notme": j["accounts"].pop(mine, None); j["primaryAccounts"] = {}
                if how == "notme2": j["accounts"].pop(mine, None) # still named as the first one
                if how == "nomail": j["accounts"][mine]["accountCapabilities"].pop("urn:ietf:params:jmap:mail", None); j["primaryAccounts"].pop("urn:ietf:params:jmap:mail", None)
                if how == "nosend": j["accounts"][mine]["accountCapabilities"].pop("urn:ietf:params:jmap:submission", None); j["primaryAccounts"].pop("urn:ietf:params:jmap:submission", None); j["capabilities"].pop("urn:ietf:params:jmap:submission", None)
                if how == "noshares": j["accounts"] = {mine: j["accounts"][mine]}
                if how == "nocaps": j["capabilities"] = {}
            data = json.dumps(j).encode()
        if r.status == 200 and what == "api":
            j = json.loads(data); j["sessionState"] = f"{j.get('sessionState')}-{S.turn}"; m = j["methodResponses"]
            if hit:
                if how == "none": j["methodResponses"] = []
                if how == "half": j["methodResponses"] = m[:len(m) // 2]
                if how == "unavailable": j["methodResponses"] = [["error", {"type": "serverUnavailable"}, x[2]] for x in m]
                if how == "fail": j["methodResponses"] = [["error", {"type": "serverFail", "description": "moody"}, x[2]] for x in m]
                if how == "partial": j["methodResponses"] = [["error", {"type": "serverPartialFail"}, x[2]] for x in m]
                if how == "noaccount": j["methodResponses"] = [["error", {"type": "accountNotFound"}, x[2]] for x in m]
                if how == "forbidden": j["methodResponses"] = [["error", {"type": "forbidden"}, x[2]] for x in m]
                if how == "emptylists":
                    for x in m:
                        if x[0].endswith("/get"): x[1]["list"] = []; x[1]["notFound"] = []
                        if x[0].endswith("/query"): x[1]["ids"] = []; x[1]["total"] = 0
                if how == "notset": # carried out, but the answer does not say so
                    for x in m:
                        if x[0].endswith("/set"): [x[1].pop(k, None) for k in ("created", "updated", "destroyed")]
            data = json.dumps(j).encode()
        self.say(r.status, data, kind, cut=hit and how == "cut") # cut: carried out, half of the answer arrives

moody = None
# One of each kind, for the gate (it has an hour for this file); MOODS=all: the others too, which take the same ways through the program
SOME = "session:nobody,session:notme,session:nomail,session:nosend,session:nocaps,session:html,session:cut,session:401,api:none,api:half,api:noaccount,api:emptylists,api:notset,api:cut,api:503,api:404,api:hang,all:html,all:cut,all:404,upload:500,upload:cut"
ALL = "session:braces,session:nobody,session:notme,session:notme2,session:nomail,session:nosend,session:nocaps,session:nothing,session:html,session:cut,session:500,session:503,session:401,session:403,session:404,api:none,api:half,api:unavailable,api:fail,api:partial,api:noaccount,api:forbidden,api:emptylists,api:notset,api:nothing,api:braces,api:html,api:cut,api:500,api:503,api:429,api:401,api:404,api:hang,all:500,all:503,all:html,all:cut,all:404,upload:500,upload:cut"
MOODS = {"some": SOME, "all": ALL}.get(os.environ.get("MOODS", "some"), os.environ.get("MOODS", "")).split(",")
ENDS = os.environ.get("END", "stay").split(",")

@test("shares")
def begins():
    """ana's account through the moody server; beka shares two mailboxes with her"""
    global moody
    moody = Moody()
    for i in range(12): deliver("ana", f"Own {i}")
    for b in ("Kept", "Taken"):
        check(beka.ask("Mailbox/set", create={"x": {"name": b, "shareWith": {ana.id: {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems")}}}}).get("created"), f"{b} is shared")
        for i in range(3): deliver("beka", f"{b} {i}")
        until(lambda: beka.email(f"{b} 2"), 10)
        for i in range(3): beka.ask("Email/set", update={beka.email(f"{b} {i}")["id"]: {"mailboxIds": {beka.box(b)["id"]: True}}})
    ana.ask("Mailbox/set", create={"x": {"name": "Shelf"}})
    a = App("one"); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("Own 11"), "her letters are here", 20); a.quiet(); a.quit()
    f = f"{DIR}/one/data/fosta/accounts.json"; j = json.load(open(f)); u = j["accounts"][0]["url"]
    j["accounts"][0]["url"] = re.sub(r"^\w+://[^/]*", moody.base, u); json.dump(j, open(f, "w"))
    app[0] = App("one"); check(steady(), "through the other door it is the same account", (u, app[0].model("none")["accounts"])); check(app[0].email("Kept 1") and app[0].email("Taken 1"), "and the shared letters")
    app[0].shot("moody-0")
def png(w, h):
    part = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
    return b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + part(b"IDAT", zlib.compress((b"\0" + b"\x20\x90\x40" * w) * h)) + part(b"IEND", b"")
PICTURE = png(120, 80) # not 1 x 1: that is taken for a tracker, and is not shown again when the draft is opened
def steady(seconds=60):
    def ok():
        m = app[0].model("none"); return m["accounts"] and all(x["state"] == 0 for x in m["accounts"]) and not m["outbox"]
    return until(ok, seconds, .2) and app[0].quiet(seconds)
def writing(): return json.loads(app[0].tell("writing")[1])
def letter(subject, words, send, picture=False):
    a = app[0]; a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}", "wait 100")
    if picture:
        with open(DIR + "/pic.png", "wb") as f: f.write(PICTURE)
        a.do(f"clip image/png {DIR}/pic.png", "key ctrl+v")
    a.do("key ctrl+enter" if send else "wait 1200", "wait 150")
    if not send: a.tell("key esc"); a.tell("wait 200")
def gone(subject): return [e for e in beka.emails(subject)]
def drafts(subject): return [e for e in ana.emails(subject, full=True) if "$draft" in e["keywords"]]
def back(how=None): # ends and begins anew
    if how == "quit":
        app[0].p.send_signal(signal.SIGTERM)
        try: app[0].p.wait(30)
        except subprocess.TimeoutExpired: check(False, "it ends"); app[0].kill()
    elif how == "kill": app[0].kill()
    app[0] = App("one")

def one_mood(mood, end, n):
    a = app[0]; tag = f"{mood} {end}"; k = f"{re.sub('[^a-z0-9]', '', mood)}{end}{n}"; own = {e["subject"] for e in ana.emails() if "$draft" not in e["keywords"]}; star, move = f"Own {n % 6}", f"Own {6 + n % 6}"
    a.do("key esc", "cmd go-inbox", "wait 100")
    letter(f"before {k}", "Beforewords", True)            # on its way when it begins
    moody.set(mood); time.sleep(.3)
    up = mood.startswith("upload"); letter(f"during {k}", "Duringwords", True, up)
    if up: # A letter does not go without its picture, and not behind one's back later: Send stops, a dialog says why, and it stays to be sent again
        check(until(lambda: a.tell('expect "could not be uploaded"')[0] or a.tell('expect "“Picture 1.png” could not be uploaded" dialog')[0] or "could not be uploaded" in a.tell("print")[1] or a.tell('expect "Keep writing" button')[0], 20), f"{tag}: a dialog says that the picture could not be uploaded"); a.shot(f"moody-{k}-says")
        a.do('click "Keep writing" button', "wait 300"); check([w["subject"] for w in writing()] == [f"during {k}"], f"{tag}: and the letter is still open", writing()); a.do("key esc", "wait 400"); check(not writing(), f"{tag}: closed, it is kept", writing())
    letter(f"draft {k}", "Draftwords", False)
    was = "$flagged" in (ana.keywords(star) or ()); at = ana.where(move)
    a.tell(f'click "Outside, {star}" listitem'); a.tell("wait 200"); a.tell("cmd star"); a.tell("wait 300")
    if at == ["inbox"]: a.tell(f'drag "Outside, {move}" listitem "Shelf" treeitem'); a.tell("wait 200")
    time.sleep(3.5)
    m = app[0].model("none"); app[0].shot(f"moody-{k}"); told = m["accounts"] and m["accounts"][0].get("error") # a refusal is told when it happens, and not once more after another start
    if end != "stay":
        back(end); time.sleep(2.5); app[0].shot(f"moody-{k}-again")
    met = moody.met; moody.set("")
    refused = until(lambda: steady(.1) or [o for o in app[0].model("none")["outbox"] if o["state"] == 2], 90, .3)
    if type(refused) is list and refused: # refused for good, as far as the program knows: it is kept, it is said, and can be sent again
        app[0].shot(f"moody-{k}-refused"); stuck = len([o for o in app[0].model("none")["outbox"] if o["state"] == 2])
        # The bar changes after 20 s, and an expect waits for a second: one round of them can miss both, so there may be more
        check(until(lambda: any(app[0].tell(f'expect "{w}"')[0] for w in ("Show", "Try again", "The server", "The draft", "Your letter “", "This exists")), 12), f"{tag}: that it was refused is said")
        check(until(lambda: app[0].tell('expect "Show" button')[0] and app[0].tell(f'expect "{stuck} letters could not be sent." alert' if stuck > 1 else 'expect "Your letter “" alert')[0], 30), f"{tag}: and then the bar speaks of the letters, with Show", stuck); note(f"{tag}: refused: {[(o['subject'], o.get('error')) for o in refused]}")
        for o in app[0].model("none")["outbox"]: app[0].do(f'do outbox-retry "{o["subject"]}"', "wait 300")
    elif not refused and app[0].model("none")["accounts"][0]["state"] == 3: note(f"{tag}: it asks for the password again; what waits is kept: {[o['subject'] for o in app[0].model('none')['outbox']]}"); app[0].tell("cmd refresh")
    if not check(steady(90), f"{tag}: it finds its way back", (app[0].model("none")["accounts"], app[0].model("none")["outbox"])):
        app[0].shot(f"moody-{k}-stuck"); app[0].tell("cmd refresh"); check(steady(60), f"{tag}: after Ctrl+R"); 
        if not steady(1): back("quit"); check(steady(60), f"{tag}: after another start")
    time.sleep(.6)
    if up: # it has waited for the person: now, and only now, it goes, with its picture
        s = f"during {k}"; until(lambda: drafts(s), 20); check(not gone(s) and len(drafts(s)) == 1, f"{tag}: the letter with the picture has not gone by itself, and is among the drafts once", (len(gone(s)), len(drafts(s))))
        until(lambda: app[0].email(s, "ana"), 20)
        if not [w for w in writing() if w["subject"] == s]: app[0].do(f"draft {app[0].email(s, 'ana')['id']}")
        until(lambda: [w for w in writing() if w["subject"] == s], 12); app[0].tell("wait 1500"); app[0].do('click "Letter" text', "key ctrl+enter"); until(lambda: gone(s), 40)
        e = beka.email(s, full=True); check(e and any((f["type"] or "").startswith("image/") for f in e["attachments"]), f"{tag}: sent again it arrives with its picture", e and e["attachments"]); steady(30)
    for s, w in (("before", "Beforewords"), ("during", "Duringwords")):
        until(lambda: gone(f"{s} {k}"), 15); g = gone(f"{s} {k}"); here = [w["subject"] for w in writing()]
        if len(g) != 1: app[0].shot(f"moody-{k}-{s}")
        check(len(g) == 1, f"{tag}: the letter written {s} it has arrived once", (len(g), "drafts", len(drafts(f"{s} {k}")), "open", here, app[0].model("none")["accounts"]))
    until(lambda: drafts(f"draft {k}"), 10); d = drafts(f"draft {k}")
    check(len(d) == 1 and "Draftwords" in str(d[0]["bodyValues"]), f"{tag}: the draft is there once", (len(d), [x["subject"] for x in writing()]))
    now = "$flagged" in (ana.keywords(star) or ()); check(now != was or told, f"{tag}: the star is there, or its refusal was told when it happened", (was, now, star))
    if app[0].model("none")["accounts"] and not until(lambda: all((app[0].email(x) or {}).get("where") for x in own if x.startswith("Own")), 70, .5): app[0].shot(f"moody-{k}-unseen"); check(False, f"{tag}: her letters lie in their mailboxes again by themselves, within 70 s"); app[0].tell("cmd refresh"); note(f"after Ctrl+R: {bool(until(lambda: all((app[0].email(x) or {}).get('where') for x in own if x.startswith('Own')), 30, .5))}")
    if app[0].model("none")["accounts"] and not all((app[0].email(x) or {}).get("where") for x in own if x.startswith("Own")): back("quit"); note(f"after another start: {bool(until(lambda: all((app[0].email(x) or {}).get('where') for x in own if x.startswith('Own')), 70, .5))}")
    lost = own - {e["subject"] for e in ana.emails()}; check(not lost, f"{tag}: nothing is gone from the server", lost)
    if at == ["inbox"]: note(f"{tag}: {move} is in {ana.where(move)}, met {met}")
    else: ana.ask("Email/set", update={ana.email(move)["id"]: {"mailboxIds": {ana.box(role="inbox")["id"]: True}}})
    # What Fosta did itself agrees soon. What another program moves meanwhile (above) comes with the push; that was just cut off and waits longer each time
    # (jmap_backoff), and until it stands Fosta looks once a minute (jmap_poll): 60 s, and some for the look itself
    agree_on(ana, app[0], f"{tag}: here and there are the same", 10 if at == ["inbox"] else 65)
    if not check(met, f"{tag}: the mood was met at all"): pass
    until(lambda: app[0].email("Kept 1") and app[0].email("Taken 1"), 15); check(app[0].email("Kept 1") and app[0].email("Taken 1"), f"{tag}: and the shared letters are there")

@test("moods")
def in_every_mood():
    for n, (end, mood) in part(enumerate(((e, m) for e in ENDS for m in MOODS), 1)):
        try: one_mood(mood, end, n)
        except (EOFError, BrokenPipeError, TimeoutError) as e:
            check(False, f"{mood} {end}: the program is there", str(e)[:1500]); moody.set("")
            try: app[0].kill()
            except Exception: pass
            back()

@test("438", "439", "440")
def shares_come_and_go():
    """Taken back and given again, by chance, while the person writes, sends and tidies up in the own account"""
    rnd = random.Random(int(os.environ.get("SEED", 1))); rounds = int(os.environ.get("ROUNDS", 25)); box = {b: beka.box(b)["id"] for b in ("Kept", "Taken")}
    rights = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems")}; shared = {"Kept": True, "Taken": True}; sent, kept = [], []
    def share(b, on): shared[b] = on; beka.ask("Mailbox/set", update={box[b]: {"shareWith": {ana.id: rights} if on else {}}})
    stop = threading.Event(); r2 = random.Random(rnd.random())
    def owner():
        while not stop.wait(r2.uniform(.1, 1.2)): b = r2.choice(("Kept", "Taken")); share(b, not shared[b])
    t = threading.Thread(target=owner, daemon=True); t.start()
    for i in range(rounds):
        a = app[0]; what = rnd.choice(("send", "send", "draft", "star", "look", "look", "moody", "quit", "kill", "wait"))
        if what == "send": letter(f"share {i}", f"Sharewords{i}", True); sent.append(f"share {i}")
        elif what == "draft": letter(f"sketch {i}", f"Sketch{i}", False); kept.append(f"sketch {i}")
        elif what == "star": a.do("key esc", "cmd go-inbox", "wait 100"); a.tell(f'click "Outside, Own {rnd.randrange(12)}" listitem'); a.tell("cmd star")
        elif what == "look": a.tell("key esc"); a.tell(f'click "{rnd.choice(("Kept", "Taken"))}" treeitem'); a.tell("wait 200"); a.tell("key j"); a.tell("key enter"); a.tell("wait 200")
        elif what == "moody": moody.set(rnd.choice(("session:nobody", "session:noshares", "session:notme", "session:braces", "session:500", "api:half", "api:noaccount", "all:503", "api:cut"))); time.sleep(rnd.uniform(.3, 2)); moody.set("")
        elif what in ("quit", "kill") and rnd.random() < .5: time.sleep(1); back(what)
        else: a.tell(f"wait {rnd.randrange(100, 1500)}")
    stop.set(); t.join(); [share(b, True) for b in box]; moody.set("")
    check(steady(90), "it comes to rest", app[0].model("none")); app[0].shot("moody-shares")
    for s in sent: until(lambda: gone(s), 10); check(len(gone(s)) == 1, f"{s} has arrived once", (len(gone(s)), len(drafts(s))))
    for s in kept:
        t = time.time(); until(lambda: drafts(s), 30); n = len(drafts(s)); took = time.time() - t # closed a moment ago it is saved in its own time; twice would be a fault at any moment
        if took > 1: note(f"{s}: on the server after {took:.1f} s more")
        if not check(n == 1, f"{s} is kept once", (n, "here", app[0].email(s, "ana"), "open", [w["subject"] for w in writing()], app[0].model("none")["accounts"][0])): app[0].shot(f"moody-{s.replace(' ', '-')}")
    agree_on(ana, app[0], "the own account is the same here and there")
    becomes(lambda: all(app[0].email(f"{b} {i}") for b in box for i in range(3)), "440: all shared letters are here again", 90) or app[0].shot("moody-shares-missing")
    share("Taken", False); becomes(lambda: not app[0].email("Taken 1"), "438: the letters of a mailbox taken back go", 90) or app[0].shot("moody-ghost"); check(app[0].email("Kept 1"), "and those of the other one stay")
    share("Taken", True); becomes(lambda: app[0].email("Taken 1"), "440: and come back with it", 90) or app[0].shot("moody-not-back")

@test("457")
def emptied_elsewhere():
    """What another program deletes goes here, too, and soon: a large mailbox emptied, one deleted with its letters, the inbox itself, and all of it while Fosta was off"""
    a = app[0]; steady(); inbox = ana.box(role="inbox")["id"]
    def fill(name, n):
        box = ana.box(name) or (ana.ask("Mailbox/set", create={"x": {"name": name}}), ana.box(name))[1]; ids = []
        for k in range(0, n, 100): # not by upload, which Stalwart counts
            made = ana.ask("Email/set", create={f"c{i}": {"mailboxIds": {box["id"]: True}, "keywords": {}, "from": [{"name": "Outside", "email": "outside@example.net"}], "subject": f"{name} {i}", "bodyStructure": {"type": "text/plain", "partId": "t"}, "bodyValues": {"t": {"value": f"Words {i}"}}} for i in range(k, min(n, k + 100))})
            ids += [x["id"] for x in made["created"].values()]
        app[0].tell("cmd refresh"); check(until(lambda: here(name) == n, 60, .2), f"{name}: {n} letters are here", here(name)); return ids
    here = lambda name: sum(re.fullmatch(name + r" \d+", e["subject"] or "") is not None for e in app[0].model(name)["emails"])
    def destroy(ids):
        for i in range(0, len(ids), 100): ana.ask("Email/set", destroy=ids[i:i + 100])
    def goes(name, what, seconds=20):
        t = time.time(); ok = until(lambda: here(name) == 0, 120, .1); took = time.time() - t; note(f"{what}: gone here after {took:.1f} s"); check(ok and took < seconds, f"{what}: gone here soon", (here(name), took))
    destroy(fill("Big", 1200)); goes("Big", "1200 letters of one mailbox deleted elsewhere"); a = app[0]; becomes(lambda: next(b for b in app[0].model("none")["boxes"] if b["name"] == "Big")["total"] == 0, "and its number is 0", 20)
    fill("Whole", 300); ana.ask("Mailbox/set", destroy=[ana.box("Whole")["id"]], onDestroyRemoveEmails=True); goes("Whole", "a mailbox deleted elsewhere with 300 letters"); check(not [b for b in app[0].model("none")["boxes"] if b["name"] == "Whole"], "and the mailbox is gone")
    def again(name, what): # first it must be seen that they come back from the disk, or that they are gone says nothing
        moody.set("all:503"); back(); was = until(lambda: here(name), 20); check(was, f"{what}: with a server that does not answer they are still here", was); t = time.time(); moody.set(""); app[0].tell("cmd refresh"); goes(name, what, 30); time.sleep(3); check(here(name) == 0 and until(lambda: app[0].email("Own 5"), 10), f"{what}: and stay away, the others are here")
    ids = fill("Off", 700); app[0].quit(); destroy(ids); again("Off", "700 letters deleted while it was off")
    ids = fill("Killed", 300); app[0].kill(); destroy(ids); ana.ask("Mailbox/set", destroy=[ana.box("Killed")["id"]]); again("Killed", "300 letters and their mailbox, after a kill")
    # the inbox emptied to the last letter: this must be believed
    own = {e["id"]: e for e in ana.emails(box=inbox)}; ana.ask("Email/set", update={i: {"mailboxIds": {ana.box("Shelf")["id"]: True}} for i in own}); t = time.time(); ok = until(lambda: not [e for e in app[0].model("Own")["emails"] if "inbox" in (app[0].email(e["subject"]) or {}).get("where", [])], 120, .2); note(f"the whole inbox moved away: seen after {time.time() - t:.1f} s"); check(ok and time.time() - t < 20, "the inbox emptied elsewhere is empty here")
    ana.ask("Email/set", update={i: {"mailboxIds": {inbox: True}} for i in own}); check(until(lambda: all((app[0].email(e["subject"]) or {}).get("where") == ["inbox"] for e in own.values() if e["subject"].startswith("Own")), 60, .2), "and comes back"); agree_on(ana, app[0], "at the end")

@test("457")
def how_soon_afterwards():
    """After a bad moment another program moves a letter: how long until it is seen here, and does it always come"""
    shelf, inbox = ana.box("Shelf")["id"], ana.box(role="inbox")["id"]; steady(); worst = 0
    for mood in ("", "session:html", "session:cut", "session:500", "session:503", "session:nothing", "session:401", "all:503", "all:cut", "all:hang") if os.environ.get("MOODS") == "all" else ("", "session:nothing", "all:cut"):
        for stays in (2, 12) if os.environ.get("MOODS") == "all" else (2,):
            moody.set(mood); time.sleep(stays); moody.set(""); seen = []
            for k in range(3):
                x = ana.email("Own 6"); to = "Shelf" if inbox in x["mailboxIds"] else "inbox"; ana.ask("Email/set", update={x["id"]: {"mailboxIds": {shelf if to == "Shelf" else inbox: True}}}); t = time.time()
                ok = until(lambda: [w.lower() for w in (app[0].email("Own 6") or {}).get("where", [])] == [to.lower()], 150, .1); seen.append(round(time.time() - t, 1) if ok else None); check(ok, f"{mood or 'no mood'} for {stays} s: move {k + 1} is seen at all", app[0].model("none")["accounts"][0])
            note(f"{mood or 'no mood'} for {stays} s: seen after {seen} s"); worst = max([worst] + [v for v in seen if v])
    check(worst < 65, "never later than the look once a minute, which stands in for a push that was cut off", worst)

@test("318")
def one_break_after_quiet():
    """The usual case: the stream stood for a while and breaks once (a server that is started anew)"""
    shelf, inbox = ana.box("Shelf")["id"], ana.box(role="inbox")["id"]; steady(); time.sleep(65); moody.set(""); time.sleep(65); moody.set(""); time.sleep(.5) # the second break: the first comes after the start
    x = ana.email("Own 6"); to = "Shelf" if inbox in x["mailboxIds"] else "inbox"; ana.ask("Email/set", update={x["id"]: {"mailboxIds": {shelf if to == "Shelf" else inbox: True}}}); t = time.time()
    check(until(lambda: [w.lower() for w in (app[0].email("Own 6") or {}).get("where", [])] == [to.lower()], 100, .1), "seen"); took = time.time() - t; note(f"one break after more than a minute: seen after {took:.1f} s")
    # What changes before the push stands again is asked for as soon as the server has taken the request, not with its first ping after 30 s (473)
    check(took < 8, "as soon as the push stands again", took)

@test("456")
def another_program_puts_a_letter_in():
    """Email/import from elsewhere: 0.15.5 pushes nothing for it, so it is there with the look once a minute"""
    steady(); inbox = ana.box(role="inbox")["id"]; subject = "Put in from elsewhere"
    up = json.loads(ana.http(ana.session["uploadUrl"].replace("{accountId}", ana.id), f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: {subject}\r\nMessage-ID: <put-in@example.net>\r\n\r\nHello.\r\n".encode(), "message/rfc822"))
    ana.ask("Email/import", emails={"i": {"blobId": up["blobId"], "mailboxIds": {inbox: True}}}); t = time.time()
    check(until(lambda: app[0].email(subject), 100, .2), "seen"); took = time.time() - t; note(f"a letter that was put in: seen after {took:.1f} s")
    check(took < 66, "with the look once a minute at the latest", took)

@test("414")
def upload_fails_at_send():
    """Send, and the server does not take an attached file: a dialog says so, the letter stays open, and goes with the next Send, once and with its file (a picture in the text: in_every_mood, upload)"""
    with open(DIR + "/note.bin", "wb") as f: f.write(os.urandom(30000))
    for mood in ("upload:500", "upload:nothing"):
        a = app[0]; k = mood.replace(":", " ") + " file"; moody.set(mood)
        a.do("key esc", "cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {k}", 'click "Letter" text', "type Uploadwords ", f'drop "Letter" text {DIR}/note.bin', "wait 100", "key ctrl+enter")
        check(until(lambda: a.tell('expect "Keep writing" button')[0], 20), f"{k}: a dialog says that it did not go", writing()); a.shot(f"moody-{k.replace(' ', '-')}"); a.do('click "Keep writing" button', "wait 300")
        w = [x for x in writing() if x["subject"] == k]; check(w and w[0]["file_error"], f"{k}: the letter is open, and the file says what is wrong", writing())
        moody.set(""); time.sleep(3); check(not gone(k), f"{k}: it does not go behind one's back"); a.do('click "Letter" text', "key ctrl+enter"); until(lambda: gone(k), 40); time.sleep(1)
        e = beka.email(k, full=True); check(len(gone(k)) == 1 and [f["size"] for f in e["attachments"]] == [30000], f"{k}: sent again it arrives once, with its file", (len(gone(k)), e and e["attachments"], writing()))

@test("416", "410")
def account_removed_with_work():
    """The account goes while a file is saved, one is looked at, an export runs and a letter waits: everybody is told, the program lives, nothing half is left"""
    a = app[0]; big = "y" * 400000
    raw = "From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Heavy\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n--m\r\nContent-Type: text/plain\r\n\r\nTwo.\r\n"
    for n in ("one.bin", "two.txt"): raw += f"--m\r\nContent-Type: {'text/plain' if n.endswith('txt') else 'application/octet-stream'}; name={n}\r\nContent-Disposition: attachment; filename={n}\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(big.encode()).decode().replace("\n", "\r\n") + "\r\n"
    deliver("ana", "Heavy", raw=raw + "--m--\r\n"); until(lambda: a.email("Heavy"), 20)
    out = DIR + "/taken"; os.makedirs(out, exist_ok=True)
    a.quit(); f = f"{DIR}/one/config/fosta/settings"; t = re.sub(r"undo_send = \d+", "undo_send = 30", open(f).read()); open(f, "w").write(t); back(); steady() # time enough to be asked
    for round_, mood in enumerate(("blob:slow", "blob:hang", "all:hang")):
        a = app[0]; a.do("key esc", "cmd go-inbox", "wait 300", 'click "Outside, Heavy" listitem', "wait 900"); [os.remove(f"{out}/{f}") for f in os.listdir(out)]
        moody.set(mood); a.tell(f'do export "Own *" {out}/Own{round_}.mbox'); a.tell("wait 100"); a.tell('click "two.txt"'); a.tell("wait 300"); a.shot(f"moody-gone-{round_}-a"); a.tell("key esc")
        a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type farewell {round_}", 'click "Letter" text', "type Farewellwords", "wait 200", "key ctrl+enter", "wait 200")
        a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300"); a.tell('click "ana@example.org"'); a.tell("wait 300"); a.do("scroll 800 800 0 3000", "wait 300", 'click "Remove" button', "wait 300"); a.shot(f"moody-gone-{round_}-ask")
        asks = [w for w in ("letter", "draft", "only on this computer", "not been sent") if a.tell(f'expect "{w}"')[0]]; words = a.tell(f'tells "Remove ana@example.org?" 1 letter')[0]
        saving = a.model("none").get("exports", 0); check(not saving or a.tell('tells "Remove ana@example.org?" The export is not finished')[0], f"{mood}: it says that the export is not finished", saving)
        check(a.tell('expect "Keep the account" button')[0], f"{mood}: the safe answer is there"); a.do('click "Keep the account" button', "wait 300"); check(a.model("none")["accounts"] and a.model("none")["outbox"], f"{mood}: kept: the account and the letter that waits are there", a.model("none")["outbox"])
        a.do('click "Remove" button', "wait 300"); a.shot(f"moody-gone-{round_}-ask2"); a.do('click "Remove" button', "wait 700")
        a.shot(f"moody-gone-{round_}-b"); gone_ = until(lambda: not a.model("none")["accounts"], 10); check(gone_, f"{mood}: the account is gone", a.model("none")["accounts"])
        check(not a.tell('expect "Undo" button')[0], f"{mood}: no 'Sent to' stands over the welcome page")
        a.tell("wait 6000"); a.shot(f"moody-gone-{round_}-c"); moody.set("")
        left = sorted(os.listdir(out)); check(not [f for f in left if f.endswith(".part")], f"{mood}: no half file is left", left); check(all(open(f"{out}/{f}").read().count("\nFrom ") + 1 == 12 for f in left), f"{mood}: what stands there under its name is whole", [(f, open(f"{out}/{f}").read().count("\nFrom ") + 1) for f in left])
        time.sleep(4); here = len(gone(f'farewell {round_}')) + len(drafts(f'farewell {round_}')); check(here == 1 or asks, f"{mood}: a letter that still waits goes out or is kept, or the question says that it will be lost", (here, asks))
        check(a.p.poll() is None and "Sanitizer" not in a.tail(5000), f"{mood}: the program lives", a.tail(900)); log = a.tail(3000); note("the log says: " + " | ".join(l[-90:] for l in log.splitlines() if "no longer" in l or "left" in l)[:300])
        # and in again
        a.tell("key esc"); a.quit(); back(); a = app[0]
        a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); until(lambda: a.tell('expect "Open the inbox"')[0], 20); a.do("wait 300", 'click "Open the inbox"', "wait 300"); until(lambda: a.email("Heavy"), 20); a.quiet(); a.quit()
        f = f"{DIR}/one/data/fosta/accounts.json"; j = json.load(open(f)); j["accounts"][0]["url"] = re.sub(r"^\w+://[^/]*", moody.base, j["accounts"][0]["url"]); json.dump(j, open(f, "w")); app[0] = App("one"); steady()

if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["begins"] + (names or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]))
    world.end(); sys.exit(code)
