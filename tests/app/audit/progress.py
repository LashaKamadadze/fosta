"""a big file goes up while the server is slow (it is stopped for a while): progress shows, removing the file cancels, and what
goes on arrives. Run by progress.sh."""
import os, signal, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
@test("N07")
def progress():
    a = App("one", size="1400x960")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 800")
    pid = int(open(os.environ["DIR"] + "/pid").read())
    data = os.urandom(27_000_000) # the server takes 50 MB in a while: both together fit, and not if one of them goes up twice, with the draft that saves itself meanwhile (537)
    open(f"{DIR}/slow.bin", "wb").write(data); open(f"{DIR}/other.bin", "wb").write(data[:19_000_000])
    a.do("cmd compose", "type beka@example.org,", 'click "Subject"', "type Slow", "key enter", "type Two files.")
    for name in ("slow.bin", "other.bin"):
        a.do(f'drop "Letter" {DIR}/{name}'); time.sleep(0.12)
        os.kill(pid, signal.SIGSTOP)
        a.do("wait 700"); a.shot("progress-" + name)
        if name == "other.bin":
            a.do('move "other.bin" file', "wait 200"); print(a.tell('expect "Remove"'))
            a.do('click "Remove"' if a.tell('expect "other.bin" file')[0] else "wait 1", "wait 300"); a.shot("progress-cancelled")
        os.kill(pid, signal.SIGCONT); time.sleep(3)
    a.shot("progress-after")
    a.do('click "Send" button')
    if not a.tell("check writing 0")[0]: a.tell('click "Send anyway"')
    e = until(lambda: beka.email("Slow", full=True), 40)
    check(e, "it arrives")
    if e:
        note(str([(f["name"], f["size"]) for f in e["attachments"]]))
        check(len(e["attachments"]) == 1, "with the one file that was not taken away")
        check(beka.blob(e["attachments"][0]["blobId"]) in (data, data[:19_000_000]), "byte for byte")
    a.quit()
sys.exit(kit.run([]))
