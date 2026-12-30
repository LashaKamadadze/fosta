"""A letter is written, and the program killed (-9) at every step of the way, before Encrypt is switched on and after it.
Started again, no open version may stay on the server, and it is not called saved here before that is so. Seen from the
server. Started by tests/app/killed.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs both accounts in
import withdraw, ways_out
from withdraw import on_its_disk
from ways_out import again, clean, encrypt_now, last_ones, unique

def back(a, subject):
    """The letter is there again, by itself or behind its tab"""
    there = until(lambda: a.tell("check writing 1")[0], 4)
    a.tell(f'click "{subject}" tab')
    a.do("wait 300")
    return there
def closed_up(a, words, what):
    """Until nothing open is left; meanwhile it must not be called saved here"""
    lies, end = [], time.time() + 25
    while time.time() < end:
        said = a.tell('expect "Saved on this computer"')[0]
        left = last_ones(words)
        if said and left: lies.append(left)
        if not left and said: break
        time.sleep(0.05)
    check(not last_ones(words), f"{what}: no open version is left on the server", last_ones(words))
    check(not lies, f"{what}: not called saved here while one was there", len(lies))
    check(a.tell('expect "Saved on this computer"')[0], f"{what}: and in the end it is")
def goes_on(a, words, what):
    later = " after it"
    a.tell('click "Letter" text')
    a.do("key ctrl+end", f"type {words}{later}", "wait 2500")
    check(not on_its_disk(words + later), f"{what}: and none comes later", on_its_disk(words + later))
    check(not last_ones(words), f"{what}: still none", last_ones(words))
def write(a, subject, words): a.do("cmd compose", "wait 300", 'click "Subject"', f"type {subject}", 'click "Letter" text', f"type {words}")
def throw(words):
    clean()
    ana.ask("Email/set", destroy=[e["id"] for e in ana.emails(full=True) if words in ways_out.text_of(e)])

@test("before")
def killed_while_it_is_being_saved():
    came = 0
    for ms in (0, 200, 600, 900, 1100, 1200, 1250, 1300, 1350, 1400, 1500, 1800, 2500):
        a, what = app[0], f"killed {ms} ms after the last key"
        words = unique("words in the open")
        write(a, "Steps", words)
        time.sleep(ms / 1000)
        a.kill()
        there = len(last_ones(words))
        a = again(wait=False)
        if not back(a, "Steps"):
            note(f"{what}: the letter was not kept yet")
            throw(words)
            continue
        came += 1
        check(encrypt_now(a), f"{what}: Encrypt can be switched on")
        note(f"{what}: {there} on the server when it was killed")
        closed_up(a, words, what)
        goes_on(a, words, what)
        throw(words)
    check(came >= 8, "most of the letters came back", came)

@test("after")
def killed_after_encrypt():
    for ms in [int(x) for x in os.environ.get('STEPS', '0 5 20 50 100 300 1000').split()]:
        a, what = app[0], f"killed {ms} ms after Encrypt"
        words = unique("words in the open")
        write(a, "Shut", words)
        becomes(lambda: last_ones(words), f"{what}: the open draft is on the server first", 12)
        if ms % 20: a.do("type , and a newer version", "wait 1200")
        check(encrypt_now(a), "Encrypt is switched on")
        time.sleep(ms / 1000)
        a.kill()
        a = again(wait=False)
        if not check(back(a, "Shut"), f"{what}: the letter is there again"): throw(words); continue
        # The foot of the letter tells it: a letter without Encrypt is saved on the server. ("Encrypted" stands there only with keys)
        on = until(lambda: any(a.tell(f'expect "{t}"')[0] for t in ("Saved on this computer", "Removing the unencrypted copy from the server")), 3)
        a.shot(f"killed-{ms}-after-encrypt")
        note(f"{what}: Encrypt is {'on' if on else 'off'} after it")
        if not on: check(encrypt_now(a), "and is switched on again")
        closed_up(a, words, what)
        a.kill() # and once more
        a = again(wait=False)
        if back(a, "Shut"): goes_on(a, words, what)
        throw(words)

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(n in t[0].__name__ for n in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
