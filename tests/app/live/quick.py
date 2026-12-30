"""The field under a letter while the letter's own words are still on their way, or do not come at all; and a letter that
waits for the connection, seen in its conversation.  RUN=quick.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

LONG = " ".join(f"word{i}" for i in range(300))
def text_of(e): return " ".join(v.get("value", "") for v in e["bodyValues"].values())
def freeze(on):
    os.kill(int(open(os.environ["DIR"] + "/pid").read()), signal.SIGSTOP if on else signal.SIGCONT)
def arrived(subject):
    return next((text_of(e) for e in beka.emails(full=True) if e["subject"] == f"Re: {subject}"), None)
def opened_while_frozen(subject):
    """The letter is known, its words are not (they are loaded ahead for the inbox only), and the server says nothing for a while."""
    if not ana.box("Slow"):
        app[0].do('do box-new "ana@example.org::Slow"')
        until(lambda: ana.box("Slow"), 10)
    app[0].quit()
    deliver("ana", subject, text=LONG + "\n", frm="Beka Test <beka@example.org>", mail_from="beka@example.org")
    e = until(lambda: ana.email(subject), 10)
    ana.ask("Email/set", update={e["id"]: {"mailboxIds": {ana.box("Slow")["id"]: True}}})
    a = app[0] = App("one")
    until(lambda: (a.email(subject, "ana") or {}).get("where") == ["Slow"], 15)
    a.do('click "Slow" treeitem', "wait 500")
    freeze(True)
    a.do(f'click "Beka Test, {subject}"', "wait 300")
    check(a.email(subject, "ana")["body"] != 2, "the program knows the letter, not its words")
    a.do('click "Reply to Beka" button', "type My own words", "wait 100")
    return a

@test("283")
def the_words_come_late():
    try:
        a = opened_while_frozen("Late words")
        a.do("key ctrl+enter", "wait 700", 'expect "Loading the letter" status')
        a.shot("quick-waits")
        a.do("type , and more of them")
        freeze(False)
        got = until(lambda: arrived("Late words"), 25)
        check(got and "word299" in got, "the whole letter is quoted", got and got[-200:])
        check(got and "My own words, and more of them" in got, "with everything that was typed until then", got and got[:200])
    finally: freeze(False)

@test("283")
def the_words_do_not_come():
    try:
        a = opened_while_frozen("No words")
        a.do("key ctrl+enter")
        check(until(lambda: a.tell('expect "Not sent: the letter you are answering could not be loaded. Your words are kept."')[0], 12), "it says that the reply was not sent")
        a.shot("quick-late")
        a.do('expect "Throw this reply away" button')
        freeze(False)
        time.sleep(3)
        check(not arrived("No words"), "and it was not")
        a.do('click "Send" button')
        got = until(lambda: arrived("No words"), 25)
        check(got and "My own words" in got and "word299" in got, "pressed again it goes, with the whole quotation", got and got[-200:])
    finally: freeze(False)

@test("283")
def sent_without_them():
    try:
        a = opened_while_frozen("Unquoted")
        a.do("key ctrl+enter")
        until(lambda: a.tell('expect "Send without quoting"')[0], 12)
        a.do('click "Send without quoting" button')
        a.do("wait 500"); a.shot("quick-unquoted")
        # Nobody knows whether the letter that is answered was encrypted: it does not go unencrypted by itself (471), only when the person says so
        check(a.tell('tells "Beka Test has no key" The letter cannot be encrypted for everyone')[0], "it is encrypted by itself, and without a key it does not go"); a.do('click "Keep writing" button', "wait 200")
        [a.tell(c) for c in ('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "wait 200", 'click "Turn it off" button', "wait 300")]
        if a.tell('expect "Encrypt" switch')[0]: a.do("key esc", "wait 200")
        a.do("key ctrl+enter", "wait 500"); a.shot("quick-unquoted-sent")
        freeze(False)
        got = until(lambda: arrived("Unquoted"), 25)
        check(got and "My own words" in got and "word1" not in got and "wrote:" not in got, "sent as it is, without a piece of the letter", got)
    finally: freeze(False)

@test("283")
def opened_in_full():
    try:
        a = opened_while_frozen("Full sheet")
        a.do('click "Open in full" button', "wait 500")
        freeze(False)
        becomes(lambda: a.tell('expect "Letter" text')[0], "the sheet opens when the words are here", 15)
        d = until(lambda: next((text_of(e) for e in ana.emails(box=ana.box(role="drafts")["id"], full=True) if e["subject"] == "Re: Full sheet" and "word299" in text_of(e)), None), 15)
        check(d and "My own words" in d, "and holds what was typed, and all of the letter", d and d[-200:])
        a.tell('click "Throw away" button')
    finally: freeze(False)

@test("250")
def waits_in_its_conversation():
    a = app[0]
    deliver("ana", "Tram", text="Which tram?\n", frm="Beka Test <beka@example.org>", mail_from="beka@example.org")
    until(lambda: a.email("Tram", "ana"), 10)
    a.do("cmd go-inbox", "wait 300", 'click "Beka Test, Tram"', "wait 800")
    server("stop")
    try:
        becomes(lambda: all(x["state"] in (1, 2, 4) for x in a.model("none")["accounts"]), "the program notices that the server is gone", 20)
        a.do('click "Reply to Beka" button', "type The seven", "wait 1500", "key ctrl+enter", "wait 5500")
        a.shot("quick-tram")
        a.do('expect "Waits for the connection" status', 'expect "Take back" button', 'click "Take back" button', "wait 500", "check writing 1")
        a.do("key ctrl+enter", "wait 5500", 'expect "Waits for the connection" status')
    finally: server("start")
    got = until(lambda: arrived("Tram"), 60)
    check(got and "The seven" in got, "it goes out when the server is back", got)
    a.do("wait 1500", 'absent "Waits for the connection" status')
    a.shot("quick-tram-gone")

if __name__ == "__main__":
    names = sys.argv[1:]
    mine = [t for t in kit.tests if t[0].__module__ == "__main__"]
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in mine if not names or any(x in t[0].__name__ for x in names)]
    code = kit.run([])
    world.end()
    sys.exit(code)
