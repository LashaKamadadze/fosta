"""The compositor dies while a letter that is to be encrypted is being written: run by tests/app/closing.sh's set-up,
RUN=live/screen_sealed.py. What was typed last is kept, sealed, still to be encrypted, and no word of it reaches the server."""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
names, sys.argv = sys.argv, [sys.argv[0], "a_home"]
src = open(here + "/../closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(os.path.dirname(here) + "/closing.py")), "closing.py", "exec"))

def in_reach(words, top):
    out = []
    for d, _, files in os.walk(top):
        for f in files:
            try:
                with open(os.path.join(d, f), "rb") as h:
                    if words.encode() in h.read(): out.append(os.path.join(d, f))
            except OSError: pass
    return out
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
@test()
def dies_with_encrypt_on():
    s = Screen("sealed", tray=False)
    words = "ochre lantern marmalade"
    try:
        s.d.fosta("mailto:?subject=Sealed%20screen").wait(8)
        s.d.see("Send", "button"); time.sleep(.8)
        s.d.press("More"); time.sleep(.3); s.d.press("Sign and encrypt"); time.sleep(.4); s.d.press("Encrypt"); time.sleep(.4)
        s.type("\x1b"); time.sleep(.3)
        check(s.d.find("Encrypted"), "Encrypt is on")
        s.d.at(s.d.owner, s.d.see("Letter", "entry")[4], "GrabFocus", None, "Component"); time.sleep(.3)
        s.type(words); time.sleep(.15)
        screen_dies(s)
        time.sleep(1)
        check(kept(s.home), "a copy is on the disk")
        check(not in_reach(words, s.home + "/data") and not in_reach(words, s.home + "/cache"), "sealed", in_reach(words, s.home))
        check(not in_reach(words, os.environ["DIR"] + "/data"), "nothing on the server")
        new_screen(s)
        time.sleep(2)
        if not s.d.find("Letter", "entry"): s.d.press("Sealed screen")
        check(letter_says(s, words), "it is there again, whole", [n[2] for n in s.d.nodes() if n[1] == "Letter"])
        check(s.d.find("Encrypted"), "still to be encrypted")
        time.sleep(4)
        check(not in_reach(words, os.environ["DIR"] + "/data"), "and still nothing on the server")
    finally: s.end()
@test()
def dies_at_the_reply_field():
    """Words under a letter, .15 s before the compositor dies"""
    words = "cobalt teapot whistle"
    deliver("ana", "Question last", "And that?\n", frm="Outside <outside@example.net>")
    s = Screen("field", tray=False)
    try:
        if s.d.find("Outside, Question last"): s.d.press("Outside, Question last")
        time.sleep(1)
        s.d.press("Reply to"); time.sleep(.3)
        s.type(words); time.sleep(.15)
        screen_dies(s)
        time.sleep(1)
        check(kept(s.home) or whole("Re: Question last", words), "the words are somewhere", (kept(s.home), on_server("Re: Question last")))
        check(not in_reach(words, s.home + "/data") and not in_reach(words, s.home + "/cache"), "not readable on the disk", in_reach(words, s.home))
        new_screen(s)
        check(until(lambda: any(words in str(n[2]) for n in s.d.nodes()), 8), "and there again")
    finally: s.end()
sys.exit(kit.run([]))
