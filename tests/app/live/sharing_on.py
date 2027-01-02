"""Sharing, what goes further: somebody found by a second address, what others share is said also when it happened while the program was away, sharing on
what is somebody else's, more mailboxes than the server tells at once, and whom one can still find where nobody may be looked up.
  RUN=sharing_on.py tests/app/withdraw.sh"""
import signal, sys
sys.dont_write_bytecode = True
import kit
from kit import *
import sharing
from sharing import *
kit.tests[:] = []

V0 = os.environ.get("STALWART_IS") == "0"
def alias(user, name):
    if V0: return admin("PATCH", f"principal/{user}", [{"action": "addItem", "field": "emails", "value": f"{name}@example.org"}])
    who = next(x for x in stalwart1("Account/get", ids=None)["list"] if x["name"] == user)
    r = stalwart1("Account/set", update={who["id"]: {"aliases": {"0": {"name": name, "domainId": who["domainId"]}}}}); check(who["id"] in (r.get("updated") or {}), "the alias is made", r)
def stalwart1(method, **args): return json.loads(admin("POST", "../jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [["x:" + method, args, "0"]]}))["methodResponses"][0][1]
def to_shares(a, box, who, want=None): # by the server, as another program would do it
    id = next(b["id"] for b in ana.ask("Mailbox/get", ids=ana.ask("Mailbox/query", filter={"name": box})["ids"])["list"] if b["name"] == box)
    return ana.ask("Mailbox/set", update={id: {"shareWith": {who.id: {r: True for r in want}} if want else {}}})

def deleted(who):
    try: admin("DELETE", f"principal/{who}")
    except Exception: pass

@test("share")
def second_address():
    """A second address of somebody: who that is, is shown first, and nothing happens before it is confirmed"""
    alias("beka", "bookings"); ana.ask("Mailbox/set", create={"p": {"name": "Choir"}}); a = app[0] = start("one", "ana"); becomes(lambda: "Choir" in names(a), "hers is here", 15)
    dialog(a, "Choir"); becomes(lambda: has(a, "Nobody but you."), "nobody sees it")
    a.do("type bookings@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Is this who you mean?"), "it asks", 8); a.shot("on-alias")
    a.do('tells "Is this who you mean?" For the address bookings@example.org your mail server names Beka Test (beka@example.org). Beka Test (beka@example.org) will see every letter in this mailbox, also those that come later, but cannot change anything.')
    check(rights("Choir") == {}, "nothing has happened yet"); a.do('click "Cancel" button', "wait 600"); check(rights("Choir") == {} and has(a, "Nobody but you."), "nor after Cancel")
    a.do('click "Share" button'); becomes(lambda: has(a, "Is this who you mean?"), "asked again", 8); a.do('click "Share" button')
    same(lambda: rights("Choir"), {"beka": READ}, "confirmed, it is shared with beka and nobody else"); becomes(lambda: has(a, "Beka Test, beka@example.org"), "who stands in the list by his own address"); a.shot("on-alias-one")
    a.do('click "Who should see it" text', "key ctrl+a", "type nobody@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Your mail server names nobody with the address nobody@example.org"), "an address of nobody is not taken for one", 8); check(rights("Choir") == {"beka": READ}, "and nothing is changed")
    a.do('click "Stop sharing with Beka Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "taken back"); a.do("wait 400", 'click "Done"')

@test("share")
def while_it_waits():
    """The answer belongs to what was sent: while it is on its way nothing can be written over it (validation 3)"""
    a = app[0]; dialog(a, "Choir"); a.do("wait 400", "type bookings@example.org", "wait 100"); pid = int(open(DIR + "/server/pid").read())
    os.kill(pid, signal.SIGSTOP)
    try:
        a.do('click "Share" button', "wait 300"); a.shot("on-waits")
        a.tell('click "Who should see it"'); a.do("key ctrl+a", "type dato@example.org", "wait 200"); a.tell('click "What they may do"'); a.do("wait 200"); check(not has(a, "Can read, change and share"), "what they may do cannot be changed now")
        check(has(a, "Who should see it", "label") and not has(a, "Who should see it", "text"), "nor whom")
    finally: os.kill(pid, signal.SIGCONT)
    becomes(lambda: has(a, "Is this who you mean?"), "it asks", 15); a.do('tells "Is this who you mean?" For the address bookings@example.org your mail server names Beka Test (beka@example.org). Beka Test (beka@example.org) will see every letter in this mailbox, also those that come later, but cannot change anything.')
    a.shot("on-waited"); a.do('click "Share" button'); same(lambda: rights("Choir"), {"beka": READ}, "and what was asked is what is done")
    a.do("wait 500", 'click "Stop sharing with Beka Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "taken back"); a.do("wait 400", 'click "Done"')

there = lambda a: int(a.tell("count")[1].split()[0]) > 0

@test("share")
def closed_at_once():
    """Done is clicked while the change is on its way, and the dialog opened again: in the end the list says what there is, and until then it does not say that it is nobody"""
    a = app[0]; pid = int(open(DIR + "/server/pid").read())
    for who in (beka, dato, beka):
        to_shares(None, "Choir", beka); to_shares(None, "Choir", dato); dialog(a, "Choir"); becomes(lambda: has(a, "Nobody but you."), "nobody yet", 8)
        name = {"beka": "Beka Test", "dato": "Dato Test"}[who.user]; a.do(f"type {who.user}@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Is this who you mean?"), "asked", 8)
        os.kill(pid, signal.SIGSTOP)
        try: a.do('click "Share" button', "wait 200", 'click "Done"', "wait 300", 'rclick "Choir" treeitem', "wait 200", 'click "Share" menuitem', "wait 500"); check(not has(a, "Nobody but you."), "not said while it is on its way")
        finally: os.kill(pid, signal.SIGCONT)
        becomes(lambda: has(a, f"{name}, {who.user}@example.org"), "who got it stands there", 15); same(lambda: rights("Choir"), {who.user: READ}, "and has it"); check(not has(a, "Nobody but you."), "nobody is not said")
        a.do(f'click "Stop sharing with {name}" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "taken back"); a.do("wait 400", 'click "Done"')

@test("share")
def while_away():
    """What was shared before one came is no news; what happens while the program is closed is said at the next start, and many things are counted"""
    for n in ("Alto", "Bass", "Cello"): ana.ask("Mailbox/set", create={"p": {"name": n}})
    to_shares(None, "Alto", beka, READ); deliver("beka", "Here already"); b = app[1] = start("two", "beka"); becomes(lambda: "Alto" in names(b), "what was shared before is here", 20)
    becomes(lambda: there(b), "with a letter: App() waits 5 s for one, and as long as that the first word stands there and is not looked for", 20)
    time.sleep(2); check(not has(b, "ana shares"), "and is no news")
    b.quit(); to_shares(None, "Alto", beka); to_shares(None, "Bass", beka, READ); b = app[1] = App("two", size="1400x960")
    seen = set() # each word stands for some seconds only
    def words():
        ok, w = b.tell("sees ana no longer shares “Alto” with you.|ana shares the mailbox “Bass” with you.")
        if not seen and ok: b.shot("on-away-one")
        for x in ("ana no longer shares “Alto” with you.", "ana shares the mailbox “Bass” with you."):
            if ok and has(b, x): seen.add(x)
        return len(seen) > 1
    becomes(words, "what came is said, and what went", 25); check("ana shares the mailbox “Bass” with you." in seen, "Bass came", seen); becomes(lambda: "Bass" in names(b) and "Alto" not in names(b), "and it is as it is now", 10); b.shot("on-away")
    b.do("wait 1000"); time.sleep(6)
    for n in ("Alto", "Cello", "Choir"): to_shares(None, n, beka, READ)
    becomes(lambda: {"Alto", "Cello", "Choir"} <= set(names(b)), "three at once are here", 20)
    b.shot("on-three"); check(has(b, "ana shares 3 things with you.") or any(has(b, f"ana shares the mailbox “{n}” with you.") for n in ("Alto", "Cello", "Choir")), "said, one by one or as three"); check(not has(b, "ana shares the mailbox “Bass” with you."), "and Bass not again")
    # Shared and taken back at once: nothing is said to be shared that is not
    to_shares(None, "Cello", beka); becomes(lambda: "Cello" not in names(b), "taken back", 15); time.sleep(12)
    to_shares(None, "Cello", beka, READ); to_shares(None, "Cello", beka); time.sleep(5); check("Cello" not in names(b), "shared and taken back at once: it is not here"); check(has(b, "ana no longer shares “Cello” with you.") or not has(b, "ana shares the mailbox “Cello” with you."), "and the last word is the true one")
    # Killed before anybody could see it: it is said at the next start, with its name, and once (validation 5)
    for unseen in (True, False):
        ana.ask("Mailbox/set", create={"p": {"name": f"Drum {unseen}"}}); time.sleep(1); to_shares(None, f"Drum {unseen}", beka, READ)
        becomes(lambda: b.tell(f"sees ana shares the mailbox “Drum {unseen}” with you.")[0], "that it came has been seen", 60); time.sleep(3) # else both cancel out: of what came and went unseen there is nothing to say
        os.kill(b.p.pid, signal.SIGSTOP); time.sleep(.2); to_shares(None, f"Drum {unseen}", beka); os.kill(b.p.pid, signal.SIGCONT)
        gone = lambda w: w.tell(f"sees ana no longer shares “Drum {unseen}” with you.")[0]
        if unseen: time.sleep(.12); b.kill()
        else: becomes(lambda: gone(b), "seen", 10); becomes(lambda: not has(b, "ana no longer shares"), "and it has stood there for its time", 12); time.sleep(2); b.kill()  # before that it is not told, and comes again
        b = app[1] = App("two", size="1400x960")
        if unseen: becomes(lambda: gone(b), "killed before it was seen: said by the next run, and by its name", 10); time.sleep(8)
        else: check(not until(lambda: has(b, "ana no longer shares"), 15), "seen, and killed then: not said again, in all the time in which it could be")
    # A calendar, and one of which only the busy times are seen
    cal = ana.ask("Calendar/get", ids=None)["list"][0]; busy = {"mayReadFreeBusy": True}
    ana.ask("Calendar/set", update={cal["id"]: {"shareWith": {beka.id: busy}}}); time.sleep(4); check(not has(b, "ana shares the calendar"), "busy times are not a calendar to be seen")
    ana.ask("Calendar/set", update={cal["id"]: {"shareWith": {beka.id: {**busy, "mayReadItems": True}}}}); becomes(lambda: has(b, f"ana shares the calendar “{cal['name']}” with you."), "a calendar is said", 12); b.shot("on-calendar"); check(not any(c["shared"] for c in b.json("calendar")["calendars"]), "none of his bears the sign")
    ana.ask("Calendar/set", update={cal["id"]: {"shareWith": {}}}); becomes(lambda: has(b, f"ana no longer shares “{cal['name']}” with you."), "and taken back", 12)
    for n in ("Alto", "Bass", "Choir"): to_shares(None, n, beka)
    becomes(lambda: not {"Alto", "Bass", "Choir"} & set(names(b)), "all gone", 20); b.shot("on-all-gone")

@test("share")
def share_on():
    """beka may share on what is ana's: not more than he has himself, not with her, and he stands there as one of those who see it"""
    b = app[1]; some = (WRITE | {"mayRename", "mayShare", "mayCreateChild", "maySubmit"} | ({"maySetMetadata"} if not V0 else set()))
    to_shares(None, "Choir", beka, ALL); becomes(lambda: "Choir" in names(b), "it is here", 15); time.sleep(1)
    b.do("wait 300"); dialog(b, "Choir"); becomes(lambda: has(b, "You, beka@example.org"), "he stands there himself"); b.shot("on-his-empty"); b.do('tells "You, beka@example.org" You can read, change and share'); check(has(b, "It belongs to ana. You can share it with people whose mail is on the same server."), "it is said whose it is")
    check(not b.tell('expect "What You may do"')[0] and not b.tell('expect "Stop sharing with You"')[0], "his own rights he does not change")
    b.do("type dato@example.org", "wait 100", 'expect "dato@example.org will see every letter in this mailbox, also those that come later, but cannot change anything. The mailboxes inside it are not shared with it. It belongs to ana."'); b.shot("on-his")
    b.do(*GIVE); same(lambda: rights("Choir"), {"beka": ALL, "dato": READ}, "dato may read, and beka has what he had"); b.do("wait 500"); b.shot("on-his-two")
    for who, why in (("ana@example.org", "It belongs to them already."), ("beka@example.org", "This is your own address.")):
        b.do('click "Who should see it" text', "key ctrl+a", f"type {who}", "wait 100", 'click "Share" button'); becomes(lambda: has(b, why), f"{who}: {why}", 8)
    check(rights("Choir") == {"beka": ALL, "dato": READ}, "nothing is changed", rights("Choir"))
    b.do('click "What Dato Test may do"', "wait 200"); check(has(b, "Can read, change and share"), "who may do everything can give everything"); b.do("key esc", "wait 200", 'click "Stop sharing with Dato Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {"beka": ALL}, "and takes it back"); b.do("wait 400", 'click "Done"', "wait 200")
    # With fewer rights
    to_shares(None, "Choir", beka, some); time.sleep(2); dialog(b, "Choir"); becomes(lambda: has(b, "You, beka@example.org"), "open again"); b.do("wait 300", 'click "What they may do"', "wait 200"); b.shot("on-his-fewer")
    check(has(b, "Can read and change") and not has(b, "Can read, change and share"), "what he has not got he cannot give"); b.do("key esc", "wait 200", 'click "Done"', "wait 200")
    # The server may say no all the same: mayShare alone is not enough for it
    to_shares(None, "Choir", beka, READ | {"mayShare"}); time.sleep(2); dialog(b, "Choir"); becomes(lambda: has(b, "You, beka@example.org"), "and again"); b.do("type dato@example.org", "wait 100", *GIVE, "wait 1500"); b.shot("on-his-no")
    check(rights("Choir") == {"beka": READ | {"mayShare"}}, "refused, nothing is changed", rights("Choir")); check(has(b, "The server does not allow this") or has(b, "The server refused this") or has(b, "You are not allowed"), "and it is said"); b.do('click "Done"', "wait 200")
    to_shares(None, "Choir", beka, READ); time.sleep(2.5); b.do('rclick "Choir" treeitem', "wait 200"); check(not has(b, "Share", "menuitem"), "without mayShare it is not offered"); b.do("key esc")
    # His contacts menu: hers beside his own, by name
    book = ana.ask("AddressBook/get", ids=None)["list"][0]["id"]; may = {"mayRead": True, "mayWrite": True, "mayShare": True}
    ana.ask("AddressBook/set", update={book: {"shareWith": {beka.id: may}}}); time.sleep(3); b.do("cmd go-contacts", "wait 400"); check(not b.tell('tells "Contacts" Shared with others')[0], "his own are not shared: no sign"); b.do( 'click "Import, export, duplicates"', "wait 200", 'click "Share" menuitem', "wait 300"); b.shot("on-books"); b.do('click "Contacts (ana)" menuitem', "wait 800", 'expect "You, beka@example.org"')
    b.do("type dato@example.org", "wait 100", *GIVE); same(lambda: rights(kind="AddressBook"), {"beka": set(may), "dato": {"mayRead"}}, "her contacts, shared on"); b.do("wait 400", 'click "Done"')
    ana.ask("AddressBook/set", update={book: {"shareWith": {}}}); to_shares(None, "Choir", beka); b.quit(); app[1] = None

@test("share")
def in_georgian():
    """The new questions and news in the other language, in the light, narrow and large: that nothing is cut is in the pictures"""
    to_shares(None, "Choir", beka, ALL); b = App("two", size="1400x960"); becomes(lambda: "Choir" in names(b), "it is here", 20); b.quit()
    for home in ("one", "two"):
        with open(f"{DIR}/{home}/config/fosta/settings", "a") as f: f.write("language = ka\n")
    app[0].quit(); a, b = App("one", size="1400x960"), App("two", size="1400x960"); becomes(lambda: "Choir" in names(a) and "Choir" in names(b), "both are here", 20); time.sleep(3)
    b.do('rclick "Choir" treeitem', "wait 200", 'click "გაზიარება" menuitem', "wait 900", "type dato@example.org", "wait 200"); b.shot("on-ka-his"); b.do("size 420 800 1", "wait 300"); b.shot("on-ka-his-narrow"); b.do("theme light", "size 1400 960 1.5", "wait 300"); b.shot("on-ka-his-150"); b.do("size 420 800 1", "key esc", "wait 400")
    to_shares(None, "Bass", beka, READ); becomes(lambda: "Bass" in names(b), "news", 15); becomes(lambda: b.tell('expect "ana გიზიარებთ საქაღალდეს: „Bass“."')[0], "said in Georgian", 5); b.shot("on-ka-news")
    a.do('rclick "Choir" treeitem', "wait 200", 'click "გაზიარება" menuitem', "wait 900", "type bookings@example.org", "wait 100", 'click "გაზიარება" button'); becomes(lambda: has(a, "ამ ადამიანს გულისხმობთ?"), "the question", 8); a.do("wait 300"); a.shot("on-ka-alias"); a.do("size 420 800 1", "wait 300"); a.shot("on-ka-alias-narrow"); a.do("theme light", "size 1400 960 1.5", "wait 300"); a.shot("on-ka-alias-150")
    a.do("key esc", "wait 300", "key esc"); a.quit(); b.quit()
    for n in ("Bass", "Choir"): to_shares(None, n, beka)
    for home in ("one", "two"):
        p = f"{DIR}/{home}/config/fosta/settings"; s = open(p).read()
        with open(p, "w") as f: f.write("".join(l + "\n" for l in s.splitlines() if not l.startswith(("language", "theme"))))
    app[0] = App("one", size="1400x960"); becomes(lambda: "Choir" in names(app[0]), "and back", 20)

@test("share")
def many():
    """More mailboxes than half of what the server gives at once, and then more than all of it: the sign is there after another start, and after a change by another program"""
    a = app[0]; a.quit()
    if V0: admin("POST", "settings", [{"type": "insert", "prefix": None, "values": [["object-quota.mailbox", "2000"]], "assert_empty": False}]); server("stop"); server("start"); time.sleep(1) # 250 are the usual limit of both
    else: me = next(x for x in stalwart1("Account/get", ids=None)["list"] if x["name"] == "ana"); stalwart1("Account/set", update={me["id"]: {"quotas": {**me["quotas"], "maxMailboxes": 2000}}})
    for at in range(0, 270, 90): ana.ask("Mailbox/set", create={f"m{i}": {"name": f"Many {i:03}"} for i in range(at, at + 90)})
    to_shares(None, "Many 123", beka, READ); a = app[0] = App("one", size="1400x960"); becomes(lambda: sign(a, "Many 123"), "270 mailboxes: the sign is there", 40); check(sum(b["shared"] for b in a.model("none")["boxes"]) == 1, "on that one only")
    a.quit(); a = app[0] = App("one", size="1400x960"); time.sleep(.5); check(sign(a, "Many 123"), "after another start at once"); time.sleep(5); check(sign(a, "Many 123"), "and it stays")
    deliver("ana", "Into it"); until(lambda: ana.email("Into it")); ana.ask("Email/set", update={ana.email("Into it")["id"]: {"mailboxIds": {ana.box("Many 123")["id"]: True}}}); ana.ask("Mailbox/set", update={ana.box("Many 123")["id"]: {"sortOrder": 7}}); becomes(lambda: a.email("Into it"), "a letter comes into it", 20); time.sleep(2); check(sign(a, "Many 123"), "changed by another program it keeps the sign")
    a.quit(); a = app[0] = App("one", size="1400x960"); time.sleep(.5); check(sign(a, "Many 123"), "also after the next start"); time.sleep(3)
    to_shares(None, "Many 200", beka, READ); becomes(lambda: sign(a, "Many 200"), "shared by another program: the sign comes", 20); to_shares(None, "Many 123", beka); becomes(lambda: sign(a, "Many 123") is False, "and goes", 20)
    for at in range(270, 540, 90): ana.ask("Mailbox/set", create={f"m{i}": {"name": f"Many {i:03}"} for i in range(at, at + 90)})
    to_shares(None, "Many 500", beka, READ); becomes(lambda: sign(a, "Many 500") and sign(a, "Many 200"), "540 mailboxes, more than it gives at once", 60); check(len([n for n in names(a) if n.startswith("Many")]) == 540, "all of them are here", len(names(a))); a.quit(); a = app[0] = App("one", size="1400x960"); time.sleep(6); check(sign(a, "Many 500") and sign(a, "Many 200") and sum(b["shared"] for b in a.model("none")["boxes"]) == 2, "after another start, too")
    # Somebody who signs in with so many: 0.15 gives the first 500 as if they were all
    f = start("fresh", "ana"); becomes(lambda: len([n for n in names(f) if n.startswith("Many")]) == 540, "at the first sign-in, too, all of them come", 30) or note(str(len(names(f)))); f.quit()
    ids = [i for at in (0, 300) for i in ana.ask("Mailbox/query", filter={"name": "Many"}, position=at, limit=300)["ids"]]
    for at in range(0, len(ids), 90): ana.ask("Mailbox/set", destroy=ids[at:at + 90], onDestroyRemoveEmails=True)

@test("share")
def not_looked_up_but_known():
    """Where nobody may be looked up: who shares something with us is known to us by the server itself"""
    cal = dato.ask("Calendar/get", ids=None)["list"][0]["id"]; dato.ask("Calendar/set", update={cal: {"shareWith": {ana.id: {"mayReadItems": True}}}}); allow("false")
    a = app[0]; a.quit(); a = app[0] = App("one", size="1400x960"); becomes(lambda: "Choir" in names(a), "ana is back", 15); time.sleep(3)
    dialog(a, "Choir"); a.do("wait 500", "type dato@example.org", "wait 100", 'click "Share" button'); 
    if not V0: becomes(lambda: has(a, "Is this who you mean?"), "the server names him: shown all the same", 8); check(rights("Choir") == {}, "nothing before that"); a.do('tells "Is this who you mean?" Dato Test (dato@example.org) will see every letter', 'click "Share" button')
    if V0: becomes(lambda: has(a, "Is this who you mean?"), "known from a note only: it asks, and names both (validation 2)", 8); check(rights("Choir") == {}, "nothing before that"); a.shot("on-once"); a.do('tells "Is this who you mean?" Your mail server does not say whose address dato@example.org is now. It was that of Dato Test (dato@example.org), who shares something with you.', 'click "Share" button')
    same(lambda: rights("Choir"), {"dato": READ}, "who shares a calendar with her is found")
    becomes(lambda: has(a, "Dato Test, dato@example.org"), "and stands there by name and address"); a.shot("on-known")
    a.do('click "Who should see it" text', "key ctrl+a", "type beka@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Your mail server does not let people look each other up, and it names nobody with the address beka@example.org among those who share something with you."), "who does not is not, and that is said", 8); a.shot("on-unknown")
    check(rights("Choir") == {"dato": READ}, "and gets nothing"); a.do('click "Stop sharing with Dato Test" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "taken back"); a.do("wait 300", 'click "Done"')
    # His address goes to somebody else, and he gets another one: what he once had is not his
    if V0:
        admin("PATCH", "principal/dato", [{"action": "set", "field": "emails", "value": ["dd@example.org"]}]); admin("PATCH", "principal/big", [{"action": "addItem", "field": "emails", "value": "dato@example.org"}])
    else:
        who = {x["name"]: x["id"] for x in stalwart1("Account/get", ids=None)["list"]}; stalwart1("Account/set", update={who["dato"]: {"name": "dd"}}); stalwart1("Account/set", update={who["big"]: {"name": "dato"}})
    time.sleep(1); dialog(a, "Choir"); a.do("wait 500", "type dato@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Your mail server does not let people look each other up"), "an address that went to somebody else does not lead to the one who had it", 8); check(rights("Choir") == {}, "and nobody gets anything", rights("Choir")); a.do('click "Done"')
    if V0: admin("PATCH", "principal/big", [{"action": "set", "field": "emails", "value": ["big@example.org"]}]); admin("PATCH", "principal/dato", [{"action": "set", "field": "emails", "value": ["dato@example.org"]}])
    else: stalwart1("Account/set", update={who["big"]: {"name": "big"}}); stalwart1("Account/set", update={who["dato"]: {"name": "dato"}})
    allow("true")

@test("share")
def two_of_mine():
    """Two accounts in one program, and somebody shares the same with both: each is said, with whose it is (validation 6)"""
    b = App("both", size="1400x960"); b.do('expect "Welcome to Fosta"'); sign_in(b, "beka"); agree(b); becomes(lambda: has(b, "Open the inbox"), "beka is in", 20); b.do("wait 300", 'click "Open the inbox"', "wait 300", "cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400")
    sign_in(b, "dato"); becomes(lambda: has(b, "Open the inbox"), "dato is in", 20); b.do("wait 300", 'click "Open the inbox"', "wait 300"); b.tell("key esc"); time.sleep(3)
    it = ana.ask("AddressBook/get", ids=None)["list"][0]; book = it["id"]; ana.ask("AddressBook/set", update={book: {"shareWith": {beka.id: {"mayRead": True}, dato.id: {"mayRead": True}}}})
    seen = set()
    def both():
        for w in (f"Beka Test: ana shares the contacts “{it['name']}” with you.", f"Dato Test: ana shares the contacts “{it['name']}” with you."):
            if b.tell(f"sees {w}")[0]: seen.add(w)
        if len(seen) == 2: b.shot("on-both")
        return len(seen) == 2
    becomes(both, "both are said", 15); note(str(seen)); ana.ask("AddressBook/set", update={book: {"shareWith": {}}}); time.sleep(3); b.quit()

@test("share")
def four_at_once():
    """What three people did while the program was closed: each word is shown for as long as it takes to read it, none pushes another one out"""
    for s in (ana, beka, dato): s.ask("Mailbox/set", create={"p": {"name": f"By {s.user}"}, "q": {"name": f"Old {s.user}"}})
    big = Server("big"); set_ = lambda s, name, on: s.ask("Mailbox/set", update={s.box(name)["id"]: {"shareWith": {big.id: {"mayReadItems": True}} if on else {}}})
    set_(ana, "Old ana", True); deliver("big", "Here already"); b = start("four", "big"); becomes(lambda: "Old ana" in names(b) and there(b), "one is here, and a letter (see while_away)", 20); time.sleep(3); b.quit()
    set_(ana, "Old ana", False); set_(ana, "By ana", True); set_(beka, "By beka", True); set_(dato, "By dato", True)
    b = App("four", size="1400x960"); want = {"ana no longer shares “Old ana” with you.", "ana shares the mailbox “By ana” with you.", "beka shares the mailbox “By beka” with you.", "dato shares the mailbox “By dato” with you."}; seen = set()
    def all_four():
        ok, w = b.tell("sees " + "|".join(want - seen))
        if ok: seen.add(w)
        return seen == want
    becomes(all_four, "all four are shown", 60); note(str(want - seen)); b.shot("on-four"); b.quit()
    for s in (ana, beka, dato): set_(s, f"By {s.user}", False)

@test("share")
def two_that_read_the_same():
    """Two address books of one person, and two mailboxes of one name: each is a notice of its own, and each is shown (third round, 7)"""
    books = [ana.ask("AddressBook/set", create={"p": {"name": n}})["created"]["p"]["id"] for n in ("Singers", "Players")]
    up = ana.ask("Mailbox/set", create={"p": {"name": "Above"}})["created"]["p"]["id"]
    twins = [ana.ask("Mailbox/set", create={"p": {"name": "Alike", "parentId": x}})["created"]["p"]["id"] for x in (None, up)]
    big = Server("big"); b = app[1] = App("four", size="1400x960"); time.sleep(3); starts = []; now = {}
    def watch(seconds, want): # how often each word comes up: it stands for 5 s, and then there is a gap
        end = time.time() + seconds
        while time.time() < end and len(starts) < want:
            for w in words:
                is_ = has(b, w)
                if is_ and not now.get(w): starts.append(w)
                now[w] = is_
            time.sleep(.1)
    words = ["ana shares the contacts “Singers” with you.", "ana shares the contacts “Players” with you."]
    calm = [time.time()]
    def quiet(): # what the test before has taken back is said first, one after the other
        if any(has(b, f"{who} {what}") for who in ("ana", "beka", "dato") for what in ("shares", "no longer shares")): calm[0] = time.time() # a name is found by how it begins
        return time.time() - calm[0] > 2.5
    becomes(quiet, "what was before has been said", 40)
    ana.ask("AddressBook/set", update={x: {"shareWith": {big.id: {"mayRead": True}}} for x in books}); watch(25, 2); check(sorted(starts) == sorted(words), "both address books are said, by name", starts); b.shot("on-two-books")
    for come in (True, False):
        starts.clear(); now.clear(); both = f"ana {'shares' if come else 'no longer shares'} 2 things with you."; words[:] = ["ana shares the mailbox “Alike” with you." if come else "ana no longer shares “Alike” with you.", both]; time.sleep(7)
        ana.ask("Mailbox/set", update={x: {"shareWith": {big.id: {"mayReadItems": True}} if come else {}} for x in twins}); watch(12, 2); check(starts == [both] or len(starts) == 2, "two of one name: that they are two is said", starts)
    ana.ask("AddressBook/set", update={x: {"shareWith": {}} for x in books}); time.sleep(2); b.quit()
    ana.ask("AddressBook/set", destroy=books, onDestroyRemoveContents=True); ana.ask("Mailbox/set", destroy=[*twins[::-1], up], onDestroyRemoveEmails=True)

@test("share")
def name_of_digits():
    """Stalwart writes its names with 2 to 9 too, and some are digits only. 0.15 does not take these where one person is changed alone: then nothing is done, and it is said"""
    who = None
    for i in range(34):
        if V0: admin("POST", "principal", {"type": "individual", "name": f"p{i}", "description": f"P {i}", "quota": 0, "secrets": ["x-secret"], "emails": [f"p{i}@example.org"], "urls": [], "memberOf": [], "roles": ["user"], "lists": [], "members": [], "enabledPermissions": [], "disabledPermissions": [], "externalMembers": []})
        else: stalwart1("Account/set", create={"x": {"@type": "User", "name": f"p{i}", "domainId": stalwart1("Domain/get", ids=None)["list"][0]["id"], "description": f"P {i}", "credentials": {"0": {"@type": "Password", "secret": f"p{i}-secret"}}}})
        ids = ana.ask("Principal/query", filter={"email": f"p{i}@example.org"})["ids"]
        if len(ids) == 1 and ids[0].isdigit(): who = (i, ids[0]); break
    check(who, "there is somebody with such a name", who); a = app[0]; dialog(a, "Choir"); a.do("wait 400", f"type p{who[0]}@example.org", "wait 100", *GIVE)
    if V0: becomes(lambda: has(a, "Your mail server does not take this change for this one person, so nothing was changed."), "it is said", 8); check(rights("Choir") == {}, "and nobody gets anything", rights("Choir")); a.shot("on-digits")
    else: same(lambda: rights("Choir"), {who[1]: READ}, "1.x takes it"); a.do("wait 500", f'click "Stop sharing" button', "wait 300", 'click "Stop sharing" button'); same(lambda: rights("Choir"), {}, "and takes it back"); a.do("wait 300")
    a.do('click "Done"')

@test("share")
def not_known_any_more():
    """It is done there, and the line breaks before the program has read what there is now: who stood in the list before may do more by now, so he does not stand there as if nothing had been, and nothing can be clicked about him"""
    import other_account # what stands before a server
    front = other_account.Front(URL); ana.ask("Mailbox/set", create={"p": {"name": "Brass"}}); to_shares(None, "Brass", beka, READ)
    a = App("unsure", size="1400x960"); a.do('expect "Welcome to Fosta"'); other_account.by_hand(a, "ana", front); becomes(lambda: "Brass" in names(a), "hers is here", 15)
    dialog(a, "Brass"); becomes(lambda: has(a, "What Beka Test may do", "combobox"), "he stands there"); was = rights("Brass")
    def breaks(): front.never, front.times = "Mailbox/get", 1000
    front.on = ("Mailbox/set", breaks)
    a.do('click "What Beka Test may do"', "wait 200", 'click "Can read and change"', "wait 300", 'click "Change" button')
    becomes(lambda: has(a, "The change was sent to the server, but it is not known what became of it."), "it is said that it is not known", 40); check(rights("Brass") != was, "and he may do more by now", rights("Brass"))
    def nobody(when): check(has(a, "Who sees it now", "heading") and has(a, "Try again", "button") and not any(has(a, x) for x in ("Beka Test", "What Beka Test may do", "Stop sharing with Beka Test", "Nobody but you.")), f"{when}: the warning with its button, and nobody as if it were known")
    nobody("not known"); a.shot("on-unsure"); n = front.calls("Mailbox/get"); a.do('click "Try again" button'); becomes(lambda: front.calls("Mailbox/get") > n and has(a, "Try again", "button"), "asked again, and the line is still broken", 40); nobody("and still not")
    front.times = 0; time.sleep(1); a.tell('click "Try again" button'); becomes(lambda: has(a, "What Beka Test may do", "combobox"), "the line is there: he stands in the list again", 30) # the click before asked for it, and it may have come by itself already
    check(not has(a, "Try again") and a.tell('tells "What Beka Test may do" Can read and change')[0], "with what he may do now"); a.shot("on-unsure-over"); a.do('click "Done"'); a.quit()
@test("share")
def line_comes_back():
    """There is no connection while somebody looks who sees it, and the next try may be a minute away: Try again tries it now, and one click is enough"""
    import other_account
    front = other_account.Front(URL); a = app[1] = App("away", size="1400x960"); a.do('expect "Welcome to Fosta"'); other_account.by_hand(a, "ana", front); becomes(lambda: "Choir" in names(a), "hers is here", 15)
    front.cut(); becomes(lambda: a.model("none")["accounts"][0]["state"] != 0, "the line is away", 30); dialog(a, "Choir"); becomes(lambda: has(a, "There is no connection to the server right now."), "it says so", 8)
    time.sleep(20); front.cut(False); a.do('click "Try again" button'); becomes(lambda: has(a, "Nobody but you."), "one click, and the list is there", 6); a.shot("on-line-back"); a.tell('click "Done"'); a.quit()
@test("share")
def alone():
    """The last one, for it deletes everybody else. Stalwart 0.15 answers with everybody it has when it finds nobody: when there is one person in all, that is not their second address"""
    if not V0: return note("1.x answers with nobody")
    for who in ("beka", "big", "dato", *(f"p{i}" for i in range(34))): deleted(who)
    time.sleep(1); got = ana.ask("Principal/query", filter={"email": "nobody@example.org"})["ids"]; note(f"it answers {got}")
    a = app[0]; dialog(a, "Choir"); a.do("wait 500", "type nobody@example.org", "wait 100", 'click "Share" button'); becomes(lambda: has(a, "Your mail server names nobody with the address nobody@example.org"), "nobody is nobody", 8); check(rights("Choir") == {}, "nothing is shared")
    a.do('click "Done"')
if __name__ == "__main__": main("second_address")
