"""A letter in doubt, one of the three choices, and the program is dead so many ms after the click: "Send again", "Let it be" and "Take back"
are one step each. Afterwards the letter stands exactly once: in doubt and not sent again, or done (332).
  RUN=one_step.py tests/app/withdraw.sh [retry | let-be | take-back] [ms ...]"""
import sys
sys.dont_write_bytecode = True
args, sys.argv[1:] = sys.argv[1:], []
import subprocess
import desks, kit, posting, sealed_doubt
from kit import *
from desks import ana, beka, body
from posting import DOUBT, outbox, reset

TIMES = [int(x) for x in args if x.isdigit()] or [0, 5, 15, 50, 200, 1000]
CHOICES = [x for x in args if not x.isdigit()] or ["retry", "let-be", "take-back"]
def at_beka(s): return sum(x["subject"] == s for x in beka.emails())
def dropped(s):
    """How often the server says that it did not put a second copy of this letter into beka's mailbox. A finished letter keeps its Message-ID when it is
    sent again, and Stalwart 1.3 passes over a second one with the same id and subject while the first lies in the inbox or in the spam (0.15: while it lies
    in any other mailbox). It says so in its log, and tells nobody else"""
    mid = next((x["messageId"][0] for x in beka.emails(full=True) + ana.emails(full=True) if x["subject"] == s and x.get("messageId")), None)
    logs = subprocess.run('cat "$DIR"/out.log "$DIR"/stalwart* 2>/dev/null', shell=True, capture_output=True).stdout.decode("utf-8", "replace")
    return sum("message-ingest.duplicate" in l and f'"{mid}"' in l for l in logs.splitlines())
def in_sent(s): return sum(x["subject"] == s and "$draft" not in x["keywords"] for x in ana.emails())
def entries(d, s): return [o for o in outbox(d) if o["subject"] == s]
def written(d, s, w):
    """Taken back it is an open letter, and after an orderly end a draft: once each at most, and one of the two, with its words"""
    is_open, drafts = sum(w in x["text"] for x in d.writing()), sum(w in body(x) and "$draft" in x["keywords"] for x in ana.emails(full=True))
    return 1 if is_open <= 1 and drafts <= 1 and is_open + drafts else (is_open, drafts)
def quiet(d):
    until(lambda: d.a.model("none")["accounts"][0]["state"] == 0, 20); d.quiet(40)
    until(lambda: all(o["state"] == 2 for o in outbox(d)), 40); time.sleep(1.5)
def choose_and_die(choice, ms, sealed):
    d = posting.A; reset()
    if sealed and not os.path.exists(DIR + "/tool"): sealed_doubt.keys(d)
    name = f"{choice} {ms}{' sealed' if sealed else ''}"
    s, w = (sealed_doubt if sealed else posting).doubtful(d, name.capitalize(), name.replace("-", "").replace(" ", ""))
    if not s: return
    if ms in (5, 200): d.quit(); d.start(); quiet(d)  # and in a later run
    before, copies = at_beka(s), in_sent(s)
    if not check(len(entries(d, s)) == 1 and not copies, f"{name}: in doubt, once", (entries(d, s), copies)): return
    line = {"retry": f'do outbox-retry "{s}"', "let-be": f"let-be {s}", "take-back": f"take-back {s}"}[choice]
    d.a.p.stdin.write((line + "\n").encode()); d.a.p.stdin.flush()  # without waiting for the answer
    time.sleep(ms / 1000); d.kill(); d.start(); quiet(d)
    for turn in ("", ", one more start later"):
        e, went, there, here = entries(d, s), at_beka(s) - before, in_sent(s), written(d, s, w)
        doubt = len(e) == 1 and DOUBT in e[0]["error"]
        what = (len(e), went, there, here)
        twin = choice == "retry" and not e and there == 1 and not went and before == 1 and dropped(s) == 1  # it had arrived the first time, and the server kept that one
        if twin: note(f"{name}: it had arrived the first time, and the server says that it dropped the second")
        if choice == "retry": ok = (doubt and not went and not there) or (not e and went == 1 and there == 1) or twin
        elif choice == "let-be": ok = not went and ((doubt and not there) or (not e and there == 1))
        else: ok = not went and not there and ((doubt and not any(w in x["text"] for x in d.writing())) or (not e and here == 1))
        check(ok, f"{name} ms{turn}: once, and what is said of it is true", ("outbox, gone out, in Sent, open or a draft", what, f"arrived before {before}, dropped {dropped(s)}", [(o["state"], o["error"][:60]) for o in e]))
        note(f"{name} ms{turn}: {'in doubt as before' if doubt else 'done'} {what}")
        if turn: break
        d.quit(); d.start(); quiet(d)
    if doubt and choice != "take-back":  # and from there it can still be done, with all of it
        d.do(line); quiet(d); time.sleep(3)
        check(not entries(d, s) and in_sent(s) == 1 and (at_beka(s) - before == (choice == "retry") or (choice == "retry" and before == 1 and at_beka(s) == 1 and dropped(s) == 1)), f"{name} ms: chosen again, it is done", (entries(d, s), in_sent(s), at_beka(s) - before))
    kinds = [x["bodyStructure"]["type"] for x in ana.emails(full=True) if x["subject"] == s]
    if sealed: check(all(k == "multipart/encrypted" for k in kinds), f"{name} ms: and always encrypted", kinds); sealed_doubt.closed(w, f"{name} ms: nothing in the open")
    for o in entries(d, s): d.tell(f"take-back {s}"); time.sleep(.5)
    reset()
for choice in CHOICES:
    def one(choice=choice):
        for i, ms in enumerate(TIMES): choose_and_die(choice, ms, i % 2 == 1)
    one.__name__ = choice.replace("-", "_"); one.__module__ = "__main__"
    test("332")(one)
if __name__ == "__main__":
    first = [t for t in kit.tests if t[0].__name__ == "two_computers"]
    kit.tests[:] = first + [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (posting.A, posting.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
