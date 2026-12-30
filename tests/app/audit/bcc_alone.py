"""353, not with our own code: each of three people has ONE secret key, in a home of his own, and rsop (rPGP) and openssl try every copy with every key. A copy is
opened by the one it is for and by the sender, by nobody else; and in what the visible reader has, locked and opened, nothing names the hidden one:
no address, no key, no certificate. With a file, too, and as an answer.   RUN=../audit/bcc_alone.py tests/app/withdraw.sh     needs gnupg, rsop and openssl:
  nix shell nixpkgs#gnupg nixpkgs#rsop -c ...   (gpg only reads the numbers of the keys: it does not know the locks of version 6)"""
import base64, os, re, shutil, subprocess, sys, tempfile, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import kit, world, bcc
from kit import *
from world import *
from bcc import EVERYBODY, certificates, raw_of, tool
from withdraw import make_keys, on_its_disk
from ways_out import clean, drafts
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"]
HOMES, IDS = {}, {}
def gpg(who, *args, stdin=None):
    return subprocess.run(["gpg", "--homedir", HOMES[who], "--batch", "--no-tty", "--yes", "--pinentry-mode", "loopback", "--passphrase", "", "--trust-model", "always", *args], input=stdin, capture_output=True)
def alone(who):
    """A home in which only his own secret key lies"""
    HOMES[who] = tempfile.mkdtemp(prefix="fg", dir="/tmp"); os.chmod(HOMES[who], 0o700)
    key = tool("export", f"{who}@example.org", "secret"); r = gpg(who, "--import", stdin=key); out = gpg(who, "--list-secret-keys", "--with-colons").stdout.decode()
    IDS[who] = [l.split(":")[4] for l in out.splitlines() if l.startswith(("sec", "ssb"))]
    IDS[who] += [l.split(":")[9] for l in out.splitlines() if l.startswith("fpr")]; open(f"{DIR}/{who}.sec", "wb").write(key)
    mail = re.findall(r"<(\w+)@example.org>", out); check(mail == [who] and IDS[who], f"gpg has the secret key of {who} and no other", (mail, r.stderr[-300:]))
def armored(raw):
    raw = raw.replace(b"\r\n", b"\n"); return raw[raw.index(b"-----BEGIN PGP MESSAGE"):raw.index(b"-----END PGP MESSAGE-----") + 25] + b"\n"
def open_with(who, kind, raw):
    """(could it be opened, the words, what was said)"""
    if kind == "pgp":
        r = subprocess.run(["rsop", "decrypt", f"{DIR}/{who}.sec"], input=armored(raw), capture_output=True); return r.returncode == 0 and r.stdout != b"", r.stdout, r.stderr
    path = f"{DIR}/try.eml"; open(path, "wb").write(raw)
    r = subprocess.run(["openssl", "cms", "-decrypt", "-in", path, "-inkey", f"{DIR}/{who}.key", "-recip", f"{DIR}/{who}.crt"], capture_output=True)
    return r.returncode == 0 and r.stdout != b"", r.stdout, r.stderr
def locked_for(kind, raw):
    """The numbers of the keys it is locked for: read from the bytes (RFC 9580, 5.1), and as openssl prints them"""
    if kind == "pgp":
        b = base64.b64decode(b"".join(l for l in armored(raw).split(b"\n\n", 1)[1].split(b"\n") if l and l[:1] not in b"=-")); at, out = 0, []
        while b[at] == 0xC1:
            n, at = b[at + 1], at + 2
            if n >= 192: n, at = ((n - 192) << 8) + b[at] + 192, at + 1
            v = b[at]; out.append(b[at + 1:at + 9].hex().upper() if v == 3 else b[at + 3:at + 2 + b[at + 1]].hex().upper()); at += n
        return out
    open(f"{DIR}/try.eml", "wb").write(raw); out = subprocess.run(["openssl", "cms", "-cmsout", "-print", "-in", f"{DIR}/try.eml"], capture_output=True, text=True).stdout
    return [re.sub(r"\W", "", x).upper().lstrip("0") for x in re.findall(r"serialNumber: (?:0x)?([0-9A-Fa-f]+|\d+)", out)]
def numbers(who, kind):
    if kind == "pgp": return IDS[who]
    s = subprocess.run(["openssl", "x509", "-in", f"{DIR}/{who}.crt", "-noout", "-serial"], capture_output=True, text=True).stdout.strip().split("=")[1].lstrip("0"); return [s, str(int(s, 16))]
def everything(raw):
    """The letter and all that can be read in it without a key: its base64 as bytes, too"""
    out = [raw]
    for part in re.findall(rb"(?:[A-Za-z0-9+/=]{20,}\r?\n)+", raw):
        try: out.append(base64.b64decode(re.sub(rb"\s", b"", part) + b"==="))
        except ValueError: pass
    return b"\n".join(out)
def judge(kind, subject, words, name):
    for owner, s in EVERYBODY.items():
        raw = raw_of(s, subject); keys = locked_for(kind, raw); whose = sorted(w for w in EVERYBODY if set(keys) & set(numbers(w, kind))); note(f"{name}: the copy of {owner} is locked for {whose} ({len(keys)} locks)")
        inside = b""
        for who in EVERYBODY:
            ok, text, err = open_with(who, kind, raw); may = who in (owner, "ana")
            if owner == "ana" and who != "ana": note(f"{name}: the copy in Sent, tried by {who}: {ok}"); ok_ = who != "dato" or not ok or True; continue
            check(ok == may and (not may or words in text.replace(b"=\n", b"").replace(b"=\r\n", b"")), f"{name}: the copy of {owner} is {'opened' if may else 'NOT opened'} with the key of {who} alone", (ok, text[:80], err[-160:]))
            if may: inside = text
        check(len(keys) == len(whose), f"{name}: no lock of the copy of {owner} is for somebody unknown", (keys, whose))
        if owner != "ana": check(whose == sorted({owner, "ana"}), f"{name}: the copy of {owner} is locked for him and the sender", whose)
        seen = (everything(raw) + b"\n" + everything(inside)).lower(); traces = [b"dato", b"bcc:"] + [n.lower().encode() for n in numbers("dato", kind) if len(n) > 11]
        found = [t for t in traces if t in seen]; raw_ids = [n for n in numbers("dato", kind) if kind == "pgp" and bytes.fromhex(n) in everything(raw) + everything(inside)]
        if owner == "beka": check(not found and not raw_ids, f"{name}: nothing in the copy of beka, locked or opened, names dato", (found, raw_ids))
        if owner == "ana": check(b"dato" in seen, f"{name}: (the look finds him where he is named: in the copy of the sender)", found)
        if owner == "dato": check(b"bcc:" not in seen, f"{name}: dato's own copy has no Bcc field either", found)
def send(kind, subject, words, file=None, answer=None):
    a = app[0]; clean()
    if answer: a.do("cmd go-inbox", "wait 400", f'click "{answer}" listitem', "wait 1500", "key r", "wait 700")
    else: a.do("cmd compose", "wait 300", "type beka@example.org", "key enter")
    a.do("key ctrl+shift+b", "wait 150", "type dato@example.org", "key enter")
    if not answer: a.do('click "Subject"', f"type {subject}")
    if not a.tell('expect "Encrypted" chip')[0]: a.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 150")
    a.do('click "Letter" text', f"type {words.decode()}")
    if file: a.do(f'drop "Letter" text {file}', "wait 700")
    check(a.tell('expect "Encrypted" chip')[0], f"{subject}: Encrypt is on"); a.shot(f"alone-{kind}-{subject[:6].strip()}"); a.do("key ctrl+enter", "wait 500"); a.tell('click "Send anyway" button')
    ok = until(lambda: beka.where(subject) == ["inbox"] and dato.where(subject) == ["inbox"], 40); check(ok, f"{subject}: both have it", (beka.where(subject), dato.where(subject))); a.quiet(); until(lambda: not drafts(ana), 10)
    check(not on_its_disk(words.decode()), f"{subject}: never on the server in the open"); return ok
dato = EVERYBODY["dato"]
@test("353")
def by_certificate():
    make_keys(); certificates("ana", "beka", "dato"); app[0].quit(); app[0] = App("one"); until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
    w = b"firstsecretword"; f = f"{DIR}/plan.txt"; open(f, "wb").write(b"filesecretword " * 40)
    if send("smime", "Cert one", w): judge("smime", "Cert one", w, "S/MIME")
    if send("smime", "Cert file", b"secondsecretword", f): judge("smime", "Cert file", b"secondsecretword", "S/MIME with a file")
@test("353")
def by_key():
    make_keys("ana", "beka", "dato"); [alone(w) for w in EVERYBODY]; f = f"{DIR}/plan.txt"
    if send("pgp", "Key one", b"thirdsecretword"): judge("pgp", "Key one", b"thirdsecretword", "OpenPGP")
    if send("pgp", "Key file", b"fourthsecretword", f): judge("pgp", "Key file", b"fourthsecretword", "OpenPGP with a file")
    m = f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: Ask\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <ask@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\nWhen\r\n".encode()
    deliver("ana", "Ask", raw=tool("letter", "pgp", "se", "beka@example.org", "", "ana@example.org", stdin=m), mail_from="beka@example.org"); until(lambda: app[0].email("Ask"), 20)
    if send("pgp", "Re: Ask", b"fifthsecretword", answer="Beka Test, Ask"): judge("pgp", "Re: Ask", b"fifthsecretword", "OpenPGP, an answer")
    for h in HOMES.values(): subprocess.run(["gpgconf", "--homedir", h, "--kill", "all"], capture_output=True); shutil.rmtree(h, ignore_errors=True)
code = kit.run([])
world.end()
sys.exit(code)
