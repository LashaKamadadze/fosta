"""What must not leave the program in the clear, and what must stay within its own account; seen from the server.
Started by tests/app/ways_out.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start, withdraw  # their tests are not run again, except the one that signs in
from withdraw import on_its_disk, make_keys

n = [0]
def unique(what):
    n[0] += 1
    return f"{what} zebra{n[0]:02d} quartz"
def text_of(e): return " ".join(v.get("value", "") for v in e["bodyValues"].values())
def everything(s):
    """id: what a letter is, for all letters of a mailbox"""
    return {e["id"]: (e["subject"], tuple(sorted(e["keywords"])), tuple(sorted(e["mailboxIds"]))) for e in s.emails()}
def untouched(s, before, what, but=()):
    after = everything(s)
    bad = {k: (v, after.get(k)) for k, v in before.items() if after.get(k) != v and v[0] not in but}
    return check(not bad, what, bad)
def files_with(words):
    """Files under the home of the program in which the words can be read"""
    out = []
    for d, _, names in os.walk(app[0].home):
        for f in names:
            if f.startswith("log-"): continue
            try:
                with open(os.path.join(d, f), "rb") as h:
                    if words.encode() in h.read(): out.append(os.path.join(d, f))
            except OSError: pass
    return out
def kept():
    d = app[0].home + "/data/fosta/letters"
    return [f for f in os.listdir(d) if "." not in f] if os.path.isdir(d) else []
def clean():
    a = app[0]
    for _ in range(5):
        if a.tell("check writing 0")[0]: break
        if not a.tell('click "Throw away" button')[0]: a.tell("key esc")
        a.tell("wait 200")
    a.tell("key esc")
    until(lambda: not drafts(ana) and not drafts(beka), 20)  # what is thrown away can be taken back for some seconds, and leaves the server after that
def again(wait=True):
    app[0] = App("one")
    if wait: until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
    return app[0]

# ── Answers to encrypted letters ────────────────────────────────
def tool(*args, stdin=b""):
    home = app[0].home
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config",
           "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    r = subprocess.run([DIR + "/tool", *args], input=stdin, env=env, capture_output=True)
    if r.returncode: raise RuntimeError(f"tool {args}: {r.stderr[-300:]}")
    return r.stdout
def head(subject, more=""):
    n[0] += 1
    return f"From: Beka Test <beka@example.org>\r\nTo: Ana Test <ana@example.org>\r\nSubject: {subject}\r\nDate: {time.strftime('%a, %d %b %Y %H:%M:%S +0000', time.gmtime())}\r\nMessage-ID: <ways{n[0]}.{os.getpid()}@example.org>\r\nMIME-Version: 1.0\r\n{more}"
def split(raw):
    """(headers without Content-Type, Content-Type and the body)"""
    h, b = raw.replace(b"\r\n", b"\n").split(b"\n\n", 1)
    lines, keep, part, into = h.split(b"\n"), [], [], None
    for l in lines:
        if l[:1] not in b" \t": into = part if l.lower().startswith((b"content-", )) else keep
        into.append(l)
    return b"\r\n".join(keep) + b"\r\n", b"\r\n".join(part) + b"\r\n\r\n" + b.replace(b"\n", b"\r\n")
def certificates():
    """Of ana and beka, from an authority of our own that the program is told to trust"""
    with open(DIR + "/ext", "w") as f: f.write("[ca]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n[leaf]\nbasicConstraints=critical,CA:FALSE\nextendedKeyUsage=emailProtection\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\nsubjectAltName=email:${ENV::MAIL}\n")
    def run(cmd, **env): subprocess.run(cmd, shell=True, check=True, cwd=DIR, env={**os.environ, "MAIL": "x@x", **env}, stderr=subprocess.DEVNULL)
    ca, key = os.environ["DIR"] + "/ca.pem", os.environ["DIR"] + "/ca.key"  # the one of the server's own certificate
    for who in ("ana", "beka"):
        run(f"openssl genpkey -algorithm rsa -pkeyopt rsa_keygen_bits:2048 -out {who}.key; openssl req -new -key {who}.key -out {who}.csr -subj '/CN={who.capitalize()} Test'; "
            f"openssl x509 -req -in {who}.csr -CA {ca} -CAkey {key} -CAcreateserial -out {who}.crt -days 30 -extfile ext -extensions leaf; openssl pkcs12 -export -inkey {who}.key -in {who}.crt -passout pass:pw -out {who}.p12", MAIL=f"{who}@example.org")
        tool("p12", f"{DIR}/{who}.p12", "pw")
def sealed_letters():
    """The kinds in which an encrypted letter comes: {name: raw}"""
    out = {}
    def plain(s): return (head(s) + f"Content-Type: text/plain; charset=utf-8\r\n\r\nInside of {s}\r\n").encode()
    pgp = lambda s, how: tool("letter", "pgp", how, "beka@example.org", "", "ana@example.org", stdin=plain(s))
    out["Kind plainly"] = pgp("Kind plainly", "se")
    # The server of a list or a gateway puts something around it
    h, part = split(pgp("Kind mixed", "e"))
    out["Kind mixed"] = h + b"Content-Type: multipart/mixed; boundary=wrap\r\n\r\n--wrap\r\n" + part + b"\r\n--wrap\r\nContent-Type: text/plain\r\n\r\nSent through the list\r\n--wrap--\r\n"
    # Signed on the outside, by the sender or by a gateway, encrypted within
    h, part = split(pgp("Kind signed", "e"))
    signed = tool("letter", "pgp", "s", "beka@example.org", "", "ana@example.org", stdin=h + part)
    out["Kind signed"] = signed
    # S/MIME: encrypted, and that signed again on the outside, once as one piece and once with the signature beside it
    certificates()
    env = tool("letter", "smime", "e", "beka@example.org", "", "ana@example.org", stdin=plain("Kind enveloped"))
    out["Kind enveloped"] = env
    h, part = split(tool("letter", "smime", "e", "beka@example.org", "", "ana@example.org", stdin=plain("Kind detached")))
    out["Kind detached"] = tool("letter", "smime", "s", "beka@example.org", "", "ana@example.org", stdin=h + part)
    h, part = split(tool("letter", "smime", "e", "beka@example.org", "", "ana@example.org", stdin=plain("Kind opaque")))
    with open(DIR + "/part", "wb") as f: f.write(part)
    der = subprocess.run(["openssl", "cms", "-sign", "-binary", "-nodetach", "-in", DIR + "/part", "-signer", DIR + "/beka.crt", "-inkey", DIR + "/beka.key", "-outform", "DER"], check=True, capture_output=True).stdout
    out["Kind opaque"] = h + b"Content-Type: application/pkcs7-mime; smime-type=signed-data; name=smime.p7m\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(der).replace(b"\n", b"\r\n")
    armor = tool("encrypt", "ana@example.org", "", "ana@example.org", stdin=b"Inside of Kind inline\r\n")
    out["Kind inline"] = (head("Kind inline") + "Content-Type: text/plain; charset=utf-8\r\n\r\nBefore it\r\n").encode() + armor
    out["Kind inline html"] = (head("Kind inline html") + "Content-Type: text/html; charset=utf-8\r\n\r\n<pre>").encode() + armor + b"</pre>\r\n"
    return out

@test("180")
def answers_to_sealed_letters():
    """Of those that a list or a gateway has wrapped the program shows the encrypted part as a file: what it cannot open it need not know"""
    make_keys("ana", "beka")
    a = app[0]
    kinds = sealed_letters()
    for name, raw in kinds.items():
        deliver("ana", name, raw=raw, mail_from="beka@example.org")
        if not check(until(lambda: a.email(name, "ana"), 10), f"{name} arrives"): continue
        a.do("cmd go-inbox", "wait 300", f'click "Beka Test, {name}"', "wait 1200")
        opened = a.tell(f'expect "Inside of {name}"')[0] or a.tell('expect "encrypted.asc"')[0]
        a.shot("ways-" + name.replace(" ", "-"))
        note(f"{name}: flags {a.email(name, 'ana')['flags']}, opened here: {opened}, ")
        for way in ("cmd reply", "cmd reply-all", "cmd forward", 'click "Reply" button', "quick"):
            words = unique("my own answer")
            if way == "quick":
                if not check(any(a.tell(f'click "Reply to {who} Test" button')[0] for who in ("Beka", "Ana")), f"{name}: there is a field below to answer in"): continue
                a.do("wait 300", f"type {words}")
            else:
                a.do(way, "wait 500")
                a.tell('click "Letter" text')
                a.do(f"type {words}")
            on = a.tell('expect "Encrypted"')[0]
            time.sleep(3.5)
            leaked = on_its_disk(words)
            check(not leaked, f"{name}, {way}: the answer does not reach the server in the clear (Encrypted shows: {on})", leaked)
            a.shot(f"ways-{name}-{way}".replace(" ", "-").replace('"', ""))
            clean()
            a.do("cmd go-inbox", "wait 200", f'click "Beka Test, {name}"', "wait 300")

def with_a_file(subject, name="plan.pdf.gpg", sender=None):
    h = head(subject)
    if sender: h = h.replace("Beka Test <beka@example.org>", sender)
    return (h + "Content-Type: multipart/mixed; boundary=files\r\n\r\n--files\r\nContent-Type: text/plain\r\n\r\nThe plan is in the file\r\n--files\r\n"
            f"Content-Type: application/octet-stream; name=\"{name}\"\r\nContent-Disposition: attachment; filename=\"{name}\"\r\nContent-Transfer-Encoding: base64\r\n\r\nhQEMA2J5dGVz\r\n--files--\r\n").encode()
@test("about something sealed")
def answers_about_something_sealed():
    """The letter itself came in the clear, but with an encrypted file, or as an answer to an encrypted one"""
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka")
    a = app[0]
    deliver("ana", "About the file", raw=with_a_file("About the file"), mail_from="beka@example.org")
    first = tool("letter", "pgp", "se", "beka@example.org", "", "ana@example.org", stdin=(head("About the chain") + "Content-Type: text/plain\r\n\r\nInside of it\r\n").encode())
    its = f"<ways{n[0]}.{os.getpid()}@example.org>"
    deliver("ana", "About the chain", raw=first, mail_from="beka@example.org")
    deliver("ana", "Re: About the chain", raw=(head("Re: About the chain", f"In-Reply-To: {its}\r\nReferences: {its}\r\n") + "Content-Type: text/plain\r\n\r\nI forgot one thing\r\n").encode(), mail_from="beka@example.org")
    for name, row in (("About the file", "About the file"), ("Re: About the chain", "About the chain")):
        if not check(until(lambda: a.email(name, "ana"), 10), f"{name} arrives"): continue
        def show():
            a.do("cmd go-inbox", "wait 300")
            if not a.tell(f'click "Beka Test, {row}"')[0]: a.do(f'click "Beka Test, Re: {row}"')
            a.do("wait 900")
        show()
        for way in ("cmd reply", "cmd reply-all", "cmd forward", 'click "Reply" button', "quick"):
            words = unique("my own answer")
            if way == "quick": a.do('click "Reply to Beka Test" button', "wait 300", f"type {words}")
            else:
                a.do(way, "wait 500")
                a.tell('click "Letter" text')
                a.do(f"type {words}")
                check(a.tell('expect "Encrypted" chip')[0], f"{name}, {way}: Encrypt is on")
            time.sleep(3.5)
            leaked = on_its_disk(words)
            check(not leaked, f"{name}, {way}: the answer does not reach the server in the clear", leaked)
            a.shot(f"about-{name}-{way}".replace(" ", "-").replace('"', "").replace(":", ""))
            if way != "quick": clean(); show()
        check(a.tell('expect "Encrypted"')[0], f"{name}: the field says that it goes out encrypted")
        a.do("key ctrl+enter", "wait 1500")  # the one in the field
        got = until(lambda: [e for e in beka.emails(full=True) if e["subject"] == "Re: " + row], 25)
        got or a.shot("about-not-arrived")
        check(got, f"{name}: the answer arrives", [(e["subject"], text_of(e)[:60]) for e in beka.emails(full=True)] + [(o["subject"], ana.where(o["subject"])) for o in ana.emails()])
        if got: check(b"BEGIN PGP MESSAGE" in beka.source(got[0]["subject"]) and words.encode() not in beka.source(got[0]["subject"]), f"{name}: it arrives encrypted")
        check(not on_its_disk(words), f"{name}: also when it is sent, nothing of it lies on the server in the clear")
        clean()
    # Nobody can encrypt for this one. What the file is nobody knows until it was looked into, and what was found out then does not take Encrypt off by itself (351, 471): the
    # mark says who has no key, and the letter does not go and is not saved in the clear. That is for the person to say, and then the plain warning stands there
    deliver("ana", "About a stranger", raw=with_a_file("About a stranger", sender="Outside <outside@example.net>"), mail_from="outside@example.net")
    check(until(lambda: a.email("About a stranger", "ana"), 10), "the letter of a stranger arrives")
    a.do("cmd go-inbox", "wait 300", 'click "Outside, About a stranger"', "wait 900", "cmd reply", "wait 500")
    sent = lambda w: any(w in text_of(e) for e in ana.emails(box=ana.box(role="sent")["id"], full=True))
    words = unique("for a stranger")
    a.tell('click "Letter" text')
    a.do(f"type {words}", "wait 3500")
    check(a.tell('expect "Outside has no key" chip')[0] and not a.tell('expect "Encrypted" chip')[0], "a stranger without a key: the mark says so, and not that it is encrypted")
    a.shot("about-stranger-mark")
    a.do("key ctrl+enter", "wait 600")
    check(a.tell('tells "Outside has no key" The letter cannot be encrypted for everyone')[0] and not a.tell('expect "Send anyway" button')[0], "a stranger without a key: it does not go in the clear by itself")
    a.do('click "Keep writing" button', "wait 200")
    time.sleep(3.5) # longer than the time in which it can be taken back
    leaked = on_its_disk(words)
    check(not sent(words) and not leaked, "a stranger without a key: nothing of it has gone, or lies on the server in the clear", leaked)
    a.do('click "More" button', "wait 300", 'click "Sign and encrypt" menuitem', "wait 300", 'click "Encrypt" switch', "wait 300")
    check(a.tell('expect "Turn Encrypt off?"')[0] and not on_its_disk(words), "a stranger without a key: it is asked before Encrypt goes off")
    a.do('click "Turn it off" button', "wait 300")
    if a.tell('expect "Encrypt" switch')[0]: a.do("key esc", "wait 200")
    check(a.tell('expect "The original letter came with an encrypted file. Outside has no key, so this one goes out unencrypted."')[0] and not a.tell('expect "Encrypted" chip')[0] and not a.tell('expect "Outside has no key" chip')[0], "a stranger without a key: a plain warning, and Encrypt is off")
    a.shot("about-stranger")
    clean()
    a.do("cmd go-inbox", "wait 300", 'click "Outside, About a stranger"', "wait 900")
    words = unique("to a stranger")
    a.do('click "Reply to Outside" button', "wait 300", f"type {words}", "wait 300", "key ctrl+enter", "wait 600")
    check(a.tell('expect "Send it unencrypted?"')[0], "in the field it is asked before it goes")
    a.shot("about-stranger-asked")
    check(not [b for b in [ana.box(role="sent")] if any(words in text_of(e) for e in ana.emails(box=b["id"], full=True))], "and has not gone yet")
    a.do('click "Send anyway" button')
    becomes(lambda: any(words in text_of(e) for e in ana.emails(box=ana.box(role="sent")["id"], full=True)), "sent all the same when that is wanted", 25)
    clean()

# ── Letters between two accounts ────────────────────────────────
def begin(subject, words, to="outside@example.net"):
    a = app[0]
    a.do("cmd go-inbox", "wait 200", "cmd compose", "wait 300", f"type {to}", "key enter", "wait 100", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
def sender(who):
    app[0].do('click "From" button', "wait 200", f'click "{who}@example.org" option', "wait 50")
def drafts(s): return [e["subject"] for e in s.emails(box=s.box(role="drafts")["id"])]
def even_out():
    """As many letters in one mailbox as in the other, so that the ids of new ones are ids of old ones over there"""
    for i in range(14):
        for who in ("ana", "beka"): deliver(who, f"Stays {i}")
    until(lambda: len(ana.emails()) >= 15 and len(beka.emails()) >= 15 and len(app[0].emails()) >= 30, 15)

@test("159")
def sender_changed_and_sent():
    even_out()
    a = app[0]
    for i, steps in enumerate((["beka"], ["beka", "ana"], ["beka", "ana", "beka"])):
        subject = f"Changes hands {i}"
        begin(subject, unique("text"), to="ana@example.org")
        becomes(lambda: subject in drafts(ana), "the draft is on ana's server")
        time.sleep(1)
        b_ana, b_beka = everything(ana), everything(beka)
        for who in steps: sender(who)
        a.do("key ctrl+enter")
        if a.tell('expect "Before you send it"')[0]: a.tell('click "Send" button')
        got = until(lambda: [e for e in ana.emails(subject) if "$draft" not in e["keywords"] and e["from"][0]["email"] == steps[-1] + "@example.org"], 16)
        check(got, f"{'→'.join(['ana'] + steps)}: it arrives from the last sender", [(e["from"], e["keywords"]) for e in ana.emails(subject)])
        time.sleep(3)
        untouched(ana, b_ana, "nothing else of ana's changes", but=(subject,))
        untouched(beka, b_beka, "nothing else of beka's changes", but=(subject,))
        check(subject not in drafts(ana) + drafts(beka), "no draft is left behind", (drafts(ana), drafts(beka)))
        clean()

@test("159")
def sender_changed_without_a_line():
    a = app[0]
    begin("Dead line", unique("text"))
    becomes(lambda: "Dead line" in drafts(ana), "the draft is on ana's server")
    time.sleep(1)
    b_ana, b_beka = everything(ana), everything(beka)
    kit.server("stop")
    a.do("wait 1500", "type  and on")
    sender("beka")
    a.do("wait 1500", 'click "Letter" text', "key ctrl+end", "type  and on", "wait 1500")
    a.kill()
    kit.server("start")
    a = again()
    until(lambda: a.pending() == 0, 30)
    time.sleep(4)
    untouched(ana, b_ana, "nothing else of ana's changes", but=("Dead line",))
    untouched(beka, b_beka, "nothing else of beka's changes", but=("Dead line",))
    note(f"drafts: ana {drafts(ana)}, beka {drafts(beka)}")
    check("Dead line" not in drafts(ana), "it has left ana's server", drafts(ana))
    check(drafts(beka).count("Dead line") == 1, "and is once on beka's", drafts(beka))
    clean()

@test("159")
def answered_from_the_other_account():
    a = app[0]
    deliver("ana", "For ana only", raw=("From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: For ana only\r\nMessage-ID: <only1@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nSee the file\r\n--b\r\nContent-Type: application/octet-stream; name=\"numbers.bin\"\r\nContent-Disposition: attachment; filename=\"numbers.bin\"\r\nContent-Transfer-Encoding: base64\r\n\r\nAAECAwQFBgcICQoLDA0ODw==\r\n--b--\r\n"))
    if not check(until(lambda: a.email("For ana only", "ana"), 10), "the letter is here"): return
    time.sleep(1)
    for way, mark in (("cmd reply", "$answered"), ("cmd forward", "$forwarded")):
        b_beka, b_ana = everything(beka), everything(ana)
        a.do("cmd go-inbox", "wait 300", 'click "Outside, For ana only"', "wait 500", way, "wait 500")
        if way == "cmd forward": a.do("type beka@example.org", "key enter")
        sender("beka")
        words = unique("from beka")
        a.do("wait 800", 'click "Letter" text', f"type {words}", "wait 3000", "key ctrl+enter")
        if a.tell('expect "Before you send it"')[0]: a.tell('click "Send" button')
        sent = until(lambda: [e for e in beka.emails(box=beka.box(role="sent")["id"], full=True) if words in text_of(e)], 16)
        check(sent, f"{way}: it goes out from beka")
        if way == "cmd forward" and sent:
            f = [x for x in sent[0]["attachments"] if x["name"] == "numbers.bin"]
            check(f and beka.blob(f[0]["blobId"]) == bytes(range(16)), "with the file of ana's letter, whole", sent[0]["attachments"])
        becomes(lambda: mark in ana.keywords("For ana only"), f"ana's letter is marked {mark}")
        untouched(beka, b_beka, "no letter of beka's is marked")
        untouched(ana, b_ana, "nor another one of ana's", but=("For ana only",))
        check(not drafts(ana) and not drafts(beka), "no drafts are left", (drafts(ana), drafts(beka)))
        clean()

# ── Over a crash ────────────────────────────────────────────────
def last_ones(words): return [e["subject"] for e in ana.emails(full=True) if words in text_of(e)]
@test("restart")
def sealed_letter_over_a_crash():
    a = app[0]
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka"); a = app[0]
    words = unique("sealed over the crash")
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", 'click "Subject"', "type Over the crash", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200",
         'click "Letter" text', f"type {words}", "wait 2500")
    check(a.tell('expect "Encrypted"')[0], "Encrypt is on")
    check(kept(), "a copy lies on the disk")
    check(not files_with(words), "in which nothing can be read", files_with(words))
    a.kill()
    a = again()
    a.do("wait 1500")
    a.tell('click "Over the crash" tab')
    a.do("wait 500")
    a.shot("over-the-crash")
    check(a.tell('expect "Encrypted"')[0], "it is still to be encrypted after the crash")
    a.do('click "Letter" text', "key ctrl+end", "type  and more", "wait 4000")
    check(not on_its_disk(words), "no word has reached the server", on_its_disk(words))
    a.do('click "Send" button')
    e = until(lambda: beka.email("Over the crash"), 16)
    if check(e, "it arrives"): check(b"BEGIN PGP MESSAGE" in beka.source("Over the crash"), "encrypted")
    check(not on_its_disk(words), "and no word has reached the server in the clear", on_its_disk(words))
    becomes(lambda: not kept(), "its copy on the disk is gone", 6) or note(str(kept()))
    check(not files_with(words), "nothing of it can be read on the disk", files_with(words))
    clean()

def encrypt_now(a):
    """As soon as the letter is there again"""
    until(lambda: a.tell('click "More" button')[0], 6)
    a.tell('click "Sign and encrypt" menuitem')
    return a.tell('click "Encrypt" switch')[0]
def encrypt_after_a_crash(subject, before_kill, offline, patience=0):
    a = app[0]
    words = unique("open before the crash")
    a.do("cmd compose", "wait 300", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
    becomes(lambda: last_ones(words), "the open draft is on the server first", 12)
    before_kill(a)
    a.kill()
    if offline: kit.server("stop")
    a = again(wait=False)
    if patience: time.sleep(patience)
    check(encrypt_now(a), "Encrypt can be switched on at once")
    a.shot("encrypt-after-crash")
    a.do("wait 500")
    if offline: kit.server("start")
    until(lambda: [x["state"] for x in a.model("none")["accounts"]] == [0, 0], 40)
    until(lambda: a.pending() == 0 and not last_ones(words), 15)
    time.sleep(3)
    check(not last_ones(words), "no open version is left on the server", last_ones(words))
    later = " after it"
    a.tell('click "Letter" text')
    a.do(f"type {words}{later}", "wait 3500")
    check(not on_its_disk(words + later), "and none comes later", on_its_disk(words + later))
    a.quit()
    a = again()
    a.do("wait 2500")
    check(not last_ones(words), "nor after another start", last_ones(words))
    a.tell(f'click "{subject}" tab')
    clean()
    ana.ask("Email/set", destroy=[e["id"] for e in ana.emails(full=True) if words in text_of(e)])

@test("restart")
def encrypt_right_after_a_crash():
    encrypt_after_a_crash("After one", lambda a: time.sleep(1.5), False)
@test("restart")
def encrypt_right_after_a_crash_the_draft_just_saved():
    encrypt_after_a_crash("After two", lambda a: None, False)
@test("restart")
def encrypt_after_a_crash_without_a_line():
    encrypt_after_a_crash("After three", lambda a: time.sleep(1.5), True)
def newer(a):
    time.sleep(1.5)
    kit.server("stop")
    a.do("wait 1200", "type  and a newer version", "wait 2500")
    a.kill()
    kit.server("start")
@test("restart")
def encrypt_after_a_crash_with_a_newer_one_waiting():
    encrypt_after_a_crash("After four", newer, False)
@test("restart")
def encrypt_with_patience_a_crash_the_draft_just_saved():
    encrypt_after_a_crash("After five", lambda a: None, False, 5)
@test("restart")
def encrypt_with_patience_a_crash_with_a_newer_one_waiting():
    encrypt_after_a_crash("After six", newer, False, 5)

@test("reply field")
def reply_field_on_the_disk():
    a = app[0]
    fresh("Asks something")
    a.do("cmd go-inbox", "wait 300", 'click "Outside, Asks something"', "wait 500", 'click "Reply to Outside" button', "wait 300")
    words = unique("into the field")
    a.do(f"type {words}", "wait 2500")
    check(kept(), "a copy lies on the disk")
    check(not files_with(words), "in which nothing can be read", files_with(words))
    a.kill()
    a = again()
    a.do("wait 1500")
    a.shot("field-after")
    check(a.tell("check writing 1")[0], "the words are there again after the crash", a.tell("check writing 0"))
    a.tell('click "Send" button')
    if a.tell('expect "Before you send it"')[0]: a.tell('click "Send" button')
    becomes(lambda: any("sent" == r for r in [b["role"] for b in ana.boxes() if any(words in text_of(e) for e in ana.emails(box=b["id"], full=True))]), "it is sent", 16)
    becomes(lambda: not kept(), "its copy on the disk is gone", 8) or note(str(kept()))
    check(not files_with(words), "nothing of it can be read on the disk", files_with(words))
    until(lambda: not drafts(ana), 8)  # the letter lies in Sent some hundredths of a second before its draft goes
    check(not drafts(ana), "no draft is left", drafts(ana))
    clean()

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
