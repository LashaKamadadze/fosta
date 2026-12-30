"""The server keeps a note of every letter that was sent, and at some number takes no more (Stalwart 1.3: 500). Fosta deletes its own when
a letter is over, never those of other programs, and says what is true when only those are left (366).
RUN=crowded.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import kit, world
from kit import *
from world import *
import t1_start
from withdraw import make_keys
from ways_out import unique
dato = Server("dato")
MOST, KNOWS = 500, os.environ.get("STALWART_IS") == "1"
URN = "EmailSubmission/"

def notes():
    return ana.ask(URN + "query", limit=2000, calculateTotal=True)
def total():
    return len(notes()["ids"])
def fill(n):
    """So many notes that another program has made: one letter of its own, sent again and again. Their ids"""
    drafts = ana.box(role="drafts")["id"]
    letter = ana.ask("Email/set", create={"e": {"mailboxIds": {drafts: True}, "subject": "Of another program", "from": [{"email": "ana@example.org"}], "bodyValues": {"t": {"value": "x"}}, "bodyStructure": {"partId": "t", "type": "text/plain"}}})["created"]["e"]["id"]
    me, made = ana.ask("Identity/get", ids=None)["list"][0]["id"], []
    while len(made) < n:
        k = min(50, n - len(made))
        r = ana.ask(URN + "set", create={f"s{i}": {"identityId": me, "emailId": letter, "envelope": {"mailFrom": {"email": "ana@example.org"}, "rcptTo": [{"email": "big@example.org"}]}} for i in range(k)})
        if not check(len(r.get("created") or {}) == k, "another program can send as well", r.get("notCreated")): break
        made += [x["id"] for x in r["created"].values()]
    return made
def write(subject, words, bcc=False):
    a = app[0]
    a.do("cmd compose", "wait 300", "type beka@example.org", "key enter", *(["key ctrl+shift+b", "wait 150", "type dato@example.org", "key enter"] if bcc else []), 'click "Subject"', f"type {subject}")
    if bcc: a.do('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "key esc", "wait 150")
    a.do('click "Letter" text', f"type {words}")
    if bcc: check(a.tell('expect "Encrypted" chip')[0], "it is encrypted")
    a.do("key ctrl+enter", "wait 300")
def had(s, subject):
    return len([e for e in s.emails() if e["subject"] == subject])
def untouched(theirs):
    left = set(notes()["ids"])
    return not [i for i in theirs if i not in left]
def cleared(but):
    app[0].do("cmd refresh")
    return until(lambda: total() == but, 20, .3)

@test("366")
def of_its_own_accord():
    for i in range(3): write(f"In time {i}", "a few words")
    for i in range(3): check(until(lambda: had(beka, f"In time {i}") == 1, 25), f"letter {i} arrives")
    app[0].quiet()
    check(cleared(0), "the notes of letters that are over are deleted with the ordinary look", total())
    check(all(ana.where(f"In time {i}") == ["sent"] for i in range(3)), "and the letters lie in Sent")

theirs = []
@test("366")
def nearly_full():
    theirs[:] = fill(MOST - 2)
    for i in range(7): write(f"Close {i}", "a few words")
    for i in range(7): check(until(lambda: had(beka, f"Close {i}") == 1, 30), f"letter {i} arrives, once", had(beka, f"Close {i}"))
    app[0].quiet()
    check(untouched(theirs), "nothing of the other program is deleted")
    check(cleared(len(theirs)), "and nothing of ours stays", total())

@test("366", "353")
def sealed_with_one_place():
    make_keys("ana", "beka", "dato")
    theirs.extend(fill(1))
    write("For few eyes", unique("sealed"), bcc=True)
    check(until(lambda: had(beka, "For few eyes") == 1 and had(dato, "For few eyes") == 1, 40), "both parts go through the one place that is left", (had(beka, "For few eyes"), had(dato, "For few eyes")))
    app[0].quiet()
    check(until(lambda: ana.where("For few eyes") == ["sent"] and had(ana, "For few eyes") == 1, 10), "one letter, in Sent", ana.where("For few eyes"))
    check(untouched(theirs), "nothing of the other program is deleted")
    check(cleared(len(theirs)), "and nothing of ours stays", total())

@test("366")
def full_of_others():
    if not KNOWS: return note("0.15 keeps as many as there are")
    a = app[0]
    theirs.extend(fill(MOST - total()))
    write("No place", "a few words")
    check(until(lambda: a.tell('expect "Your letter “No place” could not be sent."')[0], 25), "it did not go")
    a.do('click "Show" button', "wait 800")
    a.shot("crowded-full")
    check(until(lambda: a.tell('expect "The server\'s list of sent letters is full."')[0], 15), "it says what is the matter")
    check(not a.tell('expect "Your mailbox is full."')[0], "and not that the mailbox is full")
    check(not had(beka, "No place") and untouched(theirs), "it has not gone, and nothing is deleted")
    gone = theirs.pop()
    check(gone in (ana.ask(URN + "set", destroy=[gone]).get("destroyed") or []), "the other program clears one")
    a.do('click "Try again" button')
    check(until(lambda: had(beka, "No place") == 1, 30), "then it goes")
    time.sleep(2)
    check(had(beka, "No place") == 1 and ana.where("No place") == ["sent"], "once", (had(beka, "No place"), ana.where("No place")))
    check(untouched(theirs), "nothing of the other program is deleted")

if __name__ == "__main__":
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
