"""327 and 343. The bar at the top says its whole sentence in narrow windows, in both languages; and signing in anew with a change on its way loses
nothing.  RUN=../audit/banner.py tests/app/withdraw.sh"""
import glob, os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
def errors(a): return [x.get("error") for x in a.model("none")["accounts"]]
@test("327", "343")
def without_its_password():
    a = App("bar", size="1280x860")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    deliver("ana", "Waiting star"); becomes(lambda: a.email("Waiting star"), "a letter", 15)
    a.quit()
    files = [f for f in glob.glob(a.home + "/data/fosta/**", recursive=True) if os.path.isfile(f)]
    secret = [f for f in files if "/secrets/" in f]
    note(str([os.path.relpath(f, a.home) for f in files])[:600])
    keep = {f: open(f, "rb").read() for f in secret}
    for f in keep: os.remove(f)
    for lang in ("en", "ka"):
        s = a.home + "/config/fosta/settings"; t = "".join(l for l in open(s) if not l.startswith("language"))
        open(s, "w").write(t + f"language = {lang}\n")
        for w in (1280, 700, 420):
            a = App("bar", size=f"{w}x860"); time.sleep(3); a.do("wait 1000"); a.shot(f"bar-{lang}-{w}")
            note(f"{lang} {w}: {errors(a)}"); a.quit()
    s = a.home + "/config/fosta/settings"; open(s, "a").write("text_scale = 1.5\n")
    a = App("bar", size="700x860"); time.sleep(3); a.do("wait 1000"); a.shot("bar-large"); a.quit()
def admin(path, body, method="PATCH"):
    r = urllib.request.Request(os.environ["URL"] + "/api/" + path, data=json.dumps(body).encode(), method=method, headers={"Authorization": "Basic " + base64.b64encode(b"admin:" + b"admin-secret").decode(), "Content-Type": "application/json"})
    return urllib.request.urlopen(r, timeout=10).read()
def another_password(p):
    if os.environ.get("STALWART_IS", "0").startswith("0"): return note(admin("principal/beka", [{"action": "set", "field": "secrets", "value": [p]}])[:200])
    x = lambda *c: json.loads(urllib.request.urlopen(urllib.request.Request(os.environ["URL"] + "/jmap/", data=json.dumps({"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[*c, "0"]]}).encode(),
        headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"}), timeout=10).read())["methodResponses"][0][1]
    me = next(u["id"] for u in x("x:Account/get", {"ids": None})["list"] if u.get("name") == "beka")
    r = x("x:Account/set", {"update": {me: {"credentials": {"0": {"@type": "Password", "secret": p}}}}}); check(me in (r.get("updated") or {}), "the server has the new password", r)
@test("343")
def signed_in_anew_with_a_change_on_its_way():
    """The password is another one since, a star and a letter wait; then the person signs in anew: both arrive, once, and nothing goes on waiting"""
    a = App("anew", size="1280x860")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    for i in range(6): deliver("beka", f"Star {i}")
    becomes(lambda: a.email("Star 5"), "letters", 15); a.quiet(10)
    another_password("another-secret")
    for i in range(6): a.do(f'do star "Star {i}"')
    a.do('do send "Anew" ana@example.org')
    becomes(lambda: a.tell('click "Sign in again" button')[0], "the bar asks for it", 60); a.do("wait 400"); a.shot("anew-1")
    a.tell('click "beka@example.org" button'); a.do("wait 400"); a.shot("anew-1b")
    for y in range(130, 300, 10):  # the bar behind has a button of the same name
        a.tell(f"click 1040 {y}"); a.tell("wait 60")
        if a.tell('expect "Password" password')[0] or a.tell('expect "Password" tab')[0]: break
    a.do("wait 500"); a.shot("anew-2")
    a.tell('click "Password" tab'); a.do('click "Password" password', "key ctrl+a", "type another-secret", "key enter", "wait 200"); agree(a); a.shot("anew-3")
    waited = until(lambda: a.pending() == 0, 40); a.shot("anew-4")
    check(waited, "nothing waits", (a.pending(), a.model("none")["outbox"], errors(a)))
    beka.auth = "Basic " + base64.b64encode(b"beka:another-secret").decode()
    same(lambda: [i for i in range(6) if "$flagged" in beka.keywords(f"Star {i}")], list(range(6)), "every star is on the server", 10)
    same(lambda: len(ana.emails("Anew")), 1, "the letter has arrived, once", 25)
    same(lambda: a.model("none")["outbox"], [], "and stands nowhere as being sent", 20)
    a.quit()
sys.exit(kit.run(sys.argv[1:]))
