"""353 with 332: an encrypted letter with somebody in Bcc goes out as two copies; the line breaks after so many answers, and every second time the program is
killed then. Afterwards: each has it at most once (also in the server's log, which passes over a second one silently), each copy that arrived opens with
the right words, nothing lay on the server in the open, and what did not arrive is still here or said.   RUN=../audit/bcc_cut.py tests/app/withdraw.sh [rounds]"""
import os, subprocess, sys, time
sys.dont_write_bytecode = True
ROUNDS, sys.argv[1:] = int(sys.argv[1]) if len(sys.argv) > 1 else 36, []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, one_step, posting, sealed_doubt
from kit import *
from desks import ana, beka
from posting import UNDO, of, outbox, reset, settled
from withdraw import on_its_disk
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
dato = Server("dato"); BOTH = {"beka": beka, "dato": dato}
@test("353", "332")
def cut_between_the_copies():
    d = posting.A; sealed_doubt.keys(d); d.quit(); h = d.a.home
    env = {**os.environ, "HOME": h, "DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent", "XDG_CONFIG_HOME": h + "/config", "XDG_DATA_HOME": h + "/data", "XDG_CACHE_HOME": h + "/cache", "XDG_RUNTIME_DIR": h}
    subprocess.run([DIR + "/tool", "generate", "Dato Test", "dato@example.org", ""], env=env, check=True, stdout=subprocess.DEVNULL); d.start(); tally = {}
    for i in range(ROUNDS):
        s, w = f"Two copies {i}", f"cutword{i}x"; reset(); kill = i % 2 == 1; how = (1 + i // 2 % 9, (0, .004, .02, .08)[i // 2 // 9 % 4])
        d.do("cmd compose", "wait 250", "type beka@example.org", "key enter", "key ctrl+shift+b", "wait 150", "type dato@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "key esc", "wait 150", 'click "Letter" text', f"type {w}")
        if not d.tell('expect "Encrypted" chip')[0]: check(False, f"{s}: Encrypt is on"); continue
        d.quiet(); d.do("key ctrl+enter"); t = time.time(); until(lambda: of(d, s), 6); time.sleep(max(0, UNDO - .25 - (time.time() - t))); d.line.set(how); time.sleep(1.8)
        if kill: d.kill(); d.line.set("on"); d.start(wait=False)
        d.line.set("cut"); time.sleep(.1); d.line.set("on"); settled(d, 60); time.sleep(3)
        there = {n: len(x.emails(s)) for n, x in BOTH.items()}; o = of(d, s); again = one_step.dropped(s)
        said = o["error"] if o else next((e.get("trouble") or "" for e in d.a.emails(s) if "sent" in str(e.get("where")).lower()), ""); key = (there["beka"], there["dato"], bool(o)); tally[key] = tally.get(key, 0) + 1
        ok = check(max(there.values()) <= 1 and not again, f"{s}: nobody has it twice", (there, again, how, kill))
        d.a.shot(f"cut-{i}") if not ok or min(there.values()) == 0 else None
        if min(there.values()) == 0:
            shown = [x for x in ("cannot tell whether", "was being sent", "not sent", "Not sent") if x in said or x in str(d.a.model("none")["outbox"])]
            if not o: d.do("cmd go-sent", "wait 500"); d.tell(f'click "To beka@example.org, {s}"'); d.tell("wait 900"); shown += ["in the letter in Sent"] if d.tell('expect "Let it be" button')[0] else []; d.a.shot(f"cut-{i}-sent")
            check(o or shown, f"{s}: what did not arrive is here and said", (there, said, how, kill)); note(f"{s}: after {how}{', killed' if kill else ''}: {there}, in the outbox {bool(o)}: {said[:150]} {shown}")
        for n, x in BOTH.items():
            if there[n]: kind, text, _ = sealed_doubt.opened(x, s); check(kind == "multipart/encrypted" and w in text, f"{s}: {n} can read it", (kind, text[:80]))
        check(not on_its_disk(w), f"{s}: no word of it in the open", on_its_disk(w))
        if o: d.tell(f"let-be {s}"); time.sleep(.5)
    note(f"(beka, dato, still in the outbox): {tally}")
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
