"""391: a letter that is passed on is saved, as HTML and as plain text, and opened again on another computer: the stranger's words stay the stranger's, and
what was typed stays ours. Redirected it is still his alone.
  RUN=passed_on.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import desks, kit, os, subprocess, time
from kit import *
ana, body = desks.ana, desks.body
HTML = "<p>HERS one</p><p>-- <br>HERS two</p><blockquote><p>HERS older</p></blockquote><p>Forwarded message</p><p>From: HERS</p>"
PLAIN = "HERS one\r\n-- \r\nHERS two\r\n\r\nForwarded message\r\nFrom: HERS\r\n> HERS older\r\nHERS last\r\n"
def own(d, subject):
    return next((w["text"].strip() for w in d.writing() if w["subject"].endswith(subject)), None)

@test("391")
def passed_on_and_opened_again():
    desks.two_desks()
    A, B = desks.A, desks.B
    for how in ("forward", "redirect"):
        for kind, text in (("html", HTML), ("plain", PLAIN)):
            for made_plain in (False, True):
                subject = f"{how[:3]} {kind} {'made' if made_plain else 'as'}"
                deliver("ana", subject, headers={"Content-Type": f"text/{kind}; charset=utf-8"}, text=text)
                if not check(until(lambda: A.a.email(subject), 20), f"{subject}: it is here"): continue
                typed = "ours" if how == "forward" else ""
                A.do("cmd go-inbox", "wait 300")
                A.do(f'click "Outside, {subject}" listitem', "wait 800", f"cmd {how}", "wait 800")
                if typed: A.do('click "Letter" text', f"type {typed}")
                else: A.do("type zaza@example.org", "key enter")
                A.do("wait 500")
                if made_plain and kind == "html":
                    A.do('click "More" button', "wait 300", 'click "Plain text" menuitem', "wait 500"); A.tell('click "Use plain text" button')
                A.do("wait 2500"); A.quiet()
                check(own(A, subject) == typed, f"{subject}: what is ours, while it is written", A.writing())
                saved = until(lambda: next((e for e in desks.drafts() if e["subject"].endswith(subject)), None), 15)
                if not check(saved and "HERS last" in body(saved) or saved and "HERS one" in body(saved), f"{subject}: it is saved with everything", saved and body(saved)[:300]): A.close(); continue
                A.close()
                for d in (B, A):
                    d.quit(); d.start()
                    e = until(lambda: next((e for e in d.drafts() if e["jid"] == saved["id"]), None), 20)
                    if not check(e, f"{subject}: {d.name} sees the draft", d.drafts()): continue
                    d.tell(f"draft {e['id']}"); until(lambda: own(d, subject) is not None, 8)
                    check(own(d, subject) == typed, f"{subject}: {d.name} opens it: only ours is ours", d.writing())
                    d.a.shot(f"passed-{subject.replace(' ', '-')}-{d.name}")
                    d.close()
                    for w in range(6):
                        if not d.writing(): break
                        d.tell("key esc"); d.tell("wait 300")
                ana.ask("Email/set", destroy=[e["id"] for e in ana.emails()])
                until(lambda: not A.drafts() and not B.drafts(), 15)
if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__module__ == "__main__"]
    code = kit.run([])
    for d in (desks.A, desks.B):
        if d and d.a and d.alive(): d.quit()
    sys.exit(code)
