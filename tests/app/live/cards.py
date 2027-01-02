"""Contacts beside other programs (730 to 740): a card full of what Fosta does not show, changed here and by another computer. After each step it
differs from the one before only where somebody changed it.   RUN=cards.py tests/app/withdraw.sh [part of a test's name ...]"""
import copy, sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start  # signs in

RICH = {"@type": "Card", "version": "1.0",
    "name": {"components": [{"kind": "given", "value": "Zaza"}, {"kind": "surname", "value": "Aaaberidze"}], "isOrdered": True, "full": "Zaza Aaaberidze"},
    "organizations": {"o1": {"name": "Post", "units": [{"name": "Letters"}]}, "o2": {"name": "Choir"}}, "nicknames": {"n1": {"name": "Zazu"}, "n2": {"name": "Zaz"}},
    "emails": {"e1": {"address": "zaza@x.example", "contexts": {"work": True}, "pref": 1}, "e2": {"address": "z@y.example", "label": "Boat"}},
    "phones": {"p1": {"number": "+995599123456", "features": {"mobile": True, "text": True}, "contexts": {"work": True}, "pref": 1}, "p2": {"number": "+995322112233", "features": {"voice": True}}},
    "addresses": {"a1": {"components": [{"kind": "name", "value": "Rustaveli Ave"}, {"kind": "number", "value": "12"}, {"kind": "locality", "value": "Tbilisi"}, {"kind": "country", "value": "Georgia"}], "countryCode": "GE", "contexts": {"private": True}}},
    "links": {"l1": {"uri": "mailto:list@x.example"}}, "onlineServices": {"s1": {"service": "XMPP", "uri": "xmpp:zaza@x.example"}}, "notes": {"n1": {"note": "first"}, "n2": {"note": "second"}}, "keywords": {"family": True},
    "anniversaries": {"k1": {"kind": "birth", "date": {"@type": "PartialDate", "year": 1990, "month": 5, "day": 24}}, "k2": {"kind": "wedding", "date": {"@type": "PartialDate", "year": 2015, "month": 6, "day": 7}}},
    "relatedTo": {"urn:uuid:99999999-2222-4333-8444-555555555555": {"relation": {"spouse": True}}}, "personalInfo": {"i1": {"kind": "hobby", "value": "kilns"}}}
OURS = ("id", "blobId", "updated", "created", "prodId")
def plain(x):  # without the names of the types, and without what is empty: servers write these as they like
    if isinstance(x, dict): return {k: v for k, v in ((k, plain(v)) for k, v in x.items() if k != "@type") if v not in ({}, None)}
    return [plain(y) for y in x] if isinstance(x, list) else x
def cards(name=None): return [c for c in ana.ask("ContactCard/get", ids=None)["list"] if name is None or c.get("name", {}).get("full") == name]
def card(name):
    c = cards(name); return plain({k: v for k, v in c[0].items() if k not in OURS}) if len(c) == 1 else None
def jid(name): return cards(name)[0]["id"]
def differs(a, b, path=""):
    if isinstance(a, dict) and isinstance(b, dict): return [d for k in sorted({*a, *b}) for d in differs(a.get(k), b.get(k), f"{path}/{k}")]
    return [] if a == b else [f"{path}: {a} -> {b}"]
def only(before, after, want, what):
    """Of all paths only those that match one of `want` differ, and each of them does"""
    d = differs(before, after or {})
    check(all(any(re.match(w, x) for w in want) for x in d) and all(any(re.match(w, x) for x in d) for w in want), what, d)
def make(name, **more):
    book = ana.ask("AddressBook/get", ids=None)["list"][0]["id"]
    c = {**copy.deepcopy(RICH), "uid": "urn:uuid:" + name.lower().replace(" ", "-"), "addressBookIds": {book: True}, **more}
    if "name" not in more: c["name"] = {"components": [{"kind": "given", "value": name.split()[0]}, {"kind": "surname", "value": name.split()[1]}], "isOrdered": True, "full": name}
    r = ana.ask("ContactCard/set", create={"x": c}); check(r.get("created"), "made", r)
    a = app[0]; a.do("cmd go-contacts", "wait 300"); becomes(lambda: a.tell(f'expect "{name}" listitem')[0], "it is here", 70); a.do(f'click "{name}" listitem', "wait 300")
    return card(name)
def went(fn, seconds=20): app[0].quiet(); until(fn, seconds); return True
def edit(*steps): app[0].do('click "Edit"', "wait 400", *steps, "wait 200", 'click "Save" button', "wait 400")

@test("730", "737", "738")
def only_what_was_changed():
    a = app[0]; was = first = make("Aaa Beside"); check(was, "the server has it")
    a.do('click "Add to favourites" button', "wait 300"); went(lambda: card("Aaa Beside") != was); now = card("Aaa Beside"); only(was, now, ["/keywords/favorite"], "the star"); was = now
    edit('click "Company" text', "key ctrl+a", "type Kiln"); went(lambda: card("Aaa Beside") != was); now = card("Aaa Beside"); only(was, now, ["/organizations/o1/name"], "the company"); was = now
    edit('click "Birthday" text', "key ctrl+a", "type 3 March 1991"); went(lambda: card("Aaa Beside") != was); now = card("Aaa Beside"); only(was, now, ["/anniversaries/k1/date"], "the birthday"); was = now
    edit('click "Add a field"', "wait 200", 'click "Phone" menuitem', "wait 200", "type 0322000002"); went(lambda: card("Aaa Beside") != was); now = card("Aaa Beside"); only(was, now, ["/phones/f"], "a number more"); was = now
    edit('click "Name" text', "key ctrl+a", "type Aaa Bbbeside"); went(lambda: card("Aaa Bbbeside")); now = card("Aaa Bbbeside"); only(was, now, ["/name/full", "/name/components"], "the name"); was = now
    check(now and now["name"]["components"][0]["value"] == "Aaa" and now["name"]["components"][1]["value"] == "Bbbeside", "and its parts", now)
    for i in range(5): a.do("key ctrl+z", "wait 300"); a.quiet()
    went(lambda: card("Aaa Beside") == first); check(card("Aaa Beside") == first, "five times Undo: as it was, to the last word", differs(first, card("Aaa Beside") or {}))

@test("732")
def undo_beside_another_computer():
    a = app[0]; was = make("Aab Undo"); edit('click "Company" text', "key ctrl+a", "type Kiln"); went(lambda: card("Aab Undo") != was)
    ana.ask("ContactCard/set", update={jid("Aab Undo"): {"phones/p9": {"number": "+995322000009"}, "notes/n1/note": "written on the phone"}}); then = card("Aab Undo")
    becomes(lambda: a.tell('expect "written on the phone"')[0], "seen here", 70); a.do("key ctrl+z", "wait 300"); went(lambda: card("Aab Undo") != then); only(then, card("Aab Undo"), ["/organizations/o1/name"], "only the company goes back")
    check(card("Aab Undo")["organizations"]["o1"]["name"] == "Post", "to what it was")

@test("739")
def a_phone_from_elsewhere():
    a = app[0]; was = make("Aac Open"); a.do('click "Edit"', "wait 400", 'click "Add a field"', "wait 200", 'click "Phone" menuitem', "wait 200", "type 0322000002", "wait 200")
    r = ana.ask("ContactCard/set", update={jid("Aac Open"): {"phones/p9": {"number": "+995322000009"}, "phones/p2": None}}); check(r.get("updated"), "the other computer", r); then = card("Aac Open")
    becomes(lambda: a.tell('expect "This contact was changed meanwhile. What you wrote stays."')[0], "it says so", 70); a.do("key ctrl+enter", "wait 400"); went(lambda: card("Aac Open") != then); now = card("Aac Open")
    only(then, now, ["/phones/f"], "one number more, and nothing else"); check(now and {"p1", "p9"} <= set(now["phones"]) and "p2" not in now["phones"], "theirs are there", now and now["phones"])

@test("736")
def deleted_and_back():
    a = app[0]; was = make("Aad Gone"); a.do("cmd delete", "wait 300"); went(lambda: not card("Aad Gone")); check(not cards("Aad Gone"), "gone")
    a.do("key ctrl+z", "wait 300"); went(lambda: card("Aad Gone")); check(card("Aad Gone") and not differs(was, card("Aad Gone")), "back, the same to the last word, with its uid", differs(was, card("Aad Gone") or {}))
    a.do("key ctrl+shift+z", "wait 300"); went(lambda: not card("Aad Gone")); check(not cards("Aad Gone"), "and gone again"); a.do("key ctrl+z", "wait 300"); went(lambda: card("Aad Gone")); check(card("Aad Gone"), "and back")

@test("730", "736", "740")
def merged_and_back():
    a = app[0]; one, two = make("Aae Merge"), make("Aae Merge", uid="urn:uuid:second", organizations={"q": {"name": "Bakery"}}, phones={"q": {"number": "+995322777777"}}, emails={"q": {"address": "second@y.example"}}, personalInfo={"q": {"kind": "expertise", "value": "bread"}}, notes={"q": {"note": "of the second"}}) and None
    becomes(lambda: len(cards("Aae Merge")) == 2, "two of them"); before = {c["uid"]: plain({k: v for k, v in c.items() if k not in OURS}) for c in cards("Aae Merge")}
    a.do('click "Import, export, duplicates"', "wait 200", 'click "Find duplicates"', "wait 600", 'click "Merge" button', "wait 400"); went(lambda: len(cards("Aae Merge")) == 1); now = card("Aae Merge"); a.do("key esc", "wait 200")
    check(now and {x["value"] for x in now["personalInfo"].values()} == {"kilns", "bread"} and "wedding" in str(now) and "second@y.example" in str(now) and "of the second" in str(now) and "Bakery" in str(now), "one, with everything of both", now)
    a.do("key ctrl+z", "wait 300"); went(lambda: len(cards("Aae Merge")) == 2); time.sleep(1); after = {c["uid"]: plain({k: v for k, v in c.items() if k not in OURS}) for c in cards("Aae Merge")}
    check(before == after, "Undo: both as they were", [differs(before.get(u, {}), after.get(u, {})) for u in {*before, *after}])

@test("731")
def a_family_from_a_file():
    a = app[0]; was = make("Aaf Known", emails={"e1": {"address": "family@f.example", "pref": 1}})
    with open(DIR + "/family.vcf", "w") as f: f.write("".join(f"BEGIN:VCARD\r\nVERSION:3.0\r\nFN:{n}\r\nEMAIL:family@f.example\r\nTEL:{t}\r\nEND:VCARD\r\n" for n, t in (("Aaf Known", "+995322555555"), ("Aag Brother", "+995322666666"))))
    a.do(f"drop 420 700 {DIR}/family.vcf"); went(lambda: card("Aag Brother") and card("Aaf Known") != was); only(was, card("Aaf Known"), ["/phones/f"], "who was known gains a number"); check(card("Aag Brother") and len(card("Aag Brother")["phones"]) == 1, "the brother is somebody else")

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or (t[0].__module__ == "__main__" and (not names or any(n in t[0].__name__ for n in names)))]
sys.exit(kit.run([]))
