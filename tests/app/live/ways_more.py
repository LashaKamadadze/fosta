"""More ways to get round Encrypt, and what is left on the server; seen from the server.
Started by RUN=ways_more.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start, withdraw, ways_out
from withdraw import on_its_disk, encrypt, freeze
from ways_out import unique, text_of, clean, again, drafts, last_ones, head, split, tool, make_keys, kept

def begin(subject, words): # to somebody with a key: else Encrypt cannot be switched on
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka")
    app[0].do("cmd go-inbox", "wait 200", "cmd compose", "wait 300", "type beka@example.org", "key enter", "wait 100", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
def nowhere(words, seconds, what):
    until(lambda: not last_ones(words), 12)
    end, seen = time.time() + seconds, []
    while time.time() < end and not seen: seen = last_ones(words); time.sleep(.2)
    return check(not seen, what, seen)

@test("243")
def sent_later_taken_back_then_encrypted():
    a, words = app[0], unique("for tomorrow")
    begin("Later one", words); a = app[0]
    becomes(lambda: last_ones(words), "the open draft is there", 12)
    a.do("key ctrl+shift+enter", "wait 400")
    a.shot("more-later")
    a.do("key down", "key enter", "wait 600")
    if a.tell('expect "Before you send it"')[0]: a.tell('click "Send" button')
    a.shot("more-later-2")
    until(lambda: ana.where("Later one") == ["scheduled"], 12)
    note(f"it lies in {ana.where('Later one')}")
    a.do("key ctrl+z", "wait 800")
    check(a.tell("check writing 1")[0], "it is taken back")
    encrypt()
    a.do("key esc", "wait 200")
    nowhere(words, 6, "no open version is left, scheduled or not")
    a.do('click "Letter" text', "key ctrl+end", f"type  tail{words}", "wait 3500")
    check(not on_its_disk("tail" + words), "and none comes later")
    clean()

@test("243")
def on_off_on():
    a, words = app[0], unique("to and fro")
    begin("To and fro", words); a = app[0]
    becomes(lambda: last_ones(words), "the open draft is there", 12)
    time.sleep(1)
    encrypt()
    for i in range(3):
        a.do('click "Encrypt" switch', "wait 1400")
        if i == 1: freeze(True)
        a.do('click "Encrypt" switch', "wait 60")
        if i == 1: time.sleep(1); freeze(False)
    a.do("key esc")
    until(lambda: a.pending() == 0, 15)
    nowhere(words, 6, "after switching three times nothing open is left")
    clean()

def crash_with(shift=None, slow=False, name="Clock"):
    a, words = app[0], unique("other hours")
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka"); a = app[0]
    a.quit()
    so = os.environ["CLOCK"]
    if shift: os.environ.update(LD_PRELOAD=so, GATE_SHIFT=str(shift))
    try: a = again()
    finally: os.environ.pop("LD_PRELOAD", None); os.environ.pop("GATE_SHIFT", None)
    begin(name, words)
    becomes(lambda: last_ones(words), "the open draft is there", 12)
    a.kill()
    a = again()
    a.do("wait 1500")
    ways_out.encrypt_now(a)
    a.do("wait 500", "key esc")
    nowhere(words, 6, "no open version is left")
    clean()
    ana.ask("Email/set", destroy=[e["id"] for e in ana.emails(full=True) if words in text_of(e)])
@test("243")
def the_clock_was_four_hours_ahead(): crash_with(4 * 3600)

@test("243")
def killed_while_the_disk_is_slow():
    """Encrypt is on, the foot says that it is being saved, and the disk takes its time; then the power goes"""
    a, words, slow = app[0], unique("slow disk"), DIR + "/slow-disk"
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka"); a = app[0]
    a.quit()
    os.environ.update(LD_PRELOAD=os.environ["SLOW_SO"], SLOW_DISK=slow)
    try: a = again()
    finally: os.environ.pop("LD_PRELOAD", None); os.environ.pop("SLOW_DISK", None)
    begin("Slow disk", words)
    becomes(lambda: last_ones(words), "the open draft is there", 12)
    time.sleep(2)
    open(slow, "w").close()
    encrypt()
    a.do("key esc", "wait 1500")
    a.shot("more-slow")
    note(f"the foot, 1.5 s after the switch: {[s for s in ('Saving', 'Saved on this computer', 'Not saved', 'Not secret yet', 'Removing the unencrypted copy from the server') if a.tell('expect ' + chr(34) + s + chr(34))[0]]}")
    a.kill()
    os.unlink(slow)
    a = again()
    a.do("wait 2500")
    a.tell('click "Slow disk" tab')
    a.do("wait 400")
    a.shot("more-slow-after")
    check(a.tell('expect "Encrypted"')[0], "after the crash Encrypt is still on")
    a.tell('click "Letter" text')
    a.do(f"type tail{words}", "wait 4000")
    check(not on_its_disk("tail" + words), "and nothing more goes to the server in the open")
    clean()
    ana.ask("Email/set", destroy=[e["id"] for e in ana.emails(full=True) if words in text_of(e)])

@test("uploads")
def what_becomes_of_the_files():
    a, words = app[0], unique("with a file")
    data = ("content of the file " + words + "\n").encode() * 50
    with open(DIR + "/secret plan.txt", "wb") as f: f.write(data)
    begin("With a file", words); a = app[0]
    a.do(f'drop "Letter" text {DIR}/secret plan.txt')
    e = until(lambda: next((x for x in ana.emails("With a file", full=True) if x["attachments"]), None), 15)
    if not check(e, "the draft has its file"): a.shot("more-file"); clean(); return
    blob, whole = e["attachments"][0]["blobId"], e["blobId"]
    check(ana.blob(blob) == data, "ana can read it")
    encrypt(); a.do("key esc", "wait 500")
    check(a.tell('expect "Encrypted"')[0], "Encrypt is on")
    nowhere(words, 2, "the open draft goes")
    def can(s, b, account):
        try: return len(s.http(s.session["downloadUrl"].replace("{accountId}", account).replace("{blobId}", b).replace("{name}", "x").replace("{type}", "text/plain")))
        except Exception as x: return str(x)[:60]
    for what, b in (("the file", blob), ("the open draft itself", whole)):
        note(f"{what}, by its old name: ana {can(ana, b, ana.id)}; beka as herself {can(beka, b, beka.id)}; beka in ana's account {can(beka, b, ana.id)}")
        check(not isinstance(can(beka, b, beka.id), int) and not isinstance(can(beka, b, ana.id), int), f"nobody else can fetch {what}")
    clean()

@test("180")
def deeper_wrapped():
    if not os.path.exists(DIR + "/tool"): make_keys("ana", "beka")
    a = app[0]
    plain = lambda s: (head(s) + f"Content-Type: text/plain; charset=utf-8\r\n\r\nInside of {s}\r\n").encode()
    pgp = lambda s: tool("letter", "pgp", "e", "beka@example.org", "", "ana@example.org", stdin=plain(s))
    out = {}
    h, part = split(pgp("Deep twice"))
    out["Deep twice"] = h + b"Content-Type: multipart/mixed; boundary=w1\r\n\r\n--w1\r\nContent-Type: multipart/mixed; boundary=w2\r\n\r\n--w2\r\n" + part + b"\r\n--w2\r\nContent-Type: text/plain\r\n\r\nList one\r\n--w2--\r\n--w1\r\nContent-Type: text/plain\r\n\r\nList two\r\n--w1--\r\n"
    h, _ = split(plain("Deep letter"))
    out["Deep letter"] = h + b"Content-Type: multipart/mixed; boundary=w1\r\n\r\n--w1\r\nContent-Type: text/plain\r\n\r\nSee below\r\n--w1\r\nContent-Type: message/rfc822\r\n\r\n" + pgp("Deep inner") + b"\r\n--w1--\r\n"
    h, part = split(pgp("Deep alternative"))
    out["Deep alternative"] = h + b"Content-Type: multipart/alternative; boundary=w1\r\n\r\n--w1\r\nContent-Type: text/plain\r\n\r\nThis letter is encrypted\r\n--w1\r\n" + part + b"\r\n--w1--\r\n"
    armor = tool("encrypt", "ana@example.org", "", "ana@example.org", stdin=b"Content-Type: text/plain; charset=utf-8\r\n\r\nInside of Exchange\r\n")
    b64 = lambda x: base64.encodebytes(x).replace(b"\n", b"\r\n")
    def exchange(first, name, extra=b""):
        h, _ = split(plain(name))
        return (b"X-MS-Has-Attach: yes\r\nX-MS-TNEF-Correlator: <x@example.org>\r\n" + h + b'Content-Type: multipart/mixed;\r\n\tboundary="_004_exchange_"\r\n\r\n' + first +
                b'--_004_exchange_\r\nContent-Type: application/pgp-encrypted;\r\n\tname="PGPMIME Versions Identification"\r\nContent-Description: PGP/MIME Versions Identification\r\nContent-Disposition: attachment;\r\n\tfilename="PGPMIME Versions Identification"; size=76;\r\n\tcreation-date="Fri, 25 Dec 2026 01:00:00 GMT"\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(b"Version: 1\r\n") +
                b'\r\n--_004_exchange_\r\nContent-Type: application/octet-stream; name="encrypted.asc"\r\nContent-Description: OpenPGP encrypted message\r\nContent-Disposition: attachment; filename="encrypted.asc"; size=900\r\nContent-ID: <A1@example.org>\r\nContent-Transfer-Encoding: base64\r\n\r\n' + b64(armor) + extra + b'\r\n--_004_exchange_--\r\n')
    empty = b'--_004_exchange_\r\nContent-Type: text/plain; charset="us-ascii"\r\nContent-ID: <E0@example.org>\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n\r\n'
    out["Exchange empty"] = exchange(empty, "Exchange empty")
    out["Exchange bare"] = exchange(b"", "Exchange bare")
    out["Exchange html"] = exchange(b'--_004_exchange_\r\nContent-Type: text/html; charset="us-ascii"\r\n\r\n<html><head><meta http-equiv="Content-Type" content="text/html"></head><body></body></html>\r\n', "Exchange html")
    out["Exchange footer"] = exchange(empty, "Exchange footer", b'\r\n--_004_exchange_\r\nContent-Type: text/plain; charset="us-ascii"\r\n\r\nThis e-mail is confidential.\r\n')
    env = tool("letter", "smime", "e", "beka@example.org", "", "ana@example.org", stdin=plain("Exchange smime")) if os.path.exists(DIR + "/ana.p12") else (ways_out.certificates(), tool("letter", "smime", "e", "beka@example.org", "", "ana@example.org", stdin=plain("Exchange smime")))[1]
    h, part = split(env)
    body = part.split(b"\r\n\r\n", 1)[1]
    out["Exchange smime"] = h + b'Content-Type: application/x-pkcs7-mime;name=smime.p7m;smime-type=enveloped-data\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename="smime.p7m"; size=2000;\r\n\tcreation-date="Fri, 25 Dec 2026 01:00:00 GMT"\r\n\r\n' + body
    h, _ = split(plain("Deep file"))
    out["Deep file"] = h + b"Content-Type: multipart/mixed; boundary=w1\r\n\r\n--w1\r\nContent-Type: text/plain\r\n\r\nMy answer is in the file\r\n--w1\r\nContent-Type: text/plain; name=message.asc\r\nContent-Disposition: attachment; filename=message.asc\r\n\r\n" + armor + b"\r\n--w1--\r\n"
    out["Deep long"] = h.replace(b"Deep file", b"Deep long") + b"Content-Type: text/plain\r\n\r\n" + b"A long introduction by a gateway. " * 60 + b"\r\n" + armor
    for name, raw in out.items():
        deliver("ana", name, raw=raw, mail_from="beka@example.org")
        if not check(until(lambda: a.email(name, "ana"), 10), f"{name} arrives"): continue
        a.do("cmd go-inbox", "wait 300", f'click "Beka Test, {name}"', "wait 1200")
        a.shot("more-" + name.replace(" ", "-"))
        words = unique("answer to the deep one")
        a.do("cmd reply", "wait 500")
        a.tell('click "Letter" text')
        a.do(f"type {words}", "wait 3500")
        leaked = on_its_disk(words)
        note(f"{name}: the answer {'LIES OPEN on the server' if leaked else 'stays here'}")
        if name == "Deep letter": pass  # it came in the clear, with an encrypted letter attached: that is not to be known from its name
        else: check(not leaked, f"{name}: the answer does not reach the server in the clear")
        clean()

@test("drag")
def files_dropped():
    a = app[0]
    with open(DIR + "/good.eml", "wb") as f: f.write((head("Dropped one") + "Content-Type: text/plain\r\n\r\nHello\r\n").encode())
    with open(DIR + "/no letter.eml", "wb") as f: f.write(os.urandom(4000))
    open(DIR + "/empty.eml", "w").close()
    os.symlink("/etc/passwd", DIR + "/link.eml")
    for f in ("good.eml", "no letter.eml", "empty.eml", "link.eml"):
        a.do(f'drop "Inbox" treeitem {DIR}/{f}', "wait 700"); a.shot("more-drop-" + f.split(".")[0].replace(" ", "-"))
    note("in ana's inbox: " + str([e["subject"] for e in ana.emails()][-4:]))
    check(until(lambda: ana.email("Dropped one") or beka.email("Dropped one"), 6), "a letter is imported by drag")
    os.mkfifo(DIR + "/pipe.eml")
    t = time.time()
    try:
        a.tell(f'drop "Inbox" treeitem {DIR}/pipe.eml', 6)
        check(a.tell("wait 100", 6)[0], "a named pipe called x.eml does not stop the program")
    except Exception as x:
        check(False, "a named pipe called x.eml does not stop the program", repr(x)[:80])
        a.kill(); again()
    note(f"after {time.time() - t:.1f} s")

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
