"""437, one step beside: Send is pressed while there is no connection and the files are not on the server yet; the program goes on, is ended or killed; then the
line is back. The letter arrives once and whole, or it is still here and says so: never without its file.   RUN=../audit/file_later.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, posting, sealed_doubt
from kit import *
from desks import ana, beka
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
online = lambda d, yes=True: until(lambda: (d.a.model("none")["accounts"][0]["state"] == 0) == yes, 40)
@test("437")
def sent_without_a_connection():
    d = posting.A; sealed_doubt.keys(d); one, two = os.urandom(60000), os.urandom(3000)
    for name, data in (("one.bin", one), ("two.bin", two)): open(f"{DIR}/{name}", "wb").write(data)
    lost = 0
    for k, (what, end) in enumerate(((w, e) for w in ("files", "picture", "sealed") for e in ("stays", "quit", "kill"))):
        s = f"Late {what} {end}"; w = f"late{k}words"; d.line.set("on"); online(d); posting.reset()
        d.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}")
        if what == "sealed": d.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "key esc", "wait 150")
        d.do('click "Letter" text', f"type {w}", "wait 300"); d.quiet(); d.line.set("cut"); online(d, False)
        if what == "picture": d.do(f"clip image/png {TOP}/tests/media/p2-8.png", 'click "Letter" text', "key ctrl+end", "key ctrl+v", "wait 1500")
        else: d.do(f'drop "Letter" text {DIR}/one.bin', "wait 400", f'drop "Letter" text {DIR}/two.bin', "wait 1500")
        before = [(x["files"], x["file_error"]) for x in d.writing()]; d.tell("key ctrl+enter"); d.tell("wait 2500"); d.a.shot(f"late-{k}-cut"); open_ = [x["subject"] for x in d.writing()]
        said = d.tell('expect "Keep writing" button')[0]; check(said or s not in open_, f"{s}: when it does not go it says why", open_)
        if end == "quit": d.quit(); d.start(wait=False); time.sleep(2)
        if end == "kill": d.kill(); d.start(wait=False); time.sleep(2)
        d.line.set("on"); online(d); got = until(lambda: [e for e in beka.emails(s, full=True)], 30)
        if not got:  # it did not go by itself: it has to lie here, and one press later it goes
            d.a.shot(f"late-{k}-here"); here = [x["subject"] for x in d.writing()] + [o["subject"] for o in d.a.model("none")["outbox"]] + [e["subject"] for e in d.drafts()]
            check(s in here, f"{s}: it is still here", here)
            if s not in [x["subject"] for x in d.writing()]:
                e = next((e for e in d.drafts() if e["subject"] == s), None); d.tell(f"draft {e['id']}") if e else None; d.tell("wait 2500")
            d.tell('click "Keep writing" button'); d.tell("wait 400"); d.tell(f'click "{s}" tab'); d.tell("wait 500"); d.tell("key ctrl+enter"); got = until(lambda: [e for e in beka.emails(s, full=True)], 30)
        time.sleep(4); got = beka.emails(s, full=True); d.a.shot(f"late-{k}-end")
        note(f"{s}: files before {before}, letters open after Send {open_}, arrived {len(got)}")
        if not check(len(got) == 1, f"{s}: it arrives, once", (len(got), [(x["subject"], x["files"], x["file_error"]) for x in d.writing()])): continue
        if what == "sealed":
            kind, text, files = sealed_doubt.opened(beka, s); check(kind == "multipart/encrypted" and w in text and sorted(files) == ["one.bin", "two.bin"] and files["one.bin"] == one and files["two.bin"] == two, f"{s}: encrypted, with both files to the byte", (kind, text[:60], {n: len(b or b'') for n, b in files.items()}))
        else:
            names = {a["name"]: beka.blob(a["blobId"]) for a in got[0]["attachments"]}
            check((names.get("one.bin"), names.get("two.bin")) == (one, two) if what == "files" else any(len(b) > 60 for b in names.values()), f"{s}: with all its files to the byte", {n: len(b) for n, b in names.items()})
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
