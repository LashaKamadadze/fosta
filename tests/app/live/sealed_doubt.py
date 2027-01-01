"""An encrypted letter of which nobody knows whether it arrived: whatever the person then chooses, also after a restart, its words never
come to the server in the open.   RUN=sealed_doubt.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import desks, kit, posting, withdraw
from kit import *
from desks import ana, beka, body
from posting import DOUBT, UNDO, of, outbox, reset, settled
from withdraw import on_its_disk

def keys(d):
    d.quit()
    home = d.a.home
    tool = DIR + "/tool"
    if not os.path.exists(tool):
        subprocess.run(f"gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o {tool} tests/pgp/tool.c src/pim/pgp*.c src/pim/smime*.c src/pim/mime*.c src/mail/plain.c src/mail/parts.c src/pim/charset.c src/draw/image*.c src/draw/inflate.c "
                       "src/base/base.c src/base/loop.c src/sys/*.c src/crypto/*.c -lm -lpthread", shell=True, check=True, cwd=TOP)
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config", "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    for who in ("ana", "beka"): subprocess.run([tool, "generate", who.capitalize() + " Test", f"{who}@example.org", ""], env=env, check=True, stdout=subprocess.DEVNULL)
    d.start()
def doubtful(d, subject, word, tries=90, switch="Encrypt", file=None):
    for i in range(tries):
        s, w = f"{subject} {i}", f"{word}n{i}x"
        d.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 150", f'click "{switch}" switch', "key esc", "wait 150", 'click "Letter" text', f"type {w}")
        if file: d.do(f'drop "Letter" text {file}', "wait 500")
        if switch == "Encrypt" and not d.tell('expect "Encrypted"')[0]: check(False, "Encrypt is on"); return None, None
        d.quiet(); d.do("key ctrl+enter"); t = time.time()
        until(lambda: of(d, s), 6)
        time.sleep(max(0, UNDO - .25 - (time.time() - t))); d.line.set((1 + i % 5, (0, .001, .002, .004, .008, .015, .03)[i // 5 % 7]))
        time.sleep(1.8); d.line.set("cut"); time.sleep(.1); d.line.set("on"); settled(d, 40)
        o = of(d, s)
        if o and DOUBT in o["error"]: note(f"in doubt at try {i}"); return s, w
        if o: d.tell(f"take-back {s}"); reset()
    check(False, f"a doubtful letter in {tries} tries"); return None, None
def closed(w, what):
    """Nowhere on the server, not even for a moment"""
    check(not on_its_disk(w) and not [e["subject"] for e in ana.emails(full=True) if w in body(e)], what, (on_its_disk(w), [(e["subject"], ana.where(e["subject"])) for e in ana.emails(full=True) if w in body(e)]))
def choice(name, restart, order):
    d = posting.A; reset()
    if not os.path.exists(DIR + "/tool"): keys(d)
    s, w = doubtful(d, name, name.lower())
    if not s: return
    closed(w, "it was never there in the open")
    if restart: d.quit(); d.start(); time.sleep(3); check(DOUBT in (of(d, s) or {"error": ""})["error"], "in doubt after a restart, too", of(d, s))
    d.do(f"{order} \"{s}\"" if order.startswith("do ") else f"{order} {s}"); time.sleep(6); d.quiet(); time.sleep(2)
    d.a.shot("sealed-" + name)
    e = [x for x in ana.emails(full=True) if x["subject"] == s]
    note(f"{order}: on the server {[(ana.where(s), x['bodyStructure']['type'], x['keywords']) for x in e]}, outbox {[(o['subject'], o['error']) for o in outbox(d)]}")
    closed(w, f"{order}{' after a restart' if restart else ''}: no word of it comes to the server in the open")
    reset()

def opened(s, subject):
    """What the holder of the key reads in the letter that lies there: (its kind, the words, {file: bytes})"""
    import email
    e = next((x for x in s.emails(full=True) if x["subject"] == subject), None)
    if not e: return None, "", {}
    raw, home = s.source(subject), posting.A.a.home
    raw = raw if isinstance(raw, bytes) else raw.encode()
    if e["bodyStructure"]["type"] == "multipart/encrypted":
        with open(DIR + "/sealed.eml", "wb") as f: f.write(raw)
        env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config", "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
        raw = subprocess.run([DIR + "/tool", "open", DIR + "/sealed.eml"], env=env, capture_output=True).stdout
    parts = [p for p in email.message_from_bytes(raw).walk() if not p.is_multipart()]
    return e["bodyStructure"]["type"], " ".join((p.get_payload(decode=True) or b"").decode("utf-8", "replace") for p in parts if not p.get_filename()), {p.get_filename(): p.get_payload(decode=True) for p in parts if p.get_filename()}
def kept(d):
    """The finished messages that wait for a decision: with nothing else on its way, all that lies among the kept files"""
    return [os.path.join(p, f) for p, _, names in os.walk(d.a.home) for f in names if p.endswith("/fosta/out")]
def a_file(name):
    data = "".join(f"{name}secretline{i} {os.urandom(8).hex()}\n" for i in range(80)).encode()
    with open(f"{DIR}/{name}.txt", "wb") as f: f.write(data)
    return f"{DIR}/{name}.txt", data
def ready(d):
    reset()
    if not os.path.exists(DIR + "/tool"): keys(d)
def again(d): d.quit(); d.start(); time.sleep(3)

@test()
def let_be_at_once(): choice("Sealone", False, "let-be")
@test()
def let_be_after_a_restart(): choice("Sealtwo", True, "let-be")
@test()
def send_again_after_a_restart(): choice("Sealthree", True, "do outbox-retry")
@test()
def take_back_after_a_restart(): choice("Sealfour", True, "take-back")

@test()
def a_file_in_it():
    """Attached with Encrypt on: neither it nor a part of it goes there by itself, and it is in the finished letter, whatever is chosen, when the file is long gone"""
    d = posting.A
    for order, who, then in (("let-be", ana, ""), ("do outbox-retry", beka, ""), ("take-back", None, "sent"), ("take-back", None, "thrown")):
        ready(d); before = kept(d); name = "File" + order.split()[-1].replace("-", "") + then
        path, data = a_file(name.lower())
        s, w = doubtful(d, name, name.lower() + "w", file=path)
        if not s: continue
        os.unlink(path); again(d)
        closed(w, f"{order}: the words were never there"); check(not on_its_disk(f"{name.lower()}secretline"), "nor the file")
        d.do(f"{order} \"{s}\"" if order.startswith("do ") else f"{order} {s}"); time.sleep(6); d.quiet(); time.sleep(2)
        closed(w, f"{order}: nor afterwards"); check(not on_its_disk(f"{name.lower()}secretline"), "nor the file afterwards")
        if who:
            kind, text, files = opened(who, s)
            check(kind == "multipart/encrypted" and w in text and files.get(name.lower() + ".txt") == data, f"{order}: the letter lies there encrypted, with its words and its file", (kind, text[:200], {k: len(v) for k, v in files.items()}))
        left = sorted(set(kept(d)) - set(before))
        if who: check(not left, f"{order}: no finished message is left here", left)
        else:
            # Two at most, both of its file and of nothing else: one was made when it was attached, as whoever deletes the original has nothing but that (mail_file_aside), the other one when it was sent. While the letter is open both stay (573)
            raw = [open(f, "rb").read() for f in left]
            check(1 <= len(left) <= 2 and all(len(r) == len(data) + 36 for r in raw) and not any(f"{name.lower()}secretline".encode() in r for r in raw), f"{order}: only sealed copies of its file, for the letter is open again and the file is gone (573)", [(f, len(r)) for f, r in zip(left, raw)])
            check(any(w in x["text"] for x in d.writing()), f"{order}: it is open", d.writing())
            if then == "sent":
                had = sum(x["subject"] == s for x in beka.emails()); d.do("key ctrl+enter"); until(lambda: sum(x["subject"] == s for x in beka.emails()) > had, 30)
                kind, text, files = opened(beka, s)
                check(sum(x["subject"] == s for x in beka.emails()) == had + 1 and kind == "multipart/encrypted" and w in text and files.get(name.lower() + ".txt") == data, f"{order}, and sent: it arrives encrypted, with its words and the file that is gone here", (had, kind, text[:200], {k: len(v) for k, v in files.items()}, outbox(d)))
            else: # with the button of the letter, and not by its tab: one press. For ten seconds it can be undone, and until then they stay
                check(d.tell('click "Throw away" button')[0], "the button is there"); d.tell("wait 300"); check(not d.writing(), f"{order}, and thrown away", d.writing())
            until(lambda: not set(kept(d)) - set(before), 20); d.quiet(); left = sorted(set(kept(d)) - set(before))
            check(not left, f"{order}, and {then}: none of them is left here", left)
            closed(w, f"{order}, and {then}: no word in the open"); check(not on_its_disk(f"{name.lower()}secretline"), "nor the file")
    reset()
@test()
def the_finished_one_is_lost():
    """Its file has gone from this computer: refused and said, still in doubt, nothing in the open"""
    d = posting.A; ready(d); before = kept(d)
    s, w = doubtful(d, "Lost", "lost")
    if not s: return
    d.quit(); had = [f for f in kept(d) if f not in before]; check(len(had) == 1, "one finished message is kept", had)
    for f in had: os.unlink(f)
    d.start(); time.sleep(3)
    for order in (f"let-be {s}", f'do outbox-retry "{s}"', f"let-be {s}"):
        d.do(order); time.sleep(4); d.quiet(); time.sleep(1); o = of(d, s); note(f"{order}: {o}")
        closed(w, f"{order}: nothing in the open"); check(o and o["state"] == 2, "it stays in the outbox", o)
    d.do(f"take-back {s}"); time.sleep(3); check(any(w in x["text"] for x in d.writing()), "and it can be taken back with its words", d.writing())
    reset()
@test()
def killed_at_the_choice():
    """Dead some milliseconds after the choice, then started again: encrypted or still here"""
    d = posting.A; ready(d); before = kept(d)
    for order, ms in part((o, ms) for o in ("let-be", "do outbox-retry", "take-back") for ms in (0, 15, 60, 200, 700)):
        ready(d); s, w = doubtful(d, f"Dead{order.split()[-1][:3]}{ms}", f"dead{order.split()[-1][:3]}{ms}")
        if not s: return
        if ms % 2 == 0: again(d)
        d.tell(f"{order} \"{s}\"" if order.startswith("do ") else f"{order} {s}"); time.sleep(ms / 1000); d.kill(); d.start(); time.sleep(6); d.quiet(); time.sleep(2)
        kinds = [(ana.where(s), x["bodyStructure"]["type"]) for x in ana.emails(full=True) if x["subject"] == s]
        closed(w, f"{order}, dead after {ms} ms: nothing in the open"); o = of(d, s)
        here = any(w in x["text"] for x in d.writing()) or any(w in e["preview"] or e["subject"] == s for e in d.drafts())
        check(kinds or o or here or order != "let-be" and there_(s), f"{order}, dead after {ms} ms: it is somewhere", (kinds, o, here)); note(f"{order} {ms} ms: {kinds}, outbox {o and (o['state'], o['error'][:40])}, here {here}")
        if o: d.tell(f"take-back {s}"); time.sleep(.5)
    ready(d); again(d); d.quiet(); time.sleep(1); left = set(kept(d)) - set(before)
    half = [f for f in left if ".new" in os.path.basename(f)]
    check(not half, "nothing half-written is left among the kept files in the end", [(os.path.basename(f), os.path.getsize(f)) for f in half])
    # Killed between forgetting an order and deleting its file: that one is whole, stays on purpose, and the log says so (328)
    whole = sorted(set(left) - set(half)); check(len(whole) <= 2, "hardly ever a whole one", whole)
    if whole:
        for f in whole: os.utime(f, (time.time() - 3600,) * 2)
        again(d); d.quiet(); time.sleep(1); log = open(max((os.path.join(d.a.home, x) for x in os.listdir(d.a.home) if x.startswith("log-")), key=os.path.getmtime), errors="replace").read()
        for f in whole: check(os.path.exists(f) and f"nothing names out/{os.path.basename(f)}, it stays" in log, "a whole one that is left is named by nothing, stays, and is logged", os.path.basename(f))
        note(f"whole ones left: {[os.path.basename(f)[:8] for f in whole]}")
        for f in whole: os.unlink(f)
def there_(s): return any(x["subject"] == s for x in beka.emails())
@test()
def two_of_two_runs():
    """Each gets its own finished message back"""
    d = posting.A; ready(d); before = kept(d)
    s, w = doubtful(d, "Older", "older")
    if not s: return
    again(d); t, v = doubtful(d, "Newer", "newer")
    if not t: return
    again(d); check(len(kept(d)) == len(before) + 2, "two are kept", (before, kept(d)))
    for subject, word in ((s, w), (t, v)):
        d.do(f"let-be {subject}"); time.sleep(5); d.quiet(); time.sleep(1)
        kind, text, _ = opened(ana, subject); check(kind == "multipart/encrypted" and word in text, f"{subject}: its own words, encrypted", (kind, text[:200]))
        closed(word, "not in the open")
    check(not set(kept(d)) - set(before), "none is left", (before, kept(d))); reset()
@test()
def signed_only():
    d = posting.A; ready(d)
    s, w = doubtful(d, "Signed", "signed", switch="Sign")
    if not s: return
    again(d); d.do(f"let-be {s}"); time.sleep(6); d.quiet(); kind, text, _ = opened(ana, s)
    check(kind == "multipart/signed" and w in text and ana.where(s) == ["sent"], "it lies in Sent with its signature", (kind, text[:100], ana.where(s))); reset()
@test()
def encrypt_switched_off_again():
    """A file attached while Encrypt was on still goes with the open letter, also when it was attached in an earlier run"""
    d = posting.A
    for later in (False, True):
        ready(d); name = "offlater" if later else "offnow"; path, data = a_file(name)
        d.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {name}", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "key esc", "wait 150", 'click "Letter" text', f"type {name}words", f'drop "Letter" text {path}', "wait 2500")
        check(not on_its_disk(name + "secretline"), "the file stays here with Encrypt on")
        if later:
            d.close(); d.quit(); d.start(); time.sleep(3); e = until(lambda: next(iter(d.drafts(name)), None), 10); e and d.tell(f"draft {e['id']}"); time.sleep(2); check(any(name + "words" in x["text"] for x in d.writing()), "it opens again", (d.drafts(), d.writing()))
            d.front("")
        d.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "key esc", "wait 300"); d.a.shot("sealed-" + name)
        d.do("key ctrl+enter"); until(lambda: there_(name), 25); kind, text, files = opened(beka, name)
        check(name + "words" in text and files.get(name + ".txt") == data, f"{name}: it arrives open, with its file", (kind, text[:100], {k: len(v) for k, v in files.items()}, outbox(d), d.writing()))
    reset()

if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names))]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
