"""An account is removed: of its letters no file stays on this computer, sealed or not. Letters with files that were sent, that wait, that were taken back, that lie open in a draft; the program killed
right after Send, and ended while they waited.   RUN=account_files.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
from account_goes import beka_in, the_question
app = mm.app
def there(kind): # what lies there of files: data/out (sealed copies of what was sent), data/letters (open letters), cache/blobs
    top = f"{app[0].home}/" + {"out": "data/fosta/out", "letters": "data/fosta/letters", "blobs": "cache/fosta/blobs"}[kind]
    return sorted(f for f in (os.listdir(top) if os.path.isdir(top) else []) if f != "key.check")
def with_file(subject, name, send=True):
    path = f"{DIR}/{name}"
    with open(path, "wb") as f: f.write(os.urandom(30000))
    app[0].do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', "type Filewords", f'drop "Send" {path}', f'expect "{name}" file', "wait 500")
    if send: app[0].do("key ctrl+enter", "wait 300")
    return path

def forgotten(): # one that nothing names any more, as an end in the wrong moment may leave it: just written, for its age must not matter
    path = f"{app[0].home}/data/fosta/out/{'ab' * 20}"; os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f: f.write(os.urandom(500))
    return path

@test()
def no_file_stays():
    a = app[0]; with_file("File sent", "sent.bin"); check(until(lambda: len(gone("File sent")) == 1, 60), "one arrives"); steady()
    raw = f"From: Outside <outside@example.net>\r\nTo: ana@example.org\r\nSubject: Thrown away\r\nMessage-ID: <thrown@example.net>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nx\r\n--b\r\nContent-Type: text/plain; name=old.txt\r\nContent-Disposition: attachment; filename=old.txt\r\n\r\nOld words\r\n--b--\r\n"
    deliver("ana", "Thrown away", raw=raw.encode()); until(lambda: a.email("Thrown away"), 30) # its file was looked at, and then the letter was deleted for good
    a.do("cmd go-inbox", "wait 300", 'click "Outside, Thrown away" listitem', "wait 600", 'click "old.txt"', "wait 800", "key esc", "wait 200", "cmd delete", "wait 500", 'click "Trash" treeitem', "wait 400", 'click "Outside, Thrown away" listitem', "wait 300", "cmd delete-forever", "wait 500")
    if a.tell('expect "Delete this letter for good?"')[0]: a.do('click "Delete" button')
    a.do("wait 1000")
    check(until(lambda: not a.email("Thrown away"), 30), "deleted for good"); mm.moody.set("all:503"); a.do("key ctrl+r", "wait 500")
    os.remove(with_file("File waits", "waits.bin")) # nobody else has it any more
    a.do("wait 1500"); with_file("File taken back", "back.bin"); a.do("cmd undo", "wait 800", "key esc", "wait 500")
    with_file("File in a draft", "draft.bin", False); a.do("wait 1500", "key esc", "wait 500")
    with_file("File and a kill", "kill.bin"); app[0].kill(); back(); a = app[0]; a.do("wait 5000")
    with_file("File and an end", "end.bin"); back("quit"); a = app[0]; a.do("wait 5000")
    had = there("out"); note(f"before: out {len(had)}, letters {len(there('letters'))}, blobs {len(there('blobs'))}"); check(had, "sealed copies lie here")
    the_question(a); a.do("key tab", 'click "Remove" button', "wait 1500"); check(not a.model("none")["accounts"], "the account is gone")
    check(until(lambda: not there("out"), 20), "no sealed copy of a file stays", there("out")); check(until(lambda: not there("blobs"), 10), "nothing in the cache", there("blobs")); check(not there("letters"), "no open letter", there("letters"))
    back("quit"); app[0].do("wait 4000"); check(not there("out") and not there("letters"), "nor after another start", (there("out"), there("letters"), app[0].tail(800) if there("out") else ""))
    app[0].quit(); stray = forgotten(); app[0] = App("one"); check(until(lambda: not os.path.exists(stray), 20), "nor one that was forgotten, however new it is", there("out")); app[0].quit()

@test()
def forgotten_copy():
    """The forgotten copy may be of the account that is removed, while another stays: it goes at once, or at the next start when the program is killed just then. What waits in the other account stays, and arrives"""
    a = app[0] = App("one"); sign_in(a, "ana"); until(lambda: a.tell('expect "Open the inbox"')[0], 60); a.do("wait 300", 'click "Open the inbox"', "wait 300"); check(steady(), "one begins anew, as somebody new would")
    for killed in (False, True):
        a = app[0]
        if not killed: beka_in()
        else: a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "ana"); until(lambda: a.tell('expect "Open the inbox"')[0], 60); a.do("wait 300", 'click "Open the inbox"', "wait 300"); check(steady(), "ana is in again")
        back("quit"); app[0].quit(); stray = forgotten(); app[0] = App("one"); a = app[0]; check(steady(), "both are here"); check(os.path.exists(stray), "while both are here it is let alone")
        ids = [x["email"] for x in a.model("none")["accounts"]]; the_question(a); a.do("key tab", 'click "Remove" button')
        if killed: a.kill(); app[0] = App("one"); a = app[0]
        check(until(lambda: not os.path.exists(stray), 20), "it goes with the account" + (", after a kill in that moment" if killed else ""), there("out")); check([x["email"] for x in a.model("none")["accounts"] if x["email"] == "beka@example.org"], "and the other one stays", ids)
    app[0].quit()

if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["begins"] + (names or ["no_file_stays", "forgotten_copy"]))
    world.end(); sys.exit(code)
