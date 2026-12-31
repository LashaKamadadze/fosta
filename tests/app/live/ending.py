"""The program ends while a sign-in is at work: a browser sign-in is being renewed, and the server has taken back the old one already (rotation); an account
was added a moment ago; two accounts, of which one hangs. At the next start nobody may be asked for anything again, and quitting takes no longer than
somebody waits.   RUN=ending.py tests/app/withdraw.sh [part of a test's name]    Found by "chaos"."""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
app = mm.app

class Door(Ask):
    """ana's server with a sign-in of its own in front: a code, access tokens, and refresh tokens that are good for once. Who shows an old one is thrown out"""
    def do_GET(self, body=None):
        S = self.server; path = self.path; form = {k: v[0] for k, v in urllib.parse.parse_qs((body or b"").decode("latin-1")).items()} if "/door/" in path else {}
        give = lambda j, code=200: self.say(code, json.dumps(j).encode())
        if ".well-known/oauth-authorization-server" in path or ".well-known/openid" in path:
            return give({"issuer": S.base, "token_endpoint": S.base + "/door/token", "device_authorization_endpoint": S.base + "/door/device", "registration_endpoint": S.base + "/door/register", "scopes_supported": ["offline_access", "urn:ietf:params:jmap:mail"]})
        if path == "/door/register": return give({"client_id": "fosta"}, 201)
        if path == "/door/device": return give({"device_code": "dc", "user_code": "WDJB-MJHT", "verification_uri": S.base + "/page", "interval": 1, "expires_in": 60})
        if path == "/door/token":
            if form.get("grant_type") == "refresh_token":
                S.asked.append(time.time()); time.sleep(S.think)
                if form.get("refresh_token") != f"rt{S.pair}": S.reused += 1; S.revoked = True
                if S.revoked: return give({"error": "invalid_grant"}, 400)
            S.pair += 1; S.good = f"at{S.pair}"; pair = S.pair; time.sleep(S.late) # from here on the old one is worth nothing, whether the answer arrives or not
            try: give({"access_token": f"at{pair}", "token_type": "Bearer", "expires_in": 3600, "refresh_token": f"rt{pair}"}); S.given.append(time.time())
            except OSError: S.unheard += 1
            return
        said = self.headers.get("Authorization", "")
        if said.startswith("Bearer ") and said != f"Bearer {S.good}" or not said: return self.say(401, b'{"type":"about:blank","status":401}', "application/problem+json", [("WWW-Authenticate", "Bearer")])
        if S.stuck: time.sleep(25); self.close_connection = True; return
        if body and b"EmailSubmission/set" in body and b'"create"' in body: S.sends += 1; time.sleep(S.hold)
        del self.headers["Authorization"]; self.headers["Authorization"] = S.basic
        super().do_GET(body)
def door(who=ana):
    d = Moody(); d.RequestHandlerClass = Door; d.basic = who.auth; d.pair, d.reused, d.unheard, d.revoked, d.good, d.asked, d.given, d.think, d.late = 0, 0, 0, False, "", [], [], 0, 0
    d.stuck, d.hold, d.sends = False, 0, 0
    return d
def in_by_code(a, d, who="ana"):
    a.do(f"type {who}@example.org", "key enter"); until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 20)
    a.do("wait 900");
    a.tell('click "Set up by hand"'); a.do("wait 400", 'click "Server"', "key ctrl+a", f"type {d.base}/jmap/session", "key enter", "wait 800"); a.shot("ending-hand")
    a.tell('click "Continue"'); until(lambda: a.tell('click "Code" tab')[0], 15); until(lambda: a.tell('expect "Get a code"')[0], 15) or a.shot("ending-no-code")
    a.do('click "Get a code"'); ok = until(lambda: a.tell('expect "Open the inbox"')[0], 25); a.shot("ending-in"); check(ok, f"{who} is signed in with a code")
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
def state(a): return [(x["email"], x["state"], x.get("error")) for x in a.model("none")["accounts"] if "@" in x["email"]]
def good(a, seconds=20): return until(lambda: state(a) and all(s == 0 for _, s, _ in state(a)), seconds)
def by_quit(a): a.p.stdin.write(b"cmd quit\n")
def by_term(a): a.p.send_signal(signal.SIGTERM)
def ended(a, how, most=9):
    t = time.time(); how(a)
    try: a.p.wait(30)
    except subprocess.TimeoutExpired: check(False, "it ends at all"); a.kill()
    t = time.time() - t; check(t < most, f"nobody waits for longer than {most} s", round(t, 1)); check(a.p.returncode == 0, "it ends well", (a.p.returncode, a.tail(900))); return t

@test("486")
def renewed_and_ended():
    """The server has given out the next sign-in, and the answer is still on its way when the program ends"""
    d = door(); a = App("renew"); a.do('expect "Welcome to Fosta"'); in_by_code(a, d); check(good(a), "connected", state(a))
    for late in [float(x) for x in os.environ.get("LATE", "0,0.4,1.5,4,7").split(",")]:
        for how in (by_quit, by_term):
            d.good = "nobody's"; d.late = late; n, m = len(d.asked), len(d.given); a.do("key ctrl+r")
            if not check(until(lambda: len(d.asked) > n, 45), f"late {late}: it asks for a new sign-in", state(a)): return
            t = ended(a, how); time.sleep(max(0, late - t) + .5); d.late = 0; a = App("renew"); ok = good(a); s = state(a)
            note(f"answer after {late} s, {how.__name__}: ended after {t:.1f} s, answers that came: {len(d.given) - m}; at the next start {s}, old one shown {d.reused} times")
            if not check(ok and not d.revoked, f"answer after {late} s, {how.__name__}: signed in at the next start", s):
                a.shot(f"ending-late-{late}-{how.__name__}"); a.quit(); d = door(); a = App(f"renew{late}{how.__name__}"); a.do('expect "Welcome to Fosta"'); in_by_code(a, d); good(a)
            time.sleep(1)
    a.quit()

@test("486")
def one_hangs_the_other_sends():
    """Two accounts: the server of the first does not answer at all, and the second is sending a letter that takes its time: it is not cut off for the first one's sake"""
    d = door(); a = App("two"); a.do('expect "Welcome to Fosta"'); in_by_code(a, d); good(a)
    e = door(beka); a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); in_by_code(a, e, "beka"); a.tell("key esc"); a.tell("wait 300"); check(good(a) and len(state(a)) == 2, "both are connected", state(a)); a.shot("ending-two")
    note(f"in this order: {[x[0] for x in state(a)]}")
    for slow, busy, who, other in ((d, e, "beka", "ana"), (e, d, "ana", "beka")):
        for take in (3.0,):
            s = f"Slowly from {who} {take}"; busy.hold = take; to = {"ana": beka, "beka": ana}[who]
            a.do("cmd compose", "wait 300"); a.do('click "From" button', "wait 200", f'click "{who}@example.org" option'); a.do("wait 200", 'click "To"', f"type {to.user}@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type Slowwords", "wait 1200"); a.shot(f"ending-two-{who}")
            busy.sends = 0; a.do("key ctrl+enter"); time.sleep(1); slow.stuck = True; slow.set(""); check(until(lambda: busy.sends, 25), f"{who}'s letter is on its way", a.model("none")["outbox"]); t = ended(a, by_quit); busy.hold = 0; slow.stuck = False; time.sleep(take + 1)
            came = len(to.emails(s)); a = App("two"); good(a, 30); time.sleep(4); box = [(o["subject"], o["state"], o.get("doubt"), o.get("error")) for o in a.model("none")["outbox"]]
            note(f"{other}'s server hangs, {who}'s needs {take} s: ended after {t:.1f} s; arrived {came}, after the next start {len(to.emails(s))}, still here {box}"); a.shot(f"ending-two-{who}-again")
            check(len(to.emails(s)) == 1 and not box, f"{who}'s letter has gone once, and nobody is asked about it", (len(to.emails(s)), box))
    a.quit()

@test("486")
def added_and_ended():
    """An account is added, and the program ends at once, at one moment after the other: at the next start it is either there and signed in, or not there at all"""
    for wait in [int(x) for x in os.environ.get("WAITS", "0,30,80,150,300,600,1200").split(",")]:
        for way in ("password", "code"):
            n = f"added-{way}-{wait}"; a = App(n); a.do('expect "Welcome to Fosta"'); d = door()
            if way == "password":
                a.do("type ana@example.org", "key enter"); until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 15)
                if a.tell('expect "Use this server"')[0]: a.do("wait 900", 'click "Use this server"')
                until(lambda: a.tell('expect "Your name"')[0], 15); a.tell('click "Password" tab'); a.do("wait 100", 'click "Password" password', "type ana-secret", "key enter")
            else: code_begun(a, d)
            time.sleep(wait / 1000); seen = a.p.poll() is None and state(a) if wait else "?"; t = ended(a, by_quit if wait % 20 else by_term)
            a = App(n); until(lambda: state(a) or a.tell('expect "Welcome to Fosta"')[0], 5); good(a, 8); s = state(a); note(f"{way}, ended {wait} ms later (then {seen}): took {t:.1f} s; at the next start {s}")
            check(not s or s[0][1] == 0, f"{way}, {wait} ms: there and signed in, or not there", s); a.quit()
def code_begun(a, d):
    a.do("type ana@example.org", "key enter"); until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 20); a.do("wait 900"); a.tell('click "Set up by hand"'); a.do("wait 400", 'click "Server"', "key ctrl+a", f"type {d.base}/jmap/session", "key enter", "wait 800"); a.tell('click "Continue"')
    until(lambda: a.tell('click "Code" tab')[0], 15); until(lambda: a.tell('expect "Get a code"')[0], 15); a.do('click "Get a code"'); until(lambda: d.given, 15)

@test("486")
def written_and_ended():
    """A letter is being written and the program ends, at one moment after the other: at the next start it lies among the drafts once, to its last word"""
    d = Moody(); base = App("write"); base.do('expect "Welcome to Fosta"'); sign_in(base, "ana"); until(lambda: base.tell('expect "Open the inbox"')[0], 20); base.do("wait 300", 'click "Open the inbox"', "wait 500"); base.quit(); doubles = []
    f = f"{DIR}/write/data/fosta/accounts.json"; j = json.load(open(f)); [x.update(url=re.sub(r"^\w+://[^/]*", d.base, x["url"])) for x in j["accounts"]]; json.dump(j, open(f, "w"))
    for hold in [float(x) for x in os.environ.get("HOLDS", "0,0.6,3").split(",")]: # how long the server takes to say that it has saved a draft
        for wait in [int(x) for x in os.environ.get("AFTER", "0,300,700,1000,1300,2000").split(",")]:
            for how in (by_term, by_quit):
                s = f"Written {hold} {wait} {how.__name__}"; a = App("write"); good(a); d.answer = hold; a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type ochre lantern", f"wait {wait}")
                t = ended(a, how); n = len(drafts(s)); d.answer = 0; time.sleep(max(0, hold - t) + .3); n2 = len(drafts(s)); a = App("write"); good(a); a.tell("wait 3500"); a.quiet(20); time.sleep(1); there = drafts(s); a.tell("key esc"); a.tell("wait 1500"); a.quit(); last = drafts(s)
                if len(last) != 1: doubles.append(s); note(f"{s}: ended after {t:.1f} s; on the server then {n}, {n2}, after the next start {len(there)}, closed {len(last)}, {[x['messageId'] for x in last]}")
                check(len(last) == 1 and "ochre lantern" in str(last[0]["bodyValues"]), f"{s}: once, and whole", len(last))
    note(f"not once: {doubles}")

@test("486")
def one_on_its_way_one_written():
    """One letter is being sent, and the server takes its time; another one is being written, and the program ends: that one lies among the drafts once"""
    d = door(); a = App("both"); a.do('expect "Welcome to Fosta"'); in_by_code(a, d); good(a); doubles = []
    for hold in [float(x) for x in os.environ.get("HOLDS", "1.5,4,6").split(",")]:
        for wait in [int(x) for x in os.environ.get("AFTER", "0,300,900,1500").split(",")]:
            for how in (by_term, by_quit):
                k = f"{hold} {wait} {how.__name__}"; a = App("both"); good(a); letter_ = f"Goes {k}"; s = f"Written {k}"; d.sends, d.hold = 0, hold
                a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {letter_}", 'click "Letter" text', "type going", "wait 200", "key ctrl+enter")
                if not check(until(lambda: d.sends, 20), f"{k}: it is on its way"): a.kill(); continue
                a.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "Letter" text', "type ochre lantern", f"wait {wait}")
                t = ended(a, how); time.sleep(max(0, hold - t) + 1); d.hold = 0; first = [(x["id"], x["messageId"][0][:14]) for x in drafts(s)]; a = App("both"); good(a); a.tell("wait 3500"); a.quiet(20); time.sleep(1); a.tell("key esc"); a.tell("wait 1500"); log = a.tail(20000); a.quit(); last = [(x["id"], x["messageId"][0][:14]) for x in drafts(s)]
                if len(last) != 1: doubles.append(k); note(f"{k}: ended after {t:.1f} s; on the server then {first}, in the end {last}")
                check(len(last) == 1, f"{k}: the one being written is there once", (first, last)); check(len(beka.emails(letter_)) == 1, f"{k}: the other one has arrived once", len(beka.emails(letter_)))
    note(f"not once: {doubles}")

if __name__ == "__main__":
    code = kit.run(sys.argv[1:] or [f.__name__ for f, _ in kit.tests if f.__module__ == "__main__"]); sys.exit(code)
