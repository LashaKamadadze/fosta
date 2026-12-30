"""351: the program is ended while an answer from a notification still waits for its letter: the words are there at the next start, and nothing was sent.
  RUN=note_quit.py tests/app/closing.sh"""
import os, signal, sys
here = os.path.dirname(os.path.abspath(__file__))
src = open(here + "/audit/note_sealed.py").read().split('\n@test("351")')[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(here + "/audit/note_sealed.py"), 1), "note_sealed.py", "exec"))
@test("351")
def ended_while_an_answer_waits():
    keys()
    import desks
    wrap, tried = DIR + "/fosta", 0
    for say, secret in ((1, True), (2, False)):
        line = desks.Line(f"quit{say}")
        with open(wrap, "w") as f: f.write(f'#!/bin/sh\nexec unshare -n --kill-child {sys.executable} -B {here}/../live/desks.py inside {line.path} {os.environ["FOSTA"]} "$@"\n')
        os.chmod(wrap, 0o755)
        subject, words = f"Ended {say}", f"violet teapot {SEEN[say]} answers"
        real = os.environ["FOSTA"]; os.environ["FOSTA"] = wrap
        try: s = Screen(f"quit{say}")
        finally: os.environ["FOSTA"] = real
        d = s.d
        try:
            d.ask("start_notes()"); time.sleep(3); d.close_window(); time.sleep(1.5)
            line.set(2.5)  # seconds for everything: the letter is announced, and its words are still under way
            deliver("ana", subject, raw=with_file(subject, "plan.pdf.gpg") if secret else (head(subject) + TEXT + "Nothing special\r\n").encode(), mail_from="beka@example.org")
            if not check(until(lambda: int(d.ask("len(notes.got)")) > 0, 60), "a notification comes"): continue
            d.ask(f"notes.NotificationReplied(notes.got[-1]['id'], '{words}')")
            time.sleep(.4)
            check(not d.windows(), "it still waits")
            pids = subprocess.run(["pgrep", "-x", "-f", f"{real}.*"], capture_output=True, text=True).stdout.split()
            mine = [p for p in pids if os.environ["DIR"].encode() in open(f"/proc/{p}/environ", "rb").read()]
            for p in mine: os.kill(int(p), signal.SIGTERM)
            check(until(lambda: not any(os.path.exists(f"/proc/{p}") for p in mine), 15), "it ends", (pids, mine))
            said = d.ask("[n['title'] for n in notes.got]"); note(f"{subject}: ended {mine}, said {said}")
            check(len(mine) == 1, "found the program", (pids, mine))
            line.set("on"); time.sleep(1)
            s.p = d.fosta()
            d.wait_windows = until(d.windows, 10); time.sleep(4)
            there = [str(x[2])[:80] for x in d.nodes() if words in str(x[2]) or subject in str(x[1])]
            d.shot(os.environ["SHOTS"] + f"/note-quit-{say}.png")
            note(f"at the next start: {there}")
            for tab in [x for x in d.nodes() if f"Re: {subject}" in x[1]][:1]: d.press(tab[1]); time.sleep(1)
            d.shot(os.environ["SHOTS"] + f"/note-quit-{say}-open.png")
            check(any(words in str(x[2]) for x in d.nodes()), "the words are there", [x[:3] for x in d.nodes()][-25:])
            time.sleep(4)
            check(not [e for e in beka.emails(full=True) if words in body(e)], "nothing was sent")
            check(not on_disk(words), "and nothing of it is on the server", on_disk(words))
            tried += 1
        finally: s.end(); line.set("cut")
    check(tried, "the case was met")
sys.exit(kit.run(os.environ["ONLY"].split() if "ONLY" in os.environ else []))
