"""S/MIME certificates that their issuer has withdrawn, in the whole program: a web server on this machine publishes the lists that openssl makes, and
sees who asks for what, and how often. The names of the web lead to it because it is the proxy as well.   RUN=withdrawn.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import http.server, socketserver
import kit, world
from kit import *
from world import *

# ── The web ─────────────────────────────────────────────────────
LISTS, ASKED = {}, []   # address: bytes, or a function that answers; (address, headers)
class Web(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def do_GET(self):
        url = self.path.replace(":80/", "/", 1)  # as the program says it to a proxy
        ASKED.append((url, dict(self.headers)))
        what = LISTS.get(url, 404)
        if callable(what): return what(self)
        body = what if isinstance(what, bytes) else b"nothing"
        self.send_response(200 if isinstance(what, bytes) else what)
        self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self, *a): pass
class Threads(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
web = Threads(("127.0.0.1", 0), Web)
threading.Thread(target=web.serve_forever, daemon=True).start()
PORT = web.server_port
with open(DIR + "/roots.pem", "wb") as f: f.write(open(os.environ["SSL_CERT_FILE"], "rb").read())  # the server's own authority, and then those below
os.environ["SSL_CERT_FILE"] = DIR + "/roots.pem"
def to_the_web(): os.environ.update(http_proxy=f"http://127.0.0.1:{PORT}", no_proxy="localhost,127.0.0.1")  # after signing in, which asks the name service only where there is no proxy
def asked(url): return sum(a == url for a, _ in ASKED)

# ── The authorities ─────────────────────────────────────────────
CNF = """[ca]
default_ca=me
[me]
database=%(d)s/index.txt
certificate=%(d)s/ca.crt
private_key=%(d)s/ca.key
default_md=sha256
[req]
distinguished_name=d
[d]
[top]
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
[leaf]
basicConstraints=critical,CA:FALSE
extendedKeyUsage=emailProtection
authorityKeyIdentifier=keyid
subjectAltName=email:${ENV::MAIL}
crlDistributionPoints=${ENV::PLACE}
"""
def sh(cmd, **env): subprocess.run(cmd, shell=True, check=True, cwd=DIR, env={**os.environ, "MAIL": "x@x", "PLACE": "URI:x", **env}, stderr=subprocess.DEVNULL)
class Authority:
    def __init__(self, name, trusted=True):
        self.d, self.name, self.n, self.gone = f"{DIR}/ca-{name}", name, 0x1000, {}
        os.makedirs(self.d)
        with open(self.d + "/cnf", "w") as f: f.write(CNF % {"d": self.d})
        sh(f"openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout {self.d}/ca.key -out {self.d}/ca.crt -days 90 -subj '/CN={name} Authority' -config {self.d}/cnf -extensions top")
        if trusted: sh(f"cat {self.d}/ca.crt >> roots.pem")
    def person(self, who, place):
        self.n += 1
        d = f"{self.d}/{who}"
        sh(f"openssl req -new -newkey rsa:2048 -nodes -keyout {d}.key -out {d}.csr -subj '/CN={who.capitalize()}' -config {self.d}/cnf && openssl x509 -req -in {d}.csr -CA {self.d}/ca.crt -CAkey {self.d}/ca.key"
           f" -set_serial {self.n} -out {d}.crt -days 60 -extfile {self.d}/cnf -extensions leaf", MAIL=f"{who}@example.net", PLACE=place)
        return self.n
    def list(self, days=7):
        at = lambda t: time.strftime("%y%m%d%H%M%SZ", time.gmtime(t))
        with open(self.d + "/index.txt", "w") as f:
            for n, (when, why) in self.gone.items(): f.write(f"R\t{at(time.time() + 9e6)}\t{at(when)}{',' + why if why else ''}\t{n:X}\tunknown\t/CN=x\n")
        sh(f"openssl ca -config {self.d}/cnf -gencrl -crldays {days} -out {self.d}/l.pem && openssl crl -in {self.d}/l.pem -outform DER -out {self.d}/l.der")
        with open(self.d + "/l.der", "rb") as f: return f.read()
    def letter(self, who, subject, to="ana"):
        d = f"{self.d}/{who}"
        with open(d + ".part", "wb") as f: f.write(f"Content-Type: text/plain; charset=utf-8\r\n\r\nThe words of {subject}, signed by {who}.\r\n".encode())
        sh(f"openssl cms -sign -binary -signer {d}.crt -inkey {d}.key -in {d}.part -out {d}.eml")
        head = f"From: {who.capitalize()} <{who}@example.net>\r\nTo: {to}@example.org\r\nSubject: {subject}\r\nMessage-ID: <{subject.replace(' ', '.')}@example.net>\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\n"
        with open(d + ".eml", "rb") as f: fresh(subject, to, raw=head.encode() + f.read().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"))
import t1_start  # signs both accounts in
good = Authority("Good")

# ── Looking ─────────────────────────────────────────────────────
def says(text, seconds=8): return until(lambda: app[0].tell(f'expect "{text}"')[0], seconds)
def open_letter(subject):
    a = app[0]
    a.tell("key esc")
    a.do("cmd go-inbox", "wait 100", f'click "{subject}"' if a.tell(f'expect "{subject}"')[0] else f'click "{who_of(subject)}, {subject}"', "wait 400")
def who_of(subject): return next(e["from"] for e in app[0].emails(subject)).split("@")[0].capitalize()
def details(text, what, shot=None):
    a = app[0]
    a.do('click "Details" button', "wait 300")
    check(says("Certificate: " + text), what)
    if shot: a.shot(shot)
    a.do("key esc", "wait 200")

SAME = "http://crl.good.test/all.crl"
@test("not withdrawn")
def not_withdrawn():
    """The list is fetched once, for all letters and all people of this authority, and says nothing of who asks. It lies sealed on the disk, and is still there after a new start"""
    for who in ("eka", "lia"): good.person(who, "URI:" + SAME)
    LISTS[SAME] = good.list()
    to_the_web(); restart()
    good.letter("eka", "Good one"); open_letter("Good one")
    check(says("Signed by Eka"), "signed, and nothing is wrong")
    until(lambda: asked(SAME), 5)
    app[0].shot("good")
    details("Not withdrawn, says the issuer", "the details name the list", "good-details")
    good.letter("lia", "Good two"); open_letter("Good two")
    details("Not withdrawn, says the issuer", "of the other as well")
    same(lambda: asked(SAME), 1, "one question for both", 1)
    h = {k.lower(): v for k, v in ASKED[-1][1].items()}
    check(not {"cookie", "referer", "user-agent", "authorization"} & set(h), "nothing by which we are known again", h)
    restart()
    open_letter("Good one"); details("Not withdrawn, says the issuer", "after a new start")
    check(asked(SAME) == 1, "nobody was asked again", ASKED)
    left = [os.path.join(d, n) for d, _, f in os.walk(app[0].home) for n in f if "log-" not in n and any(w in open(os.path.join(d, n), "rb").read() for w in (b"crl.good.test", b"crl1"))]
    left = [x for x in left if not x.endswith(".crt")]  # a certificate that is kept names the place by itself
    check(not left, "the list lies on the disk only sealed", left)

@test("withdrawn")
def withdrawn():
    place = "http://crl.bad.test/a.crl"
    bad = Authority("Bad")
    # roots are read once in a run
    for who in ("nana", "zura", "gio"): bad.gone[bad.person(who, "URI:ldap://dir.bad.test/x,URI:" + place)] = {"nana": (time.time() - 86400, "keyCompromise"), "zura": (time.time() + 7200, "superseded"), "gio": (time.time() - 86400, "")}[who]
    LISTS[place] = bad.list()
    restart()
    bad.letter("nana", "Stolen"); open_letter("Stolen")
    check(says("The certificate was withdrawn by its issuer on"), "it says so at the letter")
    app[0].shot("withdrawn"); app[0].do("theme dark", "wait 200"); app[0].shot("withdrawn-dark"); app[0].do("theme light")
    details("Withdrawn on", "and in the details", "withdrawn-details")
    bad.letter("zura", "Replaced"); open_letter("Replaced")
    check(says("Signed by Zura") and says("The certificate was withdrawn by its issuer on"), "signed before, for a harmless reason: it counts, with a remark")
    app[0].shot("replaced")
    check(asked(place) == 1 and not [a for a, _ in ASKED if "dir.bad" in a], "one question, and only on the web", ASKED[-3:])

@test("encrypting")
def encrypting():
    """She has written before, and her certificate is kept. Then it is withdrawn"""
    place, other = "http://crl.late.test/a.crl", Authority("Late")
    n = other.person("tea", "URI:" + place)
    LISTS[place] = other.list()
    restart()
    a = app[0]
    other.letter("tea", "Before"); open_letter("Before")
    details("Not withdrawn", "not withdrawn yet")
    def to_tea():
        a.do("cmd compose", "wait 300", "type tea@example.net", "key enter", "wait 200", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 400")
    to_tea()
    check(not a.tell('expect "Not possible: a certificate was withdrawn"')[0], "she can be written to")
    a.do('click "Encrypt" switch', "wait 200", "key esc"); check(says("Encrypted"), "Encrypt is on")
    a.do('click "Subject"', "type Half written", 'click "Letter" text', "type for her eyes only", "wait 3000")
    other.gone[n] = (time.time() - 60, "keyCompromise"); LISTS[place] = other.list()
    anew(); a = app[0]
    # The letter that was half written lies open again, and Encrypt is still on
    if not a.tell('expect "Letter" text')[0]: a.do("cmd go-drafts", "wait 300", 'click "To tea@example.net, Half written"' if a.tell('expect "To tea@example.net, Half written"')[0] else 'click "Half written"', "wait 500")
    becomes(lambda: a.tell('expect "Certificate withdrawn"')[0], "the letter that waits hears of it", 15); a.shot("half-written")
    a.do("key ctrl+enter", "wait 600"); a.shot("not-sent")
    check(says("tea@example.net: the certificate was withdrawn"), "it does not go, and it is said why")
    a.do("key esc", "wait 300"); check(not ana.where("Half written") or "sent" not in ana.where("Half written"), "it was not sent", ana.where("Half written"))
    a.tell("key esc"); a.tell('click "Throw away" button'); a.do("wait 500")
    to_tea()
    becomes(lambda: a.tell('expect "Not possible: a certificate was withdrawn"')[0], "now she cannot", 15)
    a.shot("compose")
    a.do('click "Encrypt" switch', "wait 300")
    a.shot("compose-asked"); a.do("key esc", "wait 200")
    check(not a.tell('expect "Encrypted"')[0], "Encrypt stays off")
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300"); a.shot("privacy")
    a.do("key esc", "wait 200"); a.tell('click "Throw away" button')
def anew():
    """The list has run out, as after a week: its cache is gone and the program begins anew"""
    app[0].quit()
    subprocess.run(["rm", "-rf", app[0].home + "/cache/fosta/blobs"], check=True)
    app[0] = App("one"); until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)

@test("not to be had")
def not_to_be_had():
    """No news, neither good nor bad; tried once"""
    def endless(h):
        h.send_response(200); h.send_header("Content-Length", str(1 << 30)); h.end_headers()
        try:
            while True: h.wfile.write(b"\x30" * 65536)
        except OSError: ENDED.append(1)
    ENDED, kinds = [], {"gone": 404, "page": b"<html>Sorry</html>", "moved": lambda h: (h.send_response(302), h.send_header("Location", SAME), h.send_header("Content-Length", "0"), h.end_headers()), "endless": endless}
    odd = Authority("Odd")
    for k, v in kinds.items(): LISTS[f"http://crl.odd.test/{k}"] = v; odd.person(k, f"URI:http://crl.odd.test/{k}")
    # Never to be asked: this computer and its neighbours, or anything but the web
    here = {"self": f"http://127.0.0.1:{PORT}/x", "home": "http://192.168.1.1/x", "printer": "http://printer.local/x", "name": "http://localhost/x", "bare": "http://router/x", "file": "file:///etc/hostname"}
    for k, v in here.items(): odd.person(k, "URI:" + v)
    restart()
    before = asked(SAME)
    for k in kinds:
        odd.letter(k, f"Odd {k}"); open_letter(f"Odd {k}")
        check(says(f"Signed by {k.capitalize()}") and says(f"Signed by {k.capitalize()} <{k}@example.net>. Whether the certificate was withdrawn could not be checked.", 12), f"{k}: said quietly")
        open_letter(f"Odd {k}")
        same(lambda: asked(f"http://crl.odd.test/{k}"), 1, f"{k}: asked once", 1)
    app[0].shot("unsure"); details("Not known whether it was withdrawn", "the details say why", "unsure-details")
    check(ENDED, "what is too large is not read to its end"); check(asked(SAME) == before, "it does not follow to another address")
    for k in here:
        odd.letter(k, f"Near {k}"); open_letter(f"Near {k}")
        check(says(f"Signed by {k.capitalize()}"), f"{k}: signed")
    time.sleep(1)
    check(not [a for a, _ in ASKED if any(w in a for w in ("127.0.0.1", "192.168", "printer", "localhost", "router", "hostname")) or a == "/x"], "nobody near was asked", ASKED[-8:])

@test("nobody vouches")
def nobody_vouches():
    who, place = Authority("Nobody", trusted=False), "http://crl.nobody.test/spy?ana"
    who.person("eve", "URI:" + place); LISTS[place] = who.list()
    who.letter("eve", "From Eve"); open_letter("From Eve")
    check(says("The certificate was issued by"), "not trusted"); time.sleep(1)
    check(not asked(place), "nobody makes us knock at his door", ASKED[-3:])

@test("switched off")
def switched_off():
    place, off = "http://crl.off.test/a.crl", Authority("Off")
    off.gone[off.person("mari", "URI:" + place)] = (time.time() - 60, "keyCompromise"); LISTS[place] = off.list()
    restart()
    a = app[0]
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", 'click "Check for withdrawn certificates" switch', "wait 300"); a.shot("off-setting"); a.do("key esc", "wait 200")
    off.letter("mari", "While off"); open_letter("While off")
    check(says("Signed by Mari"), "signed"); details("Not checked whether it was withdrawn", "the details say that it is off", "off-details")
    time.sleep(1); check(not asked(place), "nobody was asked")
    a.do("cmd palette", "wait 200", "type withdrawn cert", "wait 300"); a.shot("palette"); a.do("key enter", "wait 500")
    a.do('click "Check for withdrawn certificates" switch', "wait 300", "key esc", "wait 200")
    check(says("The certificate was withdrawn by its issuer on"), "switched on, the open letter hears of it at once", 15); a.shot("on-again")
    check(asked(place) == 1, "asked once", ASKED[-3:])

@test("in Georgian")
def in_georgian():
    """Pictures to look at: narrow, large, dark and light. The letters are those from before"""
    app[0].quit()
    with open(app[0].home + "/config/fosta/settings", "a") as f: f.write("language = ka\ntext_scale = 1.5\n")
    app[0] = App("one"); a = app[0]; until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 15)
    for subject, name in (("Stolen", "stolen"), ("Replaced", "replaced"), ("Odd gone", "unsure")):
        if not a.email(subject): continue
        for size, look in (("1500 1300 1", "light"), ("700 1200 1", "dark")):
            a.do("size 1500 2600 1", f"theme {look}", "key esc", "cmd go-inbox", "wait 200"); a.do(f'click "{who_of(subject)}, {subject}"', "wait 600", f"size {size}", "wait 400"); a.shot(f"ka-{name}-{look}")
        a.do("size 1500 1300 1", "wait 300", 'click "დეტალები" button', "wait 400"); a.shot(f"ka-{name}-details"); a.do("key esc")
    a.do("cmd settings", "wait 300", 'click "კონფიდენციალურობა" tab', "wait 300"); a.shot("ka-privacy")
    a.do("size 700 1200 1", "wait 300"); a.shot("ka-privacy-narrow"); a.do("size 1500 1300 1", "key esc")
    a.do("cmd compose", "wait 300", "type tea@example.net", "key enter", "wait 300", 'click "მეტი"', "wait 200"); a.shot("ka-more")

if __name__ == "__main__":
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [(not_withdrawn, ())] * bool(names and not any(n in "not_withdrawn" for n in names)) + [t for t in mine if not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
