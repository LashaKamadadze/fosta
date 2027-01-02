"""An encrypted letter with somebody in Bcc, with S/MIME and with OpenPGP: what lies in each mailbox, byte by byte. Nobody sees that there
was a Bcc, everybody can open their own, and for the person it is one letter.   RUN=bcc.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import kit, world, base64, re
from kit import *
from world import *
import t1_start, withdraw, ways_out
from withdraw import make_keys, on_its_disk
from ways_out import tool, unique, drafts, clean
dato = Server("dato")
EVERYBODY = {"beka": beka, "dato": dato, "ana": ana}

def certificates(*people):
    with open(DIR + "/ext", "w") as f: f.write("[ca]\nbasicConstraints=critical,CA:TRUE\n[leaf]\nbasicConstraints=critical,CA:FALSE\nextendedKeyUsage=emailProtection\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\nsubjectAltName=email:${ENV::MAIL}\n")
    ca, key = os.environ["DIR"] + "/ca.pem", os.environ["DIR"] + "/ca.key"
    for who in people:
        subprocess.run(f"openssl genpkey -algorithm rsa -pkeyopt rsa_keygen_bits:2048 -out {who}.key; openssl req -new -key {who}.key -out {who}.csr -subj '/CN={who.capitalize()} Test'; "
            f"openssl x509 -req -in {who}.csr -CA {ca} -CAkey {key} -CAcreateserial -out {who}.crt -days 30 -extfile ext -extensions leaf; openssl pkcs12 -export -inkey {who}.key -in {who}.crt -passout pass:pw -out {who}.p12",
            shell=True, check=True, cwd=DIR, env={**os.environ, "MAIL": f"{who}@example.org"}, stderr=subprocess.DEVNULL)
        tool("p12", f"{DIR}/{who}.p12", "pw")
def raw_of(s, subject):
    r = s.source(subject)
    return r if isinstance(r, bytes) else r.encode()
def locks(raw, kind):
    """For how many it is locked"""
    if kind == "smime":
        der = base64.b64decode(re.sub(rb"\s", b"", raw.replace(b"\r\n", b"\n").split(b"\n\n", 1)[1]))
        with open(DIR + "/l.der", "wb") as f: f.write(der)
        out = subprocess.run(["openssl", "asn1parse", "-inform", "DER", "-in", DIR + "/l.der"], capture_output=True, text=True).stdout
        return len(re.findall(r"rsaesOaep|:rsaEncryption", out))
    armor = raw.replace(b"\r\n", b"\n").split(b"-----BEGIN PGP MESSAGE-----", 1)[1].split(b"-----END", 1)[0].split(b"\n\n", 1)[1]
    b = base64.b64decode(b"".join(l for l in armor.split(b"\n") if l and not l.startswith(b"=")))
    n = at = 0
    while at < len(b) and b[at] & 0xC0 == 0xC0 and b[at] & 0x3F == 1:  # packets of the kind "a key for somebody"
        size, at = b[at + 1], at + 2
        if size >= 192: size, at = ((size - 192) << 8) + b[at] + 192, at + 1
        n += 1; at += size
    return n
def the_letter(kind, subject):
    a, words = app[0], unique("for few eyes")
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'key ctrl+shift+b', "wait 150", "type dato@example.org", "key enter", 'click "Subject"', f"type {subject}",
         'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 150", 'click "Letter" text', f"type {words}")
    if not check(a.tell('expect "Encrypted" chip')[0], f"{kind}: Encrypt can be switched on"): a.shot("bcc-no-" + kind); clean(); return
    a.do('click "Send later"') if a.tell('expect "Send later"')[0] else note("no such button")
    a.shot("bcc-later-" + kind)
    check(a.tell('expect "Fosta has to be running then"')[0], f"{kind}: sent later, it waits here, and that is said")
    a.do("key esc", "wait 200", "key ctrl+enter", "wait 500")
    seen, most = time.time() + 25, 0
    if kind == "smime":  # the authority here publishes no list of what it has withdrawn, and that is asked
        check(until(lambda: a.tell('expect "Send anyway" button')[0], seen - time.time()), "smime: asked, for nobody can know whether the certificates still hold"); a.do('click "Send anyway" button')
    while time.time() < seen and not (beka.where(subject) and dato.where(subject)): most = max(most, len(drafts(ana))); time.sleep(.1)
    check(beka.where(subject) == ["inbox"] and dato.where(subject) == ["inbox"], f"{kind}: both have it", (beka.where(subject), dato.where(subject)))
    a.quiet(); until(lambda: not drafts(ana), 10)
    for who, s in EVERYBODY.items():
        raw = raw_of(s, subject)
        head = raw.replace(b"\r\n", b"\n").split(b"\n\n", 1)[0].lower()
        check(len([e for e in s.emails() if e["subject"] == subject]) == 1, f"{kind}: {who} has it once")
        check((b"\nbcc:" in head) == (who == "ana"), f"{kind}: a Bcc field is only in the copy of the sender ({who})")
        if who == "beka": check(b"dato" not in raw.lower(), f"{kind}: nothing in beka's names dato")
        check(words.encode() not in raw, f"{kind}: it is closed ({who})")
        check(locks(raw, kind) == 2, f"{kind}: it is locked for two, the reader and the sender ({who})", locks(raw, kind))
        with open(f"{DIR}/{who}.eml", "wb") as f: f.write(raw)
        got = tool("open" if kind == "pgp" else "smime-open", f"{DIR}/{who}.eml")
        check(words.encode() in got, f"{kind}: it can be opened ({who})", got[:200])
    e = ana.emails(subject, full=True)[0]
    check(ana.where(subject) == ["sent"] and [x["email"] for x in e["bcc"] or []] == ["dato@example.org"] and not any(k.startswith("fosta") for k in e["keywords"]), f"{kind}: for the person one letter, in Sent, that knows its Bcc", (ana.where(subject), e["bcc"], e["keywords"]))
    check(not on_its_disk(words) and not drafts(ana), f"{kind}: nothing of it lies on the server in the open, and no copy is left")
    a.do("cmd go-sent", "wait 500", f'click "To beka, {subject}"') if a.tell(f'expect "To beka, {subject}"')[0] else a.do("cmd go-sent", "wait 600")
    a.shot("bcc-sent-" + kind)
    check(len(a.emails(subject)) == 3 - 1, f"{kind}: the program shows it once in Sent and once with beka", [(x["account"], x["jid"]) for x in a.emails(subject)])

@test("bcc")
def bcc_smime():
    make_keys()
    certificates("ana", "beka", "dato")
    app[0].quit(); app[0] = App("one"); until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
    the_letter("smime", "By certificate")
@test("bcc")
def bcc_pgp():
    make_keys("ana", "beka", "dato")
    the_letter("pgp", "By key")

@test("bcc later")
def bcc_later():
    """Its time comes while the program is closed: it does not wait on the server, and goes at the next start, once"""
    a = app[0]
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", "key ctrl+shift+b", "wait 150", "type dato@example.org", "key enter", 'click "Subject"', "type In its time",
         'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 150", 'click "Letter" text', "type later words", "later 126", "wait 1500")
    went = time.time() + 126
    held = lambda: ana.ask("EmailSubmission/query", filter={"undoStatus": "pending"}).get("ids")
    check(not ana.where("In its time") and not held(), "while it waits nothing of it is on the server", (ana.where("In its time"), held()))
    a.quit()
    check(not ana.where("In its time") and not beka.where("In its time") and not held(), "nor when the program is closed before its time")
    time.sleep(max(0, went + 4 - time.time()))
    check(not beka.where("In its time") and not dato.where("In its time"), "it does not go without the program")
    app[0] = App("one")
    becomes(lambda: beka.where("In its time") == ["inbox"] and dato.where("In its time") == ["inbox"], "at the next start it goes to both", 25)
    app[0].quiet(); time.sleep(1)
    check(all(len([e for e in s.emails() if e["subject"] == "In its time"]) == 1 for s in EVERYBODY.values()) and not drafts(ana), "once each, and once into Sent", [(w, s.where("In its time")) for w, s in EVERYBODY.items()])
@test("bcc doubt")
def bcc_doubt():
    a = app[0]
    a.do('do send "Doubtful" beka@example.org undo 90', "wait 300", 'do partly "Doubtful" By key', "cmd go-sent", "wait 600")
    a.tell('click "To beka@example.org, By key"'); a.do("wait 900")
    a.shot("bcc-doubt")
    check(a.tell('expect "The connection broke while the Bcc copy for dato@example.org was being sent"')[0], "the letter in Sent says it")
    check(a.tell('expect "Send again" button')[0] and a.tell('expect "Let it be" button')[0] and not a.tell('expect "Take back" button')[0], "the letter offers to send it again or to let it be, and not to take it back")
    a.tell('click "Let it be" button'); a.do("wait 500")
    check(not a.tell('expect "The connection broke while the Bcc copy for dato@example.org was being sent"')[0] and ana.where("By key") == ["sent"], "let be: it is said no more, and the letter stays in Sent")

if __name__ == "__main__":
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
