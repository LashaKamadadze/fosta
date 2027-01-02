"""Letting others see a mailbox or the contacts: what the dialog says and does, what stands on the server afterwards, what the other one
sees in a program of his own, and that it leaves him when it is taken back.
  RUN=sharing.py tests/app/withdraw.sh"""
import json, os, sys, time, urllib.request
sys.dont_write_bytecode = True
from kit import *
import kit

ana, beka, dato = Server("ana"), Server("beka"), Server("dato")
app = [None, None]
READ = {"mayReadItems"}
WRITE = READ | {"mayAddItems", "mayRemoveItems", "maySetSeen", "maySetKeywords"}
ALL = WRITE | {"mayCreateChild", "mayRename", "mayDelete", "mayShare"}
known = set(ana.box(role="inbox")["myRights"])
GIVE = ('click "Share" button', 'expect "Is this who you mean?"', 'click "Share" button')  # who it is, is always shown first

import base64
def admin(method, path, body=None): return urllib.request.urlopen(urllib.request.Request(URL + ("/jmap/" if "jmap" in path else "/api/" + path), method=method, data=body and json.dumps(body).encode(), headers={"Authorization": "Basic " + base64.b64encode(b"admin:admin-secret").decode(), "Content-Type": "application/json"})).read()
def one(method, **args): admin("POST", "../jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [["x:" + method, args, "0"]]})
def allow(yes):
    if os.environ.get("STALWART_IS") != "0": one("Sharing/set", update={"singleton": {"allowDirectoryQueries": yes == "true"}}); one("Action/set", create={"r": {"@type": "ReloadSettings"}}); return time.sleep(1)
    admin("POST", "settings", [{"type": "insert", "prefix": None, "values": [["sharing.allow-directory-query", yes]], "assert_empty": False}]); admin("GET", "reload")
def rights(name=None, role=None, kind="Mailbox"):
    """Who may do what with it, as the server has it: {person: rights}"""
    if kind == "Mailbox": id = ana.box(name, role)["id"]
    else: id = next(b["id"] for b in ana.ask(kind + "/get", ids=None)["list"] if b["isDefault"])
    who = {ana.id: "ana", beka.id: "beka", dato.id: "dato"}
    o = ana.ask(kind + "/get", ids=[id], properties=["id", "shareWith"])["list"][0]
    return {who.get(k, k): {r for r, on in v.items() if on} for k, v in (o.get("shareWith") or {}).items()}
def has(a, name, role=""): return a.tell(f'expect "{name}" {role}'.strip())[0]
def start(home, who):
    a = App(home, size="1400x960")
    a.do('expect "Welcome to Fosta"'); sign_in(a, who); agree(a)
    becomes(lambda: has(a, "Open the inbox"), f"{who} is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 500")
    return a
def dialog(a, box): a.do(f'rclick "{box}" treeitem', "wait 200", 'click "Share" menuitem', "wait 300", 'expect "Who sees it now"')
def names(a): return [b["name"] for b in a.model("none")["boxes"]]
def sign(a, box): return next((b["shared"] for b in a.model("none")["boxes"] if b["name"] == box), None)
def said(a): return [x["error"] for x in a.model("none")["accounts"] if x.get("error")]

@test("share")
def mailbox():
    r = ana.ask("Mailbox/set", create={"p": {"name": "Choir"}}); choir = r["created"]["p"]["id"]
    ana.ask("Mailbox/set", create={"c": {"name": "Money", "parentId": choir}})
    for s, box in (("Rehearsal", "Choir"), ("Bills", "Money")):
        deliver("ana", s); until(lambda: ana.email(s))
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box(box)["id"]: True}}})
    a = app[0] = start("one", "ana")
    becomes(lambda: {"Choir", "Money"} <= set(names(a)), "her mailboxes are here", 15)
    dialog(a, "Choir"); becomes(lambda: has(a, "Nobody but you."), "nobody sees it at first"); a.shot("sharing-empty")
    check(sign(a, "Choir") is False, "and it has no sign")
    # Nobody is chosen by itself: a part of a name, Enter and Tab
    a.do("type bek", "wait 200", "key enter", "wait 100"); check(not has(a, "beka@example.org will see"), "Enter alone chooses nobody"); check(a.tell("key tab")[0] and not rights("Choir"), "nor does Tab")
    a.do('click "Who should see it" text', "key ctrl+a", "type beka@example.org", "wait 100")
    a.do('expect "beka@example.org will see every letter in this mailbox, also those that come later, but cannot change anything. Your mailboxes inside it are not shared with it."')
    check(rights("Choir") == {}, "nothing has happened yet"); a.shot("sharing-before")
    a.do('click "Share" button', 'expect "Is this who you mean?"'); time.sleep(1); check(rights("Choir") == {}, "nothing before it is confirmed"); a.do('tells "Is this who you mean?" Beka Test (beka@example.org) will see every letter in this mailbox, also those that come later, but cannot change anything.', 'click "Share" button'); same(lambda: rights("Choir"), {"beka": READ}, "beka may read, and nothing else")
    becomes(lambda: has(a, "Beka Test, beka@example.org"), "he stands in the list with his address"); a.shot("sharing-one")
    check(rights("Money") == {}, "what is inside is not shared, as was said")
    becomes(lambda: sign(a, "Choir"), "the mailbox bears its sign"); check(not sign(a, "Money"), "the one inside does not")
    # The wrong names
    for who, why in (("nobody@example.org", "Your mail server names nobody with the address nobody@example.org"), ("ka@example.org", "Your mail server names nobody"), ("ana@example.org", "This is yours already.")):
        a.do('click "Who should see it" text', "key ctrl+a", f"type {who}", "wait 100", 'click "Share" button'); becomes(lambda: has(a, why), f"{who}: it is said why not", 5)
        check(rights("Choir") == {"beka": READ}, f"{who}: and nobody else sees it", rights("Choir"))
    a.shot("sharing-refused")
    # The other two, each asked about when it changes something for somebody who is there
    for right, want, word in (("Can read and change", WRITE, "can mark, move, delete and add letters"), ("Can read, change and share", ALL, "rename and delete the mailbox, make mailboxes inside it, and share it with others")):
        a.do('click "What Beka Test may do"', "wait 200", f'click "{right}"', "wait 200", 'expect "Change what they may do?"'); a.shot("sharing-" + right.split()[-1])
        check(rights("Choir")["beka"] != want, "not before it was answered")
        a.do('click "Change" button'); same(lambda: rights("Choir"), {"beka": want}, right); a.do("wait 500")
    # Rights that another program gave: shown as such, and as they were when somebody else is added
    odd = {"mayReadItems": True, "maySetSeen": True, "maySetKeywords": True}
    ana.ask("Mailbox/set", update={choir: {"shareWith": {beka.id: odd}}}); a.do('click "Done"', "wait 300"); dialog(a, "Choir")
    becomes(lambda: has(a, "What Beka Test may do"), "he stands there"); a.do('click "What Beka Test may do"', "wait 200"); check(has(a, "Other rights"), "other rights are called so"); a.shot("sharing-other"); a.do("key esc", "wait 200")
    a.do("type dato@example.org", "wait 100", *GIVE); same(lambda: rights("Choir"), {"beka": set(odd), "dato": READ}, "another one is added, and they stay")
    a.do("wait 400"); a.shot("sharing-two")
    a.do("theme light", "wait 200"); a.shot("sharing-light"); a.do("size 420 800 1", "wait 300"); a.shot("sharing-narrow"); a.do("theme dark", "size 1400 960 1.5", "wait 300"); a.shot("sharing-150"); a.do("size 1400 960 1", "wait 200")
    # Taken back: a question, and then it is
    a.do('click "Stop sharing with Beka Test" button', "wait 200", 'expect "Stop sharing?"'); a.shot("sharing-ask"); a.do("key esc", "wait 200"); check("beka" in rights("Choir"), "Esc changes nothing")
    for who, left in (("Beka", {"dato": READ}), ("Dato", {})):
        a.do(f'click "Stop sharing with {who} Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), left, f"{who} is out"); a.do("wait 500")
    becomes(lambda: has(a, "Nobody but you."), "nobody again"); becomes(lambda: sign(a, "Choir") is False, "and the sign is gone"); a.do('click "Done"', "wait 300")

@test("share")
def both_ends():
    """ana shares, beka reads in a program of his own; he cannot change it; it leaves him with its letters"""
    a, b = app[0], start("two", "beka")
    dialog(a, "Choir"); a.do("type beka@example.org", "wait 100", *GIVE); same(lambda: rights("Choir"), {"beka": READ}, "shared"); a.do("wait 300", 'click "Done"')
    t = time.time(); becomes(lambda: "Choir" in names(b) and b.email("Rehearsal"), "it reaches him with its letter, by itself, and at once", 15); note(f"after {time.time() - t:.1f} s")
    becomes(lambda: has(b, "ana shares the mailbox “Choir” with you."), "and it is said", 5); b.shot("sharing-his-news")
    check("Money" not in names(b) and not b.email("Bills"), "without the mailbox inside it")
    b.do("wait 300", 'click "Choir" treeitem', "wait 500", 'click "Outside, Rehearsal"', "wait 1500"); b.quiet(20); b.shot("sharing-his")
    check("$seen" not in ana.keywords("Rehearsal") and not said(b), "read, and nothing was refused", said(b))
    b.tell("cmd archive"); b.tell("cmd star"); time.sleep(1); b.quiet(20)
    check(ana.where("Rehearsal") == ["Choir"] and not ana.keywords("Rehearsal"), "he can neither move nor mark it", (ana.where("Rehearsal"), ana.keywords("Rehearsal")))
    check(has(b, "Ana lets you only read") or has(b, "ana lets you only read"), "and it is said why"); b.shot("sharing-his-refused")
    b.do('rclick "Choir" treeitem', "wait 200"); check(not has(b, "Share", "menuitem"), "what is hers he does not share on"); b.do("key esc")
    # Taken back
    dialog(a, "Choir"); a.do("wait 500", 'click "Stop sharing with Beka Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "taken back"); a.do("wait 300", 'click "Done"')
    t = time.time(); becomes(lambda: "Choir" not in names(b) and not b.email("Rehearsal"), "it leaves him, with its letter", 15); note(f"after {time.time() - t:.1f} s"); check(has(b, "ana no longer shares “Choir” with you."), "and that is said too"); b.shot("sharing-his-gone")
    check(not has(b, "Outside, Rehearsal"), "nothing of it stays in view"); check(ana.where("Rehearsal") == ["Choir"], "hers is where it was")
    b.tell("cmd search"); b.do("type Rehearsal", "wait 1500"); check(not has(b, "Outside, Rehearsal", "listitem"), "nor does a search find it"); b.do("key esc", "key esc"); b.quit()
    b = app[1] = App("two", size="1400x960"); time.sleep(3); check("Choir" not in names(b) and not b.email("Rehearsal"), "nor after another start")

@test("share")
def contacts():
    a, b = app
    book, named = next((x["id"], x["name"]) for x in ana.ask("AddressBook/get", ids=None)["list"])
    card = lambda n, m: {"@type": "Card", "version": "1.0", "addressBookIds": {book: True}, "name": {"full": n}, "emails": {"a": {"address": m}}}
    ana.ask("ContactCard/set", create={"x": card("Gia Tenor", "gia@example.net")})
    a.do("cmd refresh", "cmd go-contacts", "wait 1500"); becomes(lambda: has(a, "Gia Tenor"), "her contact is here", 15)
    a.do('click "Import, export, duplicates"', "wait 200", 'click "Share" menuitem', "wait 500"); a.shot("sharing-book")
    a.do("type beka@example.org", "wait 100", 'expect "beka@example.org will see every contact in this address book with its addresses, numbers and notes, but cannot change anything."', *GIVE)
    same(lambda: rights(kind="AddressBook"), {"beka": {"mayRead"}}, "he may read them"); a.do("wait 400", 'click "Done"', "wait 300"); a.shot("sharing-book-sign")
    b.do("cmd go-contacts", "wait 300"); becomes(lambda: has(b, "Gia Tenor"), "they reach him at once", 15); check(has(b, f"ana shares the contacts “{named}” with you."), "and it is said")
    b.do('click "Gia Tenor"', "wait 400"); b.shot("sharing-book-his"); b.do("key e", "wait 300")
    check(has(b, "ana lets you only read these contacts.") or has(b, "Ana lets you only read these contacts."), "he cannot change one, and is told"); check(not has(b, "Save", "button"), "no form opens")
    b.do("key delete", "wait 500"); b.quiet(); check(has(b, "Gia Tenor") and len(ana.ask("ContactCard/get", ids=None)["list"]) == 1 and not said(b), "nor delete one", said(b))
    # To change them, too
    a.do('click "Import, export, duplicates"', "wait 200", 'click "Share" menuitem', "wait 800", 'click "What Beka Test may do"', "wait 200", 'click "Can read and change"', "wait 200", 'click "Change" button')
    same(lambda: rights(kind="AddressBook"), {"beka": {"mayRead", "mayWrite"}}, "he may change them"); a.do("wait 400", 'click "Done"')
    def opens(): b.do("key e", "wait 300"); return has(b, "Save", "button")
    becomes(opens, "he learns it", 15)
    b.do('click "Company" text', "type Choir of Beka", 'click "Save" button', "wait 500"); b.quiet()
    same(lambda: [list(c.get("organizations", {}).values())[0]["name"] for c in ana.ask("ContactCard/get", ids=None)["list"] if c.get("organizations")], ["Choir of Beka"], "what he changes is changed for her")
    a.do('click "Import, export, duplicates"', "wait 200", 'click "Share" menuitem', "wait 800", 'click "Stop sharing with Beka Test" button', "wait 300", 'click "Stop sharing" button')
    same(lambda: rights(kind="AddressBook"), {}, "taken back"); a.do("wait 400", 'click "Done"')
    becomes(lambda: not has(b, "Gia Tenor"), "and they leave him", 15); check(has(b, f"ana no longer shares the contacts “{named}” with you."), "said as well"); b.shot("sharing-book-gone")

@test("share")
def by_keyboard():
    """The command, and the menu key on the line; and without a line"""
    a = app[0]; a.do("cmd go-inbox", "wait 300", "key ctrl+k", "wait 200", "type share", "wait 300"); a.shot("sharing-command"); a.do("key enter", "wait 500", 'expect "Share “Inbox”"')
    a.do("type beka@example.org", "wait 100", "key ctrl+enter", 'expect "Is this who you mean?"', "key enter"); same(lambda: rights(role="inbox"), {"beka": READ}, "Ctrl+Enter shares"); a.do("wait 500", "key esc", "wait 300"); check(not has(a, "Who sees it now"), "Esc closes")
    a.do("wait 300"); a.shot("sharing-inbox-sign")
    a.do("wait 300", 'click "Choir" treeitem', "wait 300")
    def reached(): # Tab walks to the open mailbox, the only line of the tree it stops at
        a.do("key tab", "wait 60", "key menu", "wait 250")
        return a.tell('expect "Share" menuitem')[0] or a.tell("key esc") and None
    check(any(reached() for _ in range(30)), "with Tab and the menu key, too"); a.shot("sharing-menu"); a.do("key esc")
    a.quit(); a = app[0] = App("one", size="1400x960"); time.sleep(.5); check(sign(a, "Inbox"), "the sign is there at once after another start")
    server("stop"); time.sleep(2); becomes(lambda: not a.model("none")["online"], "no line", 30)
    a.do('rclick "Inbox" treeitem', "wait 200"); a.shot("sharing-menu-offline"); a.do('click "Share" menuitem', "wait 500"); check(has(a, "There is no connection to the server right now."), "it is said"); a.shot("sharing-offline")
    server("start"); becomes(lambda: a.model("none")["online"], "the line is back", 60)
    def again(): a.tell('click "Try again"'); return has(a, "Beka Test, beka@example.org")
    becomes(again, "and it goes on", 20); a.do('click "Done"', "wait 200")

@test("share")
def georgian():
    a = app[0]; a.do("cmd go-inbox", "wait 200"); a.quit()
    with open(a.home + "/config/fosta/settings", "a") as f: f.write("language = ka\n")
    a = app[0] = App("one", size="1400x960"); time.sleep(2)
    a.do("cmd share", "wait 1200", "type dato@example.org", "wait 200"); a.shot("sharing-ka"); a.do("size 420 800 1", "wait 300"); a.shot("sharing-ka-narrow"); a.do("theme light", "size 1400 960 1.5", "wait 300"); a.shot("sharing-ka-150")

@test("share")
def not_looked_up():
    """A server where nobody may look up anybody (the usual setting of Stalwart 0.15). Then it is said, and nobody is said not to exist"""
    allow("false"); a = App("three", size="1400x960")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a); becomes(lambda: has(a, "Open the inbox"), "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500")
    a.do("cmd share", "wait 1000"); a.shot("sharing-unknown"); before = rights(role="inbox"); check(before == {"beka": READ} and has(a, "Someone unknown, No address shown"), "who it is is not told", before)
    a.do("type dato@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Your mail server does not let people look each other up, and it names nobody with the address dato@example.org among those who share something with you."), "it is said why", 5); a.shot("sharing-forbidden"); check(rights(role="inbox") == before, "nothing is changed")
    a.do('click "Stop sharing" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights(role="inbox"), {}, "taking back works all the same"); a.quit(); allow("true")

def main(first):
    names_ = sys.argv[1:]
    code = kit.run([first] + names_ if names_ else [])
    for a in app:
        if a: a.quit()
    sys.exit(code)
if __name__ == "__main__": main("mailbox")
