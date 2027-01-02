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
[mid]
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
crlDistributionPoints=${ENV::PLACE}
[fresh]
basicConstraints=critical,CA:FALSE
extendedKeyUsage=emailProtection
authorityKeyIdentifier=keyid
subjectAltName=email:${ENV::MAIL}
crlDistributionPoints=${ENV::PLACE}
freshestCRL=${ENV::FRESH}
"""
def sh(cmd, **env): subprocess.run(cmd, shell=True, check=True, cwd=DIR, env={**os.environ, "MAIL": "x@x", "PLACE": "URI:x", "FRESH": "URI:x", **env}, stderr=subprocess.DEVNULL)
class Authority:
    def __init__(self, name, trusted=True, by=None, place=None):
        self.by = by
        self.d, self.name, self.n, self.gone = f"{DIR}/ca-{name}", name, 0x1000, {}
        os.makedirs(self.d)
        with open(self.d + "/cnf", "w") as f: f.write(CNF % {"d": self.d})
        key = f"-newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout {self.d}/ca.key -subj '/CN={name} Authority' -config {self.d}/cnf"
        if by:  # between a person and the root
            by.n += 1; self.serial = by.n
            sh(f"openssl req -new {key} -out {self.d}/ca.csr && openssl x509 -req -in {self.d}/ca.csr -CA {by.d}/ca.crt -CAkey {by.d}/ca.key -set_serial {by.n} -out {self.d}/ca.crt -days 80 -extfile {self.d}/cnf -extensions mid", PLACE=place)
        else: sh(f"openssl req -x509 {key} -out {self.d}/ca.crt -days 90 -extensions top")
        if trusted and not by: sh(f"cat {self.d}/ca.crt >> roots.pem")
    def person(self, who, place, mail=None, fresh=None):
        self.n += 1
        d = f"{self.d}/{who}"
        sh(f"openssl req -new -newkey rsa:2048 -nodes -keyout {d}.key -out {d}.csr -subj '/CN={who.capitalize()}' -config {self.d}/cnf && openssl x509 -req -in {d}.csr -CA {self.d}/ca.crt -CAkey {self.d}/ca.key"
           f" -set_serial {self.n} -out {d}.crt -days 60 -extfile {self.d}/cnf -extensions {'fresh' if fresh else 'leaf'}", MAIL=mail or f"{who}@example.net", PLACE=place, FRESH=fresh or "URI:x")
        return self.n
    def list(self, days=7, ends=None):
        at = lambda t: time.strftime("%y%m%d%H%M%SZ", time.gmtime(t))
        with open(self.d + "/index.txt", "w") as f:
            for n, (when, why) in self.gone.items(): f.write(f"R\t{at(time.time() + 9e6)}\t{at(when)}{',' + why if why else ''}\t{n:X}\tunknown\t/CN=x\n")
        sh(f"openssl ca -config {self.d}/cnf -gencrl {'-crl_nextupdate ' + at(ends) if ends else f'-crldays {days}'} {'-crl_lastupdate ' + at(ends - 86400) if ends else ''} -out {self.d}/l.pem && openssl crl -in {self.d}/l.pem -outform DER -out {self.d}/l.der")
        with open(self.d + "/l.der", "rb") as f: return f.read()
    def letter(self, who, subject, to="ana", seal=None):
        d = f"{self.d}/{who}"
        with open(d + ".part", "wb") as f: f.write(f"Content-Type: text/plain; charset=utf-8\r\n\r\nThe words of {subject}, signed by {who}.\r\n".encode())
        sh(f"openssl cms -sign -binary {f'-certfile {self.d}/ca.crt' if self.by else ''} -signer {d}.crt -inkey {d}.key -in {d}.part -out {d}.eml")
        if seal: sh(f"openssl cms -encrypt -binary -aes256 -in {d}.eml -out {d}.2 {seal} && mv {d}.2 {d}.eml")
        head = f"From: {who.capitalize()} <{who}@example.net>\r\nTo: {to}@example.org\r\nSubject: {subject}\r\nMessage-ID: <{subject.replace(' ', '.')}@example.net>\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\n"
        with open(d + ".eml", "rb") as f: fresh(subject, to, raw=head.encode() + f.read().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"))
import t1_start  # signs both accounts in
good = Authority("Good")

# ── Looking ─────────────────────────────────────────────────────
def says(text, seconds=8): return until(lambda: app[0].tell(f'expect "{text}"')[0], seconds)
def because(title, words, seconds=8): return until(lambda: app[0].tell(f'tells "{title}" {words}')[0], seconds)
ASKS = "It is not known whether the certificate of %s@example.net was withdrawn"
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

class Slow:
    """A list that comes when we say so"""
    def __init__(self, body): self.body, self.go = body, threading.Event()
    def __call__(self, h):
        self.go.wait(18)
        if isinstance(self.body, int): h.send_response(self.body); h.send_header("Content-Length", "0"); h.end_headers(); return
        try: h.send_response(200); h.send_header("Content-Length", str(len(self.body))); h.end_headers(); h.wfile.write(self.body)
        except OSError: pass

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

@test("being checked")
def being_checked():
    """Until its list is here a signature is neither good nor bad, and says so; never good first and then not"""
    slow = Authority("Slow"); p = {"rezo": "http://crl.slow.test/r", "mila": "http://crl.slow.test/m"}
    for who, url in p.items(): n = slow.person(who, "URI:" + url)
    slow.gone[slow.n - 1] = (time.time() - 86400, "keyCompromise")
    for url in p.values(): LISTS[url] = Slow(slow.list())
    # The authority above her was replaced, which does no harm to what was signed before: but of herself nothing is known yet
    top = Authority("Top"); mid = Authority("Middle", by=top, place="URI:http://crl.slow.test/top"); p["dodo"] = "http://crl.slow.test/d"; mid.person("dodo", "URI:" + p["dodo"])
    top.gone[mid.serial] = (time.time() + 7200, "superseded"); LISTS["http://crl.slow.test/top"] = top.list(); LISTS[p["dodo"]] = Slow(mid.list())
    restart(); a = app[0]
    for who, url, end in (("rezo", p["rezo"], "The certificate was withdrawn by its issuer on"), ("mila", p["mila"], "Signed by Mila"), ("dodo", p["dodo"], "Signed by Dodo")):
        if who == "dodo":  # what is known of the authority is known before
            mid.letter(who, "Slowly once"); open_letter("Slowly once"); until(lambda: asked("http://crl.slow.test/top"), 5); time.sleep(.5)
        (mid if who == "dodo" else slow).letter(who, f"Slowly {who}"); open_letter(f"Slowly {who}")
        until(lambda: asked(url), 5)
        for i in range(8):
            check(a.tell('expect "Checking the signature"')[0], f"{who}: being checked"); check(a.tell(f'absent "Signed by {who.capitalize()}"')[0], f"{who}: not said to be good"); time.sleep(.2)
        a.shot(f"checking-{who}"); details("Loading the list", "the details say what is waited for", f"checking-{who}-details")
        LISTS[url].go.set()
        check(says(end), f"{who}: and then what is so")
        check(a.tell('absent "Checking the signature"')[0], f"{who}: no longer being checked")
    check(says("The certificate of the authority"), "of the authority it is said as well"); a.shot("replaced-authority")

@test("since the last list")
def since_the_last_list():
    """Delta lists, made by openssl: the certificate says where they are"""
    base, delta, fast = "http://crl.fast.test/base", "http://crl.fast.test/delta", Authority("Fast")
    who = {w: fast.person(w, "URI:" + base, fresh="URI:" + delta) for w in ("still", "since")}
    with open(fast.d + "/cnf", "a") as f: f.write("[lx]\nauthorityKeyIdentifier=keyid\n")
    with open(fast.d + "/cnf") as f: cnf = f.read()
    with open(fast.d + "/cnf", "w") as f: f.write(cnf.replace("default_md=sha256", f"default_md=sha256\ncrlnumber={fast.d}/number\ncrl_extensions=lx", 1))
    with open(fast.d + "/number", "w") as f: f.write("11\n")
    LISTS[base] = fast.list(); sh(f"cp {fast.d}/l.pem {fast.d}/base.pem")
    fast.gone[who["since"]] = (time.time() - 60, "keyCompromise")
    fast.list(); sh(f"openssl crl -in {fast.d}/base.pem -gendelta {fast.d}/l.pem -key {fast.d}/ca.key -sha256 -outform DER -out {fast.d}/delta.der")
    LISTS[delta] = open(fast.d + "/delta.der", "rb").read()
    restart()
    for w, end in (("still", "Signed by Still"), ("since", "The certificate was withdrawn by its issuer on")):
        fast.letter(w, f"Fast {w}"); open_letter(f"Fast {w}"); check(says(end), f"{w}: {end}")
    check(asked(base) == 1 and asked(delta) == 1, "both lists were asked for once", ASKED[-4:])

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

@test("sending while nobody knows")
def sending():
    """To encrypt, Send waits some seconds for the list, and says so. What is not known then is asked, for each letter"""
    from withdraw import make_keys
    hq, url = Authority("Hq"), {w: f"http://crl.hq.test/{w}" for w in ("ana", "luka", "keti", "nika", "vano")}
    for w, u in url.items(): hq.person(w, "URI:" + u, mail="ana@example.org" if w == "ana" else None)
    clean = hq.list(); LISTS[url["ana"]] = clean
    for w in ("luka", "keti", "nika", "vano"): LISTS[url[w]] = clean
    make_keys(); a = app[0]
    import ways_out
    for w in url: sh(f"openssl pkcs12 -export -inkey {hq.d}/{w}.key -in {hq.d}/{w}.crt -passout pass:pw -out {w}.p12") if w == "ana" else None
    ways_out.tool("p12", DIR + "/ana.p12", "pw")
    anew(); a = app[0]
    for w in ("luka", "keti", "nika", "vano"): hq.letter(w, f"Hq {w}"); open_letter(f"Hq {w}"); says(f"Signed by {w.capitalize()}")
    hq.gone[hq.n] = (time.time() - 60, "keyCompromise"); gone = hq.list()
    LISTS[url["luka"]], LISTS[url["keti"]], LISTS[url["nika"]], LISTS[url["vano"]] = Slow(clean), Slow(clean), 404, Slow(gone)
    anew(); a = app[0]
    def write(who, subject):
        a.do("cmd compose", "wait 300", f"type {who}@example.net", "key enter", "wait 200", 'click "Subject"', f"type {subject}", 'click "Letter" text', "type for one pair of eyes", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200")
        check(says("Encrypted"), f"{subject}: Encrypt is on")
        a.do('click "Letter" text', "key ctrl+enter")
    def went(subject): return "sent" in (ana.where(subject) or [])
    def waited():
        """How long the last Send has waited, as the program says itself: not what this test needed to look"""
        app[0].log.flush(); return float(re.findall(r"send: waited ([\d.]+) s", os.pread(app[0].log.fileno(), 1 << 24, 0).decode("utf-8", "replace"))[-1])
    def only_for(subject, *who):
        """It can be opened with the keys of these and is locked for nobody else; seen by openssl"""
        raw = ana.source(subject); f = DIR + "/only.eml"; open(f, "wb").write(raw)
        said = subprocess.run(f"openssl cms -cmsout -print -noout -in {f}", shell=True, capture_output=True, text=True, cwd=DIR).stdout
        people = {**url, **p}; serial = {w: str(int(subprocess.run(f"openssl x509 -in {hq.d}/{w}.crt -noout -serial", shell=True, capture_output=True, text=True).stdout.split("=")[1], 16)) for w in people}
        locks = sorted(re.findall(r"serialNumber: (\S+)", said)); check(locks == sorted(serial[w] for w in who), f"{subject}: locked for {who} and nobody else", locks)
        for w in people:
            r = subprocess.run(f"openssl cms -decrypt -in {f} -recip {hq.d}/{w}.crt -inkey {hq.d}/{w}.key", shell=True, capture_output=True, cwd=DIR)
            check((b"for one pair of eyes" in r.stdout) == (w in who), f"{subject}: {w} {'reads it' if w in who else 'does not'}", r.stderr[-200:])
    # It comes in time
    write("luka", "In time"); check(a.tell('expect "Checking the certificate" button')[0], "Send says what it waits for"); a.shot("send-waits")
    LISTS[url["luka"]].go.set(); check(until(lambda: went("In time"), 15), "it went by itself")
    # It does not come
    write("keti", "Too late")
    check(says("It is not known whether the certificate of keti@example.net was withdrawn", 12), "asked, after some seconds"); check(6 <= waited() < 7, "after six seconds", waited())
    a.shot("send-asks"); a.do("key esc", "wait 300"); time.sleep(4); check(not went("Too late"), "it did not go")
    LISTS[url["keti"]].go.set(); time.sleep(1); a.do("key ctrl+enter"); check(until(lambda: went("Too late"), 15), "now that the list is here it goes without a question")
    # It cannot be had: asked. Until now the next letter to her went without a question; but "Send anyway" was said about the letter that stood there, and
    # what stands in the next one nobody has weighed yet
    write("nika", "Unknown one"); check(says("It is not known whether the certificate of nika@example.net was withdrawn", 12), "asked"); a.shot("send-unknown")
    a.do("wait 700", 'click "Send anyway" button'); check(until(lambda: went("Unknown one"), 15), "sent all the same")
    write("nika", "Unknown two"); check(says("It is not known whether the certificate of nika@example.net was withdrawn", 12), "asked about the next letter as well"); check(not went("Unknown two"), "it waits for the answer")
    a.do("wait 700", "key ctrl+enter"); check(until(lambda: went("Unknown two"), 15), "by the keys it is said as well")
    # While the question stands there something else becomes known. "Send anyway" was said of what stood there
    p = {w: f"http://crl.hq.test/{w}" for w in ("maia", "otar", "dato")}
    for w, u in p.items(): hq.person(w, "URI:" + u)
    hq.gone[hq.n] = (time.time() - 60, "keyCompromise"); later = {"maia": clean, "otar": 404, "dato": hq.list()}
    for w, u in p.items(): LISTS[u] = clean; hq.letter(w, f"Hq {w}"); open_letter(f"Hq {w}"); says(f"Signed by {w.capitalize()}")
    for w, u in p.items(): LISTS[u] = Slow(later[w])
    LISTS[url["vano"]] = Slow(gone); anew(); a = app[0]
    for w, u in p.items():
        write(w, f"Meanwhile {w}"); check(because(ASKS % w, "The issuer’s list has not come yet.", 12), f"{w}: asked before it is here"); a.do("wait 700")
        LISTS[u].go.set(); time.sleep(1.5); a.do('click "Send anyway" button')
        if w == "maia": check(until(lambda: went("Meanwhile maia"), 15), "it is well, and the letter goes")
        elif w == "otar":
            check(because(ASKS % w, "The issuer’s list could not be loaded."), "that is something else than what was asked: asked once more"); check(not went("Meanwhile otar"), "and not sent before"); a.do("wait 700", 'click "Send anyway" button'); check(until(lambda: went("Meanwhile otar"), 15), "now it goes")
        else: check(says("dato@example.net: the certificate was withdrawn"), "withdrawn: no yes helps"); check(a.tell('absent "Send anyway" button')[0], "nothing to send it with"); check(not went("Meanwhile dato"), "it did not go"); a.do("key esc", "wait 300"); a.tell('click "Throw away" button'); a.do("wait 300")
    # It comes while Send waits, and says no
    write("vano", "Stolen meanwhile"); time.sleep(1.5); LISTS[url["vano"]].go.set()
    check(says("vano@example.net: the certificate was withdrawn", 12), "it is not encrypted for him"); a.shot("send-withdrawn"); time.sleep(4); check(not went("Stolen meanwhile"), "it did not go")
    a.do("key esc", "wait 300"); a.tell('click "Throw away" button'); a.do("wait 300")
    for s, w in (("In time", "luka"), ("Too late", "keti"), ("Unknown one", "nika"), ("Unknown two", "nika"), ("Meanwhile maia", "maia"), ("Meanwhile otar", "otar")): only_for(s, "ana", w)
    # One's own certificate: it is encrypted for that as well
    LISTS[url["ana"]] = Slow(clean); anew(); a = app[0]
    write("luka", "My own"); check(says("It is not known whether your own certificate was withdrawn", 12), "asked about one's own"); a.do("wait 700"); a.shot("send-own"); check(a.tell('absent "It is not known whether the certificate of luka@example.net was withdrawn"')[0], "his list did not have to wait behind the slow one"); a.do("key esc", "wait 300"); check(not went("My own"), "it did not go")
    LISTS[url["ana"]].go.set(); time.sleep(1); a.do("key ctrl+enter"); check(until(lambda: went("My own"), 15), "known now, and it goes"); only_for("My own", "ana", "luka")
    # Between the last look and the encryption: the list that made him known runs out while the letter is being written, and there is no new one
    ends = time.time() - 600 + 45; LISTS[url["luka"]] = hq.list(ends=ends); anew(); a = app[0]
    a.do("cmd compose", "wait 300", "type luka@example.net", "key enter", "wait 200", 'click "Subject"', "type Run out", 'click "Letter" text', "type for one pair of eyes", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200")
    until(lambda: asked(url["luka"]) and says("Encrypted", 1), 10); time.sleep(1); LISTS[url["luka"]] = 404; time.sleep(max(0, ends + 601 - time.time()))
    a.do('click "Letter" text', "key ctrl+enter"); check(says("It is not known whether the certificate of luka@example.net was withdrawn", 12), "found out while it was being encrypted, and asked"); a.do("wait 700"); a.shot("send-run-out"); check(not went("Run out"), "it did not go")
    a.do('click "Send anyway" button'); check(until(lambda: went("Run out"), 15), "and then it goes"); only_for("Run out", "ana", "luka")
    # The note under an answer: an encrypted letter from somebody whose certificate was withdrawn
    hq.letter("vano", "For Ana alone", seal=f"{hq.d}/ana.crt"); open_letter("For Ana alone"); check(says("The certificate was withdrawn by its issuer on"), "opened, and it says so")
    a.do('click "Reply to Vano"', "wait 300", "type Thank you", "wait 1200")
    check(says("Certificate withdrawn"), "the mark on the answer, which is to be encrypted as the original was"); a.shot("answer")
    a.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "wait 400", 'click "Turn it off" button', "wait 600")
    check(says("The original letter was encrypted. The certificate of Vano was withdrawn, so this one goes out unencrypted."), "and the note, once Encrypt is off"); a.shot("answer-note")
    a.do("theme light", "size 420 900 1", "wait 500"); a.shot("answer-note-narrow"); a.do("theme dark", "size 1500 1700 1", "wait 300")
    a.tell('click "Throw away" button'); a.do("wait 400")
    # The certificates in the settings
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", "scroll 850 900 0 1200", "wait 400"); a.shot("certificates")
    check(says("Vano"), "he is in the list; what it says of him is in the picture")
    a.do("theme light", "size 420 900 1", "wait 400", "scroll 210 600 0 400", "wait 300"); a.shot("certificates-narrow"); a.do("theme dark", "size 1500 1700 1", "key esc", "wait 200")

@test("a hundred and one")
def crowd():
    """However many they are: whoever was not asked about is asked about"""
    a, big, u = app[0], Authority("Big"), "http://crl.big.test/none"
    if not check(a.email("Hq nika"), "the certificate of the test before is here (run sending first)"): return
    LISTS[u] = 404
    sh(f"openssl ecparam -name prime256v1 -genkey -noout -out {big.d}/one.key")
    for i in range(101): sh(f"openssl req -new -key {big.d}/one.key -out {big.d}/c.csr -subj '/CN=C{i}' -config {big.d}/cnf && openssl x509 -req -in {big.d}/c.csr -CA {big.d}/ca.crt -CAkey {big.d}/ca.key -set_serial {5000 + i} -days 60 -extfile {big.d}/cnf -extensions leaf >> {big.d}/all{i // 40}.pem", MAIL=f"c{i}@example.net", PLACE="URI:" + u)
    import ways_out
    a.quit()
    for i in range(3): ways_out.tool("p12", f"{big.d}/all{i}.pem", "")
    anew(); a = app[0]
    def write(who, subject, *before):
        # Encrypt first: then it is known of one's own certificate when it goes. The address lines last: a hundred of them push the subject out of sight
        a.do("cmd compose", "wait 300", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "key esc", "wait 300", 'click "Subject"', f"type {subject}", 'click "Letter" text', "type words",
             'click "To"', *["type " + ", ".join(who[i:i + 10]) + ", " for i in range(0, len(who), 10)], "wait 500", *before)
        t = time.time(); a.do("key ctrl+enter"); return t
    people = [f"c{i}@example.net" for i in range(101)]
    write(people[:100], "Hundred"); check(says("Of these 100 people it is not known whether their certificate was withdrawn", 30), "asked about a hundred"); a.do("wait 700"); a.shot("crowd-100")
    a.do('click "Send anyway" button'); check(until(lambda: "sent" in (ana.where("Hundred") or []), 40), "sent"); same(lambda: sorted(x["email"] for x in ana.email("Hundred")["to"]), sorted(people[:100]), "to these hundred and nobody else")
    write(people, "Hundred and one", "theme light", "size 420 560 1", "wait 500"); check(says("Of these 101 people it is not known whether their certificate was withdrawn", 30), "and about all of the next letter, with the one who is new")
    # Not all of them have room: before the last name has stood there nothing can be sent
    gone = lambda: "sent" in (ana.where("Hundred and one") or [])
    a.do("wait 700"); a.shot("crowd-narrow"); check(a.tell('absent "Send anyway" button')[0] and a.tell('expect "Show the rest" button')[0], "first the rest is shown")
    a.do("scroll 210 300 0 9000", "wait 900"); a.shot("crowd-narrow-jump"); check(a.tell('absent "Send anyway" button')[0], "the end stands there, and what lies between does not count as seen")
    a.do("key ctrl+enter", "wait 500"); a.shot("crowd-narrow-2"); check(a.tell('absent "Send anyway" button')[0], "one page on, by the keys, and still not the end")
    for i in range(12):
        if a.tell('expect "Send anyway" button')[0]: break
        a.do('click "Show the rest" button', "wait 600")
    a.shot("crowd-narrow-end"); check(a.tell('expect "Send anyway" button')[0], "now all has stood there"); check(not gone(), "and until here nothing went")
    a.do("theme dark", "size 1500 1700 1", "wait 700", 'click "Send anyway" button'); check(until(gone, 40), "it goes"); same(lambda: len(ana.email("Hundred and one")["to"]), 101, "to all")

@test("the sixth question")
def sixth():
    """However many other questions stand before the one about a certificate: "Send anyway" is said of what stood on the screen, about this letter"""
    import ways_out
    six = Authority("Six"); L = {w: f"http://crl.six.test/{w}" for w in ("rati", "p1", "p2", "gap", "one", "two")}
    top = Authority("Peak"); mid = Authority("Gap", by=top, place="URI:http://crl.six.test/top")
    for w in ("rati", "p1", "p2"): six.person(w, "URI:" + L[w], mail="rati@example.net" if w == "rati" else f"{w}@gmial.com"); LISTS[L[w]] = six.list()
    mid.person("gap", "URI:" + L["gap"]); LISTS[L["gap"]] = mid.list(); LISTS[L["rati"]] = 404; LISTS["http://crl.six.test/top"] = top.list()
    if not check(app[0].email("Hq nika"), "the certificate of an earlier test is here (run sending first)"): return
    app[0].quit()
    for w in ("one", "two"): six.person(w, "URI:" + L[w]); LISTS[L[w]] = 404 if w == "one" else Slow(404)
    for d in (*(f"{six.d}/{w}" for w in ("rati", "p1", "p2", "one", "two")), mid.d + "/gap"): ways_out.tool("p12", d + ".crt", "")  # his without the authority above it
    anew(); a = app[0]
    def write(who, text, subject=None, *before):
        a.do("cmd compose", "wait 300", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "key esc", "wait 300", *(['click "Subject"', f"type {subject}"] if subject else []), 'click "Letter" text', "type " + text, 'click "To"', *["type " + w + ", " for w in who], "wait 1500", *before, "key ctrl+enter")
    Q, went = "It is not known whether the certificate of rati@example.net was withdrawn", lambda s: "sent" in (ana.where(s) or [])
    write(["rati@example.net", "p1@gmial.com", "p2@gmial.com"], "Dear {first name}, the plan is attached")
    check(says("There is no subject", 12), "asked"); a.do("wait 700"); a.shot("six")
    check(all(a.tell(f'expect "{x}"')[0] for x in ("Did you mean p1@gmail.com?", "Did you mean p2@gmail.com?", "You mention an attachment", "“{first name}” is still in the text", Q)), "all of it, the sixth as well")
    a.do("key esc", "wait 300")
    a.do("theme light", "size 420 420 1", "wait 700", "key ctrl+enter", "wait 1200"); a.shot("six-small"); check(a.tell('absent "Send anyway" button')[0], "not before the last one has stood there")
    for i in range(12):
        if a.tell('expect "Send anyway" button')[0]: break
        a.do('click "Show the rest" button', "wait 50", "wait 600")
    a.shot("six-small-end"); check(a.tell('expect "Send anyway" button')[0], "now it has")
    a.do("key esc", "wait 300", "theme dark", "size 1500 1700 1", "wait 300", "key ctrl+enter", "wait 1200"); check(a.tell(f'expect "{Q}"')[0], "Esc is no answer: asked again"); a.do("key esc", "wait 300"); a.tell('click "Throw away" button'); a.do("wait 500")
    # What was answered for one letter is asked of the next
    for s in ("Alone", "Alone again"): write(["rati@example.net"], "words", s); check(says(Q, 12), f"{s}: asked"); a.do("wait 700"); check(not went(s), f"{s}: not sent before"); a.do('click "Send anyway" button'); check(until(lambda: went(s), 15), f"{s}: sent")
    # An authority that offers no way at all to check: asked once, and that is remembered, also by the next run
    bare = Authority("Bare"); sh(f"sed -i s/^crlDistributionPoints.*// {bare.d}/cnf"); bare.person("lado", "URI:x"); app[0].quit(); ways_out.tool("p12", bare.d + "/lado.crt", ""); anew(); a = app[0]
    write(["lado@example.net"], "words", "Lado one"); check(because(ASKS % "lado", "The issuer publishes no list.", 12) and because(ASKS % "lado", "This is asked only once."), "asked, and that it is once"); a.do("wait 700"); a.shot("asked-once"); a.do('click "Send anyway" button'); check(until(lambda: went("Lado one"), 15), "sent")
    write(["lado@example.net"], "words", "Lado two"); check(until(lambda: went("Lado two"), 15), "the next letter is not asked about")
    anew(); a = app[0]; write(["lado@example.net"], "words", "Lado three"); check(until(lambda: went("Lado three"), 15), "nor one after a new start")
    bare.letter("lado", "From Lado"); open_letter("From Lado"); details("Not known whether it was withdrawn", "the details go on saying so")
    # Two people of one name. What was said of the one is not said of the other, although by then the words are the same
    write(["Kote <one@example.net>", "Kote <two@example.net>"], "words", "Two Kotes"); K = "It is not known whether the certificate of Kote <%s@example.net> was withdrawn"
    check(says(K % "one", 12) and says(K % "two"), "asked about both, and which is which"); check(because(K % "two", "The issuer’s list has not come yet."), "the second one's is awaited"); a.do("wait 700"); a.shot("two-of-one-name"); LISTS[L["two"]].go.set(); time.sleep(1.5); a.do('click "Send anyway" button', "wait 900")
    check(because(K % "two", "The issuer’s list could not be loaded."), "asked about the second"); check(a.tell(f'absent "{K % "one"}"')[0], "and not once more about the first"); check(not went("Two Kotes"), "it waits for that"); a.do('click "Send anyway" button'); check(until(lambda: went("Two Kotes"), 15), "sent")
    # The same letter to somebody more: about him it was not said
    write(["gap@example.net"], "words", "Gap"); check(because(ASKS % "gap", "It does not lead to an authority that this computer trusts, so there is nobody to ask.", 12), "nobody can look, and that is asked"); a.do("wait 700"); a.shot("no-chain")
    check(not asked(L["gap"]), "nobody was asked in his name"); a.do("key esc", "wait 300"); check(not went("Gap"), "not sent"); a.do('click "To"', "type rati@example.net, ", "wait 1200", "key ctrl+enter")
    check(says(Q, 12) and says("It is not known whether the certificate of gap@example.net was withdrawn"), "both are asked"); a.do("wait 700", 'click "Send anyway" button'); check(until(lambda: went("Gap"), 15), "sent")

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
    a, ka, slow = app[0], Authority("Ka"), "http://crl.ka.test/l"
    ka.person("lela", "URI:" + slow); LISTS[slow] = Slow(ka.list())
    sealed = a.email("Hq nika") is not None  # then she has a certificate of her own to encrypt with
    if sealed: a.do("cmd compose", "wait 300", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200", 'click "Subject"', "type Georgian", 'click "Letter" text', "type words", 'click "To"', *([f"type c{i}@example.net, " for i in range(40)] if a.email("Hundred") else []), "type nika@example.net, ", "wait 2500")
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
    if sealed:
        if a.tell('expect "Georgian"')[0]: a.do('click "Georgian"', "wait 400")
        a.do("theme light", "size 420 560 1", "wait 300", "key ctrl+enter", "wait 7500"); a.shot("ka-send-rest"); a.do(*["key ctrl+enter", "wait 700"] * 3); a.shot("ka-send-rest-end"); a.do("key esc", "wait 300")
        a.do("theme dark", "size 1500 1300 1", "wait 300", "key ctrl+enter", "wait 1500"); a.shot("ka-send-asks"); a.do("size 420 1000 1", "theme light", "wait 400"); a.shot("ka-send-asks-narrow"); a.do("size 1500 1300 1", "theme dark", "key esc", "wait 300")
    a.do("cmd settings", "wait 300", 'click "კონფიდენციალურობა" tab', "wait 300", "scroll 850 800 0 9000", "wait 300", "scroll 850 800 0 -350", "wait 300"); a.shot("ka-certificates"); a.do("size 420 1000 1", "wait 300"); a.shot("ka-certificates-narrow"); a.do("size 1500 1300 1", "key esc", "wait 200")
    ka.letter("lela", "Slowly lela"); open_letter("Slowly lela"); until(lambda: asked(slow), 5); check(a.tell('expect "მოწმდება ხელმოწერა"')[0], "being checked, in Georgian"); a.shot("ka-checking"); a.do("size 420 1000 1", "wait 300"); a.shot("ka-checking-narrow"); a.do("size 1500 1300 1"); LISTS[slow].go.set()
    a.do("cmd compose", "wait 300", "type tea@example.net", "key enter", "wait 300", 'click "მეტი"', "wait 200"); a.shot("ka-more")

if __name__ == "__main__":
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [(not_withdrawn, ())] * bool(names and not any(n in "not_withdrawn" for n in names)) + [t for t in mine if not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
