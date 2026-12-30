"""Encrypt is switched on in a letter whose draft the server has already: the draft has to go from there at
once, no key brings it back, and nothing of the letter goes there in the open afterwards, whatever the line
was doing just then. Seen from the server. Started by tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs both accounts in

SECRET = "the vault opens at nine"
def with_words(words=SECRET):
    """Every letter of ana's, in any mailbox, that shows the words."""
    out = []
    for e in ana.emails(full=True):
        if words in " ".join(v.get("value", "") for v in e["bodyValues"].values()):
            out.append((e["id"], e["subject"], sorted(e["mailboxIds"])))
    return out
def on_its_disk(words):
    """Whether the words were ever handed to the server: what it stores, its journal and the copy of a deleted letter included."""
    found = []
    for d, _, names in os.walk(os.environ["DIR"] + "/data"):
        for n in names:
            with open(os.path.join(d, n), "rb") as f:
                if words.encode() in f.read(): found.append(n)
    return found
def write(subject, text=SECRET):
    app[0].do("cmd compose", "wait 300", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {text}")
def encrypt():
    app[0].do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch')
def make_keys(*people):
    """OpenPGP keys in the home of the program, made by tests/pgp/tool.c as tests/app/seal.sh does it."""
    tool, home = DIR + "/tool", app[0].home
    app[0].quit()
    subprocess.run(f"gcc -std=gnu23 -O2 -w -DREAL_SECRETS -Isrc -o {tool} tests/pgp/tool.c src/pim/pgp*.c src/pim/smime*.c src/pim/mime*.c src/mail/plain.c src/mail/parts.c src/pim/charset.c src/draw/image*.c src/draw/inflate.c "
                   "src/base/base.c src/base/loop.c src/sys/*.c src/crypto/*.c -lm -lpthread", shell=True, check=True, cwd=TOP)
    env = {**os.environ, "HOME": home, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": home + "/config",
           "XDG_DATA_HOME": home + "/data", "XDG_CACHE_HOME": home + "/cache", "XDG_RUNTIME_DIR": home}
    for who in people:
        subprocess.run([tool, "generate", who.capitalize() + " Test", f"{who}@example.org", ""], env=env, check=True, stdout=subprocess.DEVNULL)
    app[0] = App("one")
    until(lambda: [x["state"] for x in app[0].model("none")["accounts"]] == [0, 0], 15)
def stays_away(seconds, what):
    """Not there now, and not there at any time in the seconds after."""
    end, seen = time.time() + seconds, []
    while time.time() < end and not seen:
        seen = with_words()
        time.sleep(0.1)
    return check(not seen, what, seen)
def clean():
    app[0].tell("key esc")
    for _ in range(3):
        if app[0].tell("check writing 0")[0]: break
        app[0].tell('click "Throw away" button')
    ana.ask("Email/set", destroy=[e[0] for e in with_words()])
    time.sleep(1)
def freeze(on):
    os.kill(int(open(os.environ["DIR"] + "/pid").read()), signal.SIGSTOP if on else signal.SIGCONT)

@test("another sender")
def from_the_other_account():
    """The draft is on ana's server; the letter becomes one of beka's. Ids are small numbers there: the same one can
    be a letter in both mailboxes."""
    for i in range(6): deliver("beka", f"Beka keeps {i}")
    becomes(lambda: len([e for e in beka.emails() if e["subject"].startswith("Beka keeps")]) == 6, "beka has six letters")
    app[0].do("wait 1000")
    write("Moves")
    d = until(lambda: with_words(), 12)
    if not check(d, "the open draft is on ana's server"): return
    twin = [e["subject"] for e in beka.emails() if e["id"] == d[0][0]]
    note(f"its id is {d[0][0]}; in beka's mailbox that is {twin}")
    before = sorted(e["id"] for e in beka.emails())
    app[0].do('click "From" button', "wait 200")
    app[0].shot("sender")
    app[0].do('click "beka@example.org" option', "wait 300", 'click "Letter" text', "key ctrl+end", "type , and more", "wait 3500")
    app[0].shot("sender-after")
    lost = [i for i in before if i not in [e["id"] for e in beka.emails()]]
    check(not lost, "no letter of beka's is gone", (lost, twin))
    check([e for e in beka.emails(subject="Moves")], "the draft is among beka's now")
    check(not with_words(), "and no longer among ana's", with_words())
    encrypt()
    time.sleep(3)
    check(not with_words() and not beka.emails(subject="Moves"), "Encrypt takes it from both", (with_words(), beka.emails(subject="Moves")))
    clean()

@test("at rest")
def saved_then_encrypted():
    write("Rest")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    check(on_its_disk(SECRET), "and can be found in what the server stores: the measure of a later test")
    encrypt()
    t = time.time()
    becomes(lambda: not with_words(), "it goes from the server", 6)
    note(f"gone after {time.time() - t:.2f} s")
    stays_away(2, "and stays away")
    app[0].shot("withdraw-on")
    app[0].do("key esc", "wait 200", 'click "Letter" text', "key ctrl+z", "wait 100", "key ctrl+z")
    stays_away(3, "Ctrl+Z in the letter does not bring it back")
    app[0].do("key esc", "wait 400")
    app[0].tell("cmd undo")
    app[0].do("key ctrl+z", "wait 300", "key ctrl+z")
    stays_away(14, "nor does Ctrl+Z outside of it, for longer than an undo lasts")
    check(not app[0].email("Rest", "ana"), "the program does not show it among the drafts", app[0].email("Rest", "ana"))
    clean()

@test("on its way")
def while_the_newer_one_is_on_its_way():
    write("Way")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    time.sleep(1)
    freeze(True)
    try:
        app[0].do("type , and closes at ten", "wait 2600")  # the newer version has been handed to the line
        encrypt()
        app[0].do("wait 300")
    finally:
        freeze(False)
    until(lambda: app[0].pending() == 0, 15)
    time.sleep(2)
    stays_away(4, "neither version is left on the server")
    clean()

@test("no line")
def without_a_connection():
    write("Line")
    check(until(lambda: len(with_words()) == 1, 12), "the open draft is on the server first")
    time.sleep(1)
    kit.server("stop")
    app[0].do("wait 1500", "type , and closes at ten", "wait 3000")
    encrypt()
    app[0].do("wait 500")
    kit.server("start")
    until(lambda: app[0].pending() == 0, 60)
    time.sleep(2)
    stays_away(4, "neither version is left on the server")
    clean()

@test("never there")
def begun_without_a_connection():
    app[0].do("wait 500")
    kit.server("stop")
    app[0].do("wait 1500")
    words = "a violet umbrella behind the door"
    write("Never", words)
    app[0].do("wait 3000")
    encrypt()
    app[0].do("wait 500")
    kit.server("start")
    until(lambda: app[0].pending() == 0, 60)
    time.sleep(2)
    check(not with_words(words), "the letter is not on the server", with_words(words))
    check(not on_its_disk(words), "and it was never handed to it, not even for a moment", on_its_disk(words))
    clean()

@test("sealed")
def sealed_and_sent():
    """With keys for both: what lies on the server on the way, after taking it back, and at the end."""
    words = "the lantern is under the third stair"
    make_keys("ana", "beka")
    a = app[0]
    a.do("key esc", "wait 300")
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", "wait 100", 'click "Subject"', "type Sealed", 'click "Letter" text', f"type {words}")
    a.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 200", 'expect "Encrypted"')
    a.shot("sealed-before")
    until(lambda: not with_words(words), 5)
    before = len(ana.emails())
    a.do('click "Send" button', "check writing 0", "wait 600")
    a.do('click "Undo"', "wait 300", "check writing 1", 'expect "Encrypted"', "wait 5000")
    check(not with_words(words), "taken back, it does not lie on the server", with_words(words))
    check(len(ana.emails()) == before, "nothing of it does", [e["subject"] for e in ana.emails()])
    a.do('click "Send" button', "check writing 0")
    e = until(lambda: beka.email("Sealed", full=True), 15)
    if check(e, "it arrives"):
        for s in (ana, beka):
            raw = s.source("Sealed")
            check(b"multipart/encrypted" in raw and b"BEGIN PGP MESSAGE" in raw and words.encode() not in raw, f"sealed in the mailbox of {s.user}", raw[:300])
    same(lambda: ana.where("Sealed"), ["sent"], "in ana's sent mail")

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
