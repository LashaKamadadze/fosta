"""530: nothing that comes by itself takes the keyboard away from what is being done, and nothing typed for one thing lands in another. Somebody types all the
time while a letter cannot go, a reply comes late, the lock opens.   RUN=turns.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
app = mm.app
WORDS = "one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen twenty".split()
def seen(name, role=""): return app[0].tell(f'expect "{name}" {role}'.strip())[0]
def of(subject): return next((w for w in writing() if w["subject"] == subject), None)
def text(subject): return " ".join((of(subject) or {"text": ""})["text"].replace("\ufffc", " ").split())  # without the picture
def lies(): return sorted(e["subject"] for e in ana.emails(box=ana.box(role="inbox")["id"]))
def fields(): return app[0].json("fields")
def says(subject): return seen(f"“{subject}” was not sent yet.")
def begin(subject, words="", picture=False, to="beka"):
    a = app[0]; a.do("cmd compose", "wait 300", f"type {to}@example.org", "key enter", 'click "Subject"', f"type {subject}", 'click "Letter" text', *([f"type {words}"] if words else []), "wait 100")
    if picture: open(DIR + "/pic.png", "wb").write(PICTURE); a.do(f"clip image/png {DIR}/pic.png", "key ctrl+v")
def on_and_on(until_=None, pace=150, seconds=9):
    """Types word after word and never looks up; what was typed"""
    said, end = [], time.time() + seconds
    while time.time() < end:
        w = f"{WORDS[len(said) % 20]}{len(said)}"; app[0].do(f"type {w} ", f"wait {pace}"); said.append(w)
        if until_ and until_(): break
    for w in ("more", "words"): app[0].do(f"type {w} ", f"wait {pace}"); said.append(w)
    return " ".join(said)
def clear():
    mm.moody.set(""); a = app[0]
    for _ in range(6):
        if not writing(): break
        a.tell("key esc"); a.tell("wait 200"); a.tell('click "Keep writing" button'); a.tell("wait 200")
        for n in ("Throw away",): a.tell(f'click "{n}" button'); a.tell("wait 200")
    check(not writing(), "nothing is open", [w["subject"] for w in writing()]); a.do("cmd go-inbox", "wait 200"); steady()
def arrives(subject, words): e = until(lambda: next((x for x in beka.emails(subject, full=True) if x["subject"] == subject), None), 40); got = " ".join(body_of(e).split()) if e else None; check(got is not None and words in got, f"{subject} arrives with every word", (got, words))
def body_of(e): return re.sub(r"<[^>]+>", " ", " ".join(v["value"] for v in e["bodyValues"].values())).replace("&nbsp;", " ").replace("\xa0", " ")

@test("530")
def another_is_being_written():
    """A's picture cannot be uploaded while B is being typed: B gets every word and keeps the keyboard, A says it in a message and in its tab"""
    a = app[0]; mm.moody.set("upload:hang"); mm.moody.hang = 9; begin("Alpha", "Alphawords", True); a.do("key ctrl+enter", "wait 300"); begin("Beta")
    said = on_and_on(lambda: says("Alpha"), 150, 20); mm.moody.hang = 4; check(len(said.split()) >= 4, "it came in the middle of the words", said); check(says("Alpha"), "a message says that A has not gone"); a.shot("turns-says"); check(text("Beta") == said, "B has every word", (text("Beta"), said)); check(text("Alpha") == "Alphawords", "and A none of them", text("Alpha"))
    check(not seen("Keep writing", "button"), "no question stands over B"); check(a.tell('tells "Alpha" was not sent yet')[0], "A's tab says it"); more = on_and_on(None, 100, 1); check(text("Beta") == f"{said} {more}", "and B goes on", (text("Beta"), said, more))
    a.do("wait 3000"); check(not seen("Keep writing", "button") and of("Beta") and of("Beta")["text"], "B is open: A waits, also when nothing is typed"); mm.moody.set("")
    a.do("key ctrl+enter"); arrives("Beta", f"{said} {more}"); check(not beka.emails("Alpha"), "Ctrl+Enter in B sent B, and not A"); becomes(lambda: seen("Keep writing", "button"), "with B gone A comes forward and asks", 15); a.shot("turns-comes")
    a.do('click "Keep writing" button', "wait 300", "key ctrl+enter"); arrives("Alpha", "Alphawords"); clear()

@test("530")
def its_button():
    """'Open' brings it, and it goes when it is sent again. Not at once: right after the line broke Send fails for a moment, defect 531"""
    a = app[0]; mm.moody.set("upload:hang"); begin("Gamma", "Gammawords", True); a.do("key ctrl+enter", "wait 300"); begin("Delta"); on_and_on(lambda: says("Gamma")); mm.moody.set(""); a.do('click "Open" button', "wait 500"); check(seen("Keep writing", "button"), "the question is there")
    a.do('click "Keep writing" button', "wait 300", "type more", "wait 200"); time.sleep(6); a.do("key ctrl+enter"); arrives("Gamma", "Gammawords"); clear()

@test("530")
def in_the_search():
    """The same while somebody types into the search: the words stay there, and are no shortcuts for the list"""
    a = app[0]; inbox = lies(); mm.moody.set("upload:hang"); begin("Epsilon", "Epsilonwords", True); a.do("key ctrl+enter", "wait 300", "cmd search", "wait 300")
    said = on_and_on(lambda: says("Epsilon")); a.shot("turns-search"); got = [str(v).strip() for v in fields().values()]; check(said in got, "the search has every word", (said, got)); check(text("Epsilon") == "Epsilonwords", "and the letter none", text("Epsilon"))
    a.do("key esc", "wait 100", "key esc"); becomes(lambda: seen("Keep writing", "button"), "when all is still it comes forward", 15); time.sleep(1); check(lies() == inbox, "nothing was moved or deleted"); mm.moody.set(""); a.do('click "Keep writing" button', "wait 300"); clear()

@test("530")
def goes_while_searching():
    """A goes at last, by itself, while somebody types into the search: the keyboard stays there"""
    a = app[0]; inbox = lies(); mm.moody.set("upload:late"); begin("Zeta", "Zetawords", True); a.do("key ctrl+enter", "wait 200", "cmd search", "wait 200")
    said = on_and_on(lambda: not of("Zeta")); got = [str(v).strip() for v in fields().values()]; check(said in got, "the search has every word", (said, got)); arrives("Zeta", "Zetawords"); time.sleep(1); check(lies() == inbox, "nothing was moved or deleted"); a.do("key esc", "wait 100", "key esc"); clear()

@test("530")
def in_the_same():
    """Somebody goes on writing in the very letter that waits for its picture: the words go along, and the question waits for a pause"""
    a = app[0]; mm.moody.set("upload:late"); begin("Eta", "Etawords ", True); a.do("key ctrl+enter", "wait 100"); said = on_and_on(None, 120, 4); check(of("Eta") and said in text("Eta"), "it does not go in the middle of a word", (text("Eta"), said)); arrives("Eta", said)
    mm.moody.set("upload:hang"); begin("Theta", "Thetawords ", True); a.do("key ctrl+enter", "wait 100"); said = on_and_on(None, 120, 6); check(said in text("Theta"), "every word is in it", (text("Theta"), said)); becomes(lambda: seen("Keep writing", "button"), "the question comes in the pause", 10); mm.moody.set(""); a.do("wait 1000", 'click "Keep writing" button', "wait 300"); clear()

@test("530")
def waited_for():
    """Nobody does anything else: then the question comes at once, as before"""
    a = app[0]; mm.moody.set("upload:hang"); begin("Iota", "Iotawords", True); a.do("key ctrl+enter"); becomes(lambda: seen("Keep writing", "button"), "it asks", 8); check(not says("Iota"), "without a message"); mm.moody.set(""); a.do('click "Keep writing" button', "wait 300", "type and", "wait 200"); check(text("Iota").endswith("and") or "and" in text("Iota"), "and the letter has the keyboard", text("Iota")); clear()

def on_a_letter(n):
    """The cursor stands on a letter whose words are still on their way, and stay so for 4 s"""
    a = app[0]; mm.moody.set("api:words"); deliver("ana", f"Fetched {n}", "Quoted words.\n"); check(until(lambda: a.email(f"Fetched {n}", "ana"), 70), f"{n} is in the list"); a.do("cmd go-inbox", "wait 200", f'click "Outside, Fetched {n}" listitem', "wait 150")

@test("530")
def reply_typed_ahead():
    """Reply, and written on at once, while the letter that is answered is still being fetched: the words are no shortcuts, they stand in the reply"""
    a = app[0]; on_a_letter("first"); inbox = lies(); a.do("key r", "wait 30"); early = not writing(); check(early, "it is still being fetched"); said = []
    for w in ("hello", "dear", "people"): a.do(f"type {w} ", "wait 60"); said.append(w)
    check(not writing(), "still so after three words"); a.shot("turns-reply-waits"); open_ = until(lambda: writing(), 15); a.do("wait 600", "type end", "wait 300"); a.shot("turns-reply"); mm.moody.set(""); got = text(writing()[0]["subject"]) if open_ else None; note(f"the reply: {got!r}")
    check(got and got.startswith("hello dear people end"), "every word is in the reply", (got, fields())); time.sleep(3); check(lies() == inbox, "nothing was moved or deleted", (lies(), inbox)); clear()

@test("530")
def reply_given_up():
    """Reply, a word, and then the search, before the letter is there: the search has its words, and no reply jumps up over it"""
    a = app[0]; on_a_letter("second"); inbox = lies(); a.do("key r", "wait 30", "type hm ", "cmd search", "wait 60"); check(not writing(), "it is still being fetched"); said = on_and_on(None, 120, 6); a.shot("turns-given-up")
    got = [str(v).strip() for v in fields().values()]; check(said in got, "the search has every word", (said, got)); check(not writing(), "no reply has opened", writing()); mm.moody.set(""); time.sleep(1); check(lies() == inbox, "nothing was moved or deleted"); a.do("key esc", "wait 100", "key esc"); clear()

@test("530")
def reply_and_back():
    """Reply, and a click back into the letter before the reply is there: from then on the keys mean the letter again, e puts it away"""
    a = app[0]; on_a_letter("third"); inbox = lies(); a.do("key r", "wait 30"); check(not writing(), "it is still being fetched"); a.do('click "Fetched third" heading', "wait 50", "key e", "wait 300")
    same(lambda: [x for x in inbox if x not in lies()], ["Fetched third"], "it is archived, and nothing else", 15); mm.moody.set(""); time.sleep(5); check(not writing(), "no reply jumps up for a letter that was put away", writing()); clear()

@test("530")
def the_lock_opens():
    """The passphrase is typed once more while the first is still being checked: when it opens in the middle of that, the rest is no shortcut for the list (e is Archive) and lands in no letter"""
    a = app[0]; a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Set a passphrase"', "type correct horse", "key tab", "type correct horse", "key enter", "wait 1500", "key esc", "wait 300")
    inbox = lies(); a.do("cmd go-inbox", "wait 200", 'click "Outside, Own 3" listitem', "wait 600", "cmd settings", "wait 300", 'click "Privacy" tab', "wait 200", 'click "Lock now"', "wait 300", 'expect "Unlock"', "type correct horse", "key enter")
    n = 0
    while n < 40: a.do("type e", "wait 40"); n += 1
    a.do("wait 1500"); a.shot("turns-lock"); check(a.tell('absent "Unlock"')[0], "it is open"); check(lies() == inbox, "nothing was archived", (len(inbox), len(lies()))); check(not writing(), "no letter was begun", writing())
    a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Change" button', "wait 300", "type correct horse", "key enter", "wait 1500", "key esc", "wait 300"); clear()

def behind(subject, mood):
    """Sent with a picture, and locked before that has got through"""
    a = app[0]; mm.moody.set(mood); begin(subject, f"{subject}words", True); a.do("key ctrl+enter", "wait 100", "cmd settings", "wait 200", 'click "Privacy" tab', "wait 200", 'click "Lock now"', "wait 200", 'expect "Unlock"')
def opens(): app[0].do("type correct horse", "key enter", "type correct horse"); becomes(lambda: app[0].tell('absent "Unlock"')[0], "it opens", 15)

@test("530")
def behind_the_lock():
    """What a letter has to say while Fosta is locked waits, unnamed, and is said when it is open again: then the letter comes, or a message if another one is open"""
    a = app[0]; a.do("cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Set a passphrase"', "type correct horse", "key tab", "type correct horse", "key enter", "wait 1500", "key esc", "wait 300")
    behind("Lambda", "upload:hang"); time.sleep(9); check(not seen("“Lambda”") and not seen("Lambda") and not seen("Keep writing", "button"), "nothing of it on the lock"); a.shot("turns-behind"); opens()
    becomes(lambda: seen("Keep writing", "button"), "unlocked it comes forward and asks", 12); check(text("Lambda") == "Lambdawords", "without a key of the passphrase", text("Lambda")); mm.moody.set(""); a.do("wait 1200", 'click "Keep writing" button', "wait 300"); clear()
    begin("Open one", "Ownwords"); behind("Mu", "upload:hang"); time.sleep(9); check(not seen("“Mu”"), "nothing on the lock"); opens(); a.do("wait 500"); a.shot("turns-behind-busy")
    # both were open: the one that was not sent goes aside, the other one stays
    becomes(lambda: says("Mu"), "a message says it", 8); a.do("wait 3000"); check(not seen("Keep writing", "button") and a.tell('tells "Mu" was not sent yet')[0], "and its tab; no question over the other one"); check((text("Open one"), text("Mu")) == ("Ownwords", "Muwords"), "no key of the passphrase in either", (text("Open one"), text("Mu")))
    mm.moody.set(""); a.do('click "Open" button', "wait 500"); check(seen("Keep writing", "button"), "Open brings it"); a.do('click "Keep writing" button', "wait 300"); clear()
    behind("Nu", "upload:late"); arrives("Nu", "Nuwords"); check(not seen("Sent to"), "it goes while Fosta is locked, and the lock names nobody"); opens()
    a.do("wait 500", "cmd settings", "wait 300", 'click "Privacy" tab', "wait 300", *DOWN, 'click "Change" button', "wait 300", "type correct horse", "key enter", "wait 1500", "key esc", "wait 300"); clear()

if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "begins" or t[0].__module__ == "__main__"]
    code = kit.run(["begins"] + sys.argv[1:] if sys.argv[1:] else []); world.end(); sys.exit(code)
