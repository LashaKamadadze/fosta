"""Flags, labels, mailboxes: done in the program, seen on the server, taken back, done again."""
from kit import *
from world import *
import world

def view(s, subject):
    e = s.email(subject)
    if not e:
        return None
    return s.where(subject), sorted(k for k in e["keywords"])
def there_and_back(what, act, look, after, a=None):
    """act() changes what look() sees on the server into after; undo, redo, undo again."""
    a = a or app[0]
    a.quiet()
    before = look()
    act()
    if callable(after):
        done = becomes(lambda: (now := look()) is not None and after(now), f"{what}: the server has it", 8) # TMail does not find a letter for a moment after it was changed
        now = look()
    else:
        now = same(look, after, f"{what}: the server has it") and after or look()
    for step, want in (("undo", before), ("redo", now), ("undo", before)):
        a.do(f"cmd {step}")
        same(look, want, f"{what}: {step} arrives")
    a.quiet()
def pick(subject, who="Outside"):
    app[0].do("cmd go-inbox", "wait 80", f'click "{who}, {subject}"', "wait 200")
    until(lambda: (lambda k: k is None or "$seen" in k)(ana.keywords(subject)), 4)

@test("C02", "C03", "L13")
def flags():
    a = app[0]
    s = fresh("Flag me")
    pick(s)
    same(lambda: "$seen" in ana.keywords(s), True, "opening it marks it read on the server")
    check(a.model()["last"] == "", "which is nothing to undo", a.model()["last"])
    there_and_back("star", lambda: a.do("cmd star"), lambda: view(ana, s), (["inbox"], ["$flagged", "$seen"]))
    there_and_back("pin", lambda: a.do("cmd pin"), lambda: view(ana, s), lambda v: v[0] == ["inbox"] and len(v[1]) == 2)
    a.do("cmd pin")
    note("pinned is the keyword " + ", ".join(set(until(lambda: len(ana.keywords(s)) == 2 and ana.keywords(s)) or []) - {"$seen"}))
    a.do("cmd undo")
    there_and_back("unread", lambda: a.do("cmd unread"), lambda: view(ana, s), (["inbox"], []))
    # From the other side: another program changes them
    ana.ask("Email/set", update={ana.email(s)["id"]: {"keywords/$flagged": True, "keywords/$seen": None}})
    same(lambda: sorted(a.email(s)["flags"]), ["star"], "what another program does to flags shows here")

@test("L10", "C03")
def labels():
    a = app[0]
    s = fresh("Label me")
    a.do('do label-new "Holiday plans"')
    a.do('do label-new "სამსახური"')
    for name in ("Holiday plans", "სამსახური"):
        kw = next(l["keyword"] for l in a.model()["labels"] if l["name"] == name)
        check(re.fullmatch(r"[!-~]+", kw) and not set(kw) & set('(){]%*"\\'), f"{name} is a keyword that servers take", kw)
        there_and_back(f"label {name}", lambda: a.do(f'do label "{s}" {name}'), lambda: view(ana, s), (["inbox"], [kw]))
    ana.ask("Email/set", update={ana.email(s)["id"]: {"keywords/from-elsewhere": True}})
    same(lambda: a.email(s)["labels"], ["From elsewhere"], "a keyword from another program becomes a label")
    a.do('do label-delete "From elsewhere"')
    same(lambda: ana.keywords(s), set(), "deleting a label takes it off the letters")
    a.do("cmd undo")
    same(lambda: ana.keywords(s), {"from-elsewhere"}, "and undo puts it back")

@test("C01", "C03")
def moving():
    a = app[0]
    a.do('do box-new "ana@example.org::Work"')
    becomes(lambda: ana.box("Work"), "a new mailbox is on the server")
    s = fresh("Move me")
    pick(s)
    until(lambda: "$seen" in ana.keywords(s))
    look = lambda: ana.where(s)
    there_and_back("archive", lambda: a.do("cmd archive"), look, ["archive"])
    pick(s)
    there_and_back("move", lambda: a.do("cmd move", "wait 150", "type Work", "wait 100", "key enter"), look, ["Work"])
    there_and_back("copy", lambda: a.do(f'do copy "{s}" ana@example.org/Work'), look, ["Work", "inbox"])
    pick(s)
    there_and_back("trash", lambda: a.do("cmd delete"), look, ["trash"])
    pick(s)
    there_and_back("spam", lambda: a.do("cmd spam"), lambda: view(ana, s), lambda v: v[0] == ["junk"] and "$junk" in v[1])
    check(ana.where(s) == ["inbox"], "after all that it lies where it lay")
    # Whole conversations
    first = deliver("ana", "Talk")
    deliver("ana", "Re: Talk", headers={"In-Reply-To": f"<{first}>", "References": f"<{first}>"})
    becomes(lambda: a.email("Re: Talk"), "an answer arrives")
    check(a.email("Talk")["thread"] == a.email("Re: Talk")["thread"], "and joins its conversation")
    pick("Talk")
    there_and_back("archive a conversation", lambda: a.do("cmd archive"), lambda: (ana.where("Talk"), ana.where("Re: Talk")), (["archive"], ["archive"]))
    counts_agree()

@test("C01", "C08")
def for_good():
    a = app[0]
    s = fresh("Destroy me")
    a.do(f'do trash "{s}"')
    same(lambda: ana.where(s), ["trash"], "first to the trash")
    a.do(f'do trash "{s}"')
    check(a.email(s) is None, "deleted for good, it is out of sight at once")
    time.sleep(1)
    check(ana.where(s) == ["trash"], "but not yet on the server")
    a.do("cmd undo")
    check(a.email(s)["where"] == ["trash"], "so undo works")
    a.do("cmd redo")
    becomes(lambda: ana.email(s) is None, "after twelve seconds it is gone there, too", 16)
    fresh("Empty one"); fresh("Empty two")
    a.do('do trash "Empty one"', 'do trash "Empty two"')
    until(lambda: ana.where("Empty two") == ["trash"])
    a.do('do box-empty "ana@example.org/' + ana.box(role="trash")["name"] + '"')
    becomes(lambda: not ana.emails(box=ana.box(role="trash")["id"]), "emptying the trash empties it on the server", 16)

@test("C01", "C08")
def copies_stay():
    """A letter in two mailboxes: taken out of one, or destroyed there, it stays in the other (314)"""
    a = app[0]
    for name in ("Kept", "Also"):
        if not ana.box(name):
            a.do(f'do box-new "ana@example.org::{name}"')
            becomes(lambda: ana.box(name), f"the mailbox {name} is on the server")
    trash = ana.box(role="trash")["name"]
    open_in = lambda box, subject: a.do(f'click "{box}" treeitem', "wait 200", f'click "Outside, {subject}"', "wait 300")
    # Copied out of the trash, and the trash emptied
    rescued, lost = fresh("Rescued from the trash"), fresh("Nobody wants this")
    a.do(f'do trash "{rescued}"', f'do trash "{lost}"')
    until(lambda: ana.where(lost) == ["trash"] and ana.where(rescued) == ["trash"])
    a.do(f'do copy "{rescued}" ana@example.org/Kept')
    same(lambda: ana.where(rescued), ["Kept", "trash"], "copied out of the trash it lies in both")
    a.do(f'do box-empty "ana@example.org/{trash}"')
    becomes(lambda: ana.email(lost) is None, "emptying the trash destroys what lies nowhere else", 18)
    same(lambda: ana.where(rescued), ["Kept"], "and leaves the copy where it was put")
    # Deleted in one of two; taken back; deleted for good there
    a.do(f'do copy "{rescued}" ana@example.org/Also')
    same(lambda: ana.where(rescued), ["Also", "Kept"], "a second copy")
    open_in("Kept", rescued)
    a.do("cmd delete")
    same(lambda: ana.where(rescued), ["Also"], "deleted in Kept it stays in Also, and is not in the trash")
    a.do("cmd undo")
    same(lambda: ana.where(rescued), ["Also", "Kept"], "undo brings it back")
    open_in("Kept", rescued)
    a.do("cmd delete-forever", "wait 200", 'click "Delete" button')
    same(lambda: ana.where(rescued), ["Also"], "for good in Kept, it still stays in Also")
    time.sleep(14)
    check(ana.where(rescued) == ["Also"], "also after the time for undoing", ana.where(rescued))
    # Reported as spam by mistake, copied out of there, the spam emptied
    a.do(f'do junk "{rescued}" on')
    until(lambda: ana.where(rescued) == ["junk"])
    a.do(f'do copy "{rescued}" ana@example.org/Kept')
    until(lambda: ana.where(rescued) == ["Kept", "junk"])
    a.do('do box-empty "ana@example.org/' + ana.box(role="junk")["name"] + '"')
    same(lambda: ana.where(rescued), ["Kept"], "emptying the spam leaves the copy, too", 18)
    # A letter that is only in the mailbox that is deleted goes to the trash, a copy stays where it is
    a.do(f'do copy "{rescued}" ana@example.org/Also')
    until(lambda: ana.where(rescued) == ["Also", "Kept"])
    a.do('do box-delete "ana@example.org/Also"')
    becomes(lambda: ana.box("Also") is None, "the mailbox with one of the copies is deleted", 18)
    same(lambda: ana.where(rescued), ["Kept"], "the other copy is not in the trash because of it")
    counts_agree()

@test("L02", "C03")
def mailbox_changes():
    a = app[0]
    tree = lambda: sorted((b["name"], next((p["name"] for p in ana.boxes() if p["id"] == b["parentId"]), None)) for b in ana.boxes() if not b["role"])
    a.do('do box-new "ana@example.org::Projects"')
    becomes(lambda: ("Projects", None) in tree(), "created")
    there_and_back("a mailbox inside another", lambda: a.do('do box-new "ana@example.org::Garden" ana@example.org/Projects'), tree, lambda t: ("Garden", "Projects") in t)
    a.do("cmd redo")
    until(lambda: ("Garden", "Projects") in tree())
    fresh("Seeds")
    # Into a mailbox the server has not named yet: both in one breath
    a.do('do box-new "ana@example.org::Shed" ana@example.org/Projects', 'do move "Seeds" ana@example.org/Shed')
    same(lambda: ana.where("Seeds"), ["Shed"], "a letter moved at once into a mailbox made just now")
    there_and_back("rename", lambda: a.do('do box-rename "ana@example.org/Garden" Orchard'), tree, lambda t: ("Orchard", "Projects") in t)
    there_and_back("move out", lambda: a.do('do box-move "ana@example.org/Garden"'), tree, lambda t: ("Garden", None) in t)
    # An order of one's own (230): between two that the server gave the same number
    for name in ("Alder", "Birch", "Cedar"):
        a.do(f'do box-new "ana@example.org::{name}"')
    trees = lambda: [b["name"] for b in sorted(ana.boxes(), key=lambda b: (b["sortOrder"], b["name"].lower())) if b["name"] in ("Alder", "Birch", "Cedar")]
    until(lambda: trees() == ["Alder", "Birch", "Cedar"])
    there_and_back("one mailbox above another", lambda: a.do('do box-above "ana@example.org/Cedar" ana@example.org/Birch'), trees, lambda t: t == ["Alder", "Cedar", "Birch"])
    # Deleting one with a letter in it
    a.do('do box-delete "ana@example.org/Shed"')
    check(a.email("Seeds")["where"] == ["trash"], "its letter goes to the trash here")
    a.do("cmd undo")
    check(a.email("Seeds")["where"] == ["Shed"], "and comes back with undo")
    time.sleep(0.5)
    check(ana.where("Seeds") == ["Shed"], "the server never noticed")
    a.do("cmd redo")
    becomes(lambda: ana.box("Shed") is None, "deleted on the server later", 18)
    same(lambda: ana.where("Seeds"), ["trash"], "its letter is in the trash there")
    # Done elsewhere
    made = ana.ask("Mailbox/set", create={"a": {"name": "Elsewhere", "parentId": None}})["created"]["a"]["id"]
    becomes(lambda: any(b["jid"] == made and b["name"] == "Elsewhere" for b in a.model()["boxes"]), "a mailbox made by another program appears")
    ana.ask("Mailbox/set", update={made: {"name": "Elsewhen"}})
    becomes(lambda: any(b["jid"] == made and b["name"] == "Elsewhen" for b in a.model()["boxes"]), "renamed there, renamed here")
    ana.ask("Mailbox/set", destroy=[made])
    becomes(lambda: not any(b["jid"] == made for b in a.model()["boxes"]), "deleted there, gone here")

@test("C04", "C05", "C06")
def snooze_mute_block():
    a = app[0]
    s = fresh("Sleep")
    there_and_back("snooze", lambda: a.do(f'do snooze "{s}" 3600'), lambda: view(ana, s), lambda v: v[0] != ["inbox"] and any(k.startswith("fosta-snooze-") for k in v[1]))
    note("snoozed letters lie in " + str([b["name"] + ":" + str(b["role"]) for b in ana.boxes() if "nooz" in b["name"]]))
    a.do(f'do snooze "{s}" 4')
    becomes(lambda: "inbox" not in (ana.where(s) or ["inbox"]), "asleep")
    becomes(lambda: ana.where(s) == ["inbox"], "it wakes by itself, on the server too", 12)
    check("seen" not in a.email(s)["flags"], "unread again")
    boxes = [b["name"] for b in ana.boxes()]
    check(len(boxes) == len(set(boxes)), "no mailbox twice", boxes)
    first = deliver("ana", "Noise")
    until(lambda: a.email("Noise"))
    pick("Noise")
    there_and_back("mute", lambda: a.do("cmd mute"), lambda: view(ana, "Noise"), lambda v: v[0] == ["archive"])
    a.do("cmd redo")
    until(lambda: (v := view(ana, "Noise")) and v[0] == ["archive"] and "$muted" in v[1])  # the letter may be moved before it is marked
    deliver("ana", "Re: Noise", headers={"In-Reply-To": f"<{first}>", "References": f"<{first}>"})
    same(lambda: ana.where("Re: Noise"), ["archive"], "an answer in a muted conversation skips the inbox")
    a.do('do block "pest@example.net"')
    deliver("ana", "Buy this", frm="Pest <pest@example.net>", mail_from="pest@example.net")
    same(lambda: ana.where("Buy this"), ["junk"], "mail of a blocked sender goes to spam")
    a.do('do block "pest@example.net" off')
    a.quiet()
