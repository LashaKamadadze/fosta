"""What somebody shares with us, and may not all be done: opening asks for nothing that would be refused, and what cannot be done comes back with a word.
  RUN=shared_rights.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
from kit import *
import kit

ana, beka = Server("ana"), Server("beka")
FULL = {k: True for k in ("mayReadItems", "mayAddItems", "mayRemoveItems", "maySetSeen", "maySetKeywords")}

@test("shared")
def shared_rights():
    ask, b = lambda **kw: ana.ask("Mailbox/set", **kw), beka.id
    r = ask(create={"look": {"name": "Look", "shareWith": {b: {"mayReadItems": True}}}, "team": {"name": "Team", "shareWith": {b: FULL}}})
    check(r.get("created"), "shared by the server", r)
    for s in ("Only to look at", "To archive", "To delete", "To junk", "To put off", "To junk again"):
        deliver("ana", s); until(lambda: ana.email(s))
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box("Look" if "look" in s else "Team")["id"]: True}}})
    a = App("rights", size="1400x960")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20)
    a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: a.email("Only to look at") and a.email("To junk"), "her letters are there", 25)
    a.do('click "Look" treeitem', "wait 500", 'click "Outside, Only to look at"', "wait 2500"); a.quiet(20); a.shot("rights-look")
    said = lambda: [x.get("error") for x in a.model("none")["accounts"] if x.get("error")]
    check("$seen" not in ana.keywords("Only to look at") and not said() and "seen" not in a.email("Only to look at")["flags"], "a letter that may only be read is opened, and nothing is refused", (ana.keywords("Only to look at"), said()))
    a.do('click "Team" treeitem', "wait 500")
    for s, deed in (("To archive", "archive"), ("To delete", "delete"), ("To junk", "spam")):
        a.do(f'click "Outside, {s}"', "wait 300"); ok, out = a.tell(f"cmd {deed}")[:2]; time.sleep(1); a.shot(f"rights-{deed}"); a.quiet(20); time.sleep(1); a.shot(f"rights-{deed}-after")
        there, here = ana.where(s), (a.email(s) or {}).get("where")
        note(f"{s}: ok {ok}, on the server {there}, here {here}, said {said()}")
        check(there and here and sorted(map(str.lower, there)) == sorted(map(str.lower, here)), f"{s}: here as on the server", (there, here))
    # Spam and putting off are a mailbox and a keyword: refused, neither stays, not for her either (382), and the numbers are the server's (383)
    alone = lambda s: [k for k in ana.keywords(s) if k in ("$junk", "$notjunk") or k.startswith("fosta-snooze")]
    def numbers():
        there, here = ana.box("Team"), next((b for b in a.model("none")["boxes"] if b["name"] == "Team"), {})
        return (there["unreadEmails"], there["totalEmails"]) == (here.get("unread"), here.get("total")), (there["unreadEmails"], there["totalEmails"], here.get("unread"), here.get("total"))
    a.do('click "Team" treeitem', "wait 500")
    for s, deed in (("To put off", 'do snooze "To put off" 3600'), ("To junk again", 'do junk "To junk again"')):
        ok = a.tell(deed); time.sleep(1.5); a.quiet(20); time.sleep(1)
        there, here = ana.where(s), (a.email(s) or {}).get("where")
        moved = there and "team" not in map(str.lower, there)
        note(f"{s}: ok {ok[0]}, on the server {there} {ana.keywords(s)}, here {here}, said {said()}")
        check(moved or not alone(s), f"{s}: refused, and nothing of it is left on the letter", (there, ana.keywords(s)))
        check(sorted(map(str.lower, there)) == sorted(map(str.lower, here or [])), f"{s}: here as on the server", (there, here))
        check(until(lambda: numbers()[0], 10), f"{s}: the numbers of the mailbox are right", numbers()[1])
    # A new mailbox inside of a shared one: whoever makes it sees it, and may do there what they may do around it (394)
    kids = {**FULL, "mayCreateChild": True, "mayRename": True, "mayDelete": True}
    ask(update={ana.box("Team")["id"]: {f"shareWith/{b}": kids}}); a.do("cmd refresh"); time.sleep(3)
    seen = a.model("none"); hers = next(x["email"] for x in seen["accounts"] if x["id"] == next(q["account"] for q in seen["boxes"] if q["name"] == "Team"))  # as the server calls her: "ana" or the whole address
    a.do(f'do box-new "{hers}::Inside" {hers}/Team'); a.quiet(20); time.sleep(2)
    a.do("cmd refresh"); time.sleep(3); a.shot("rights-inside")
    mine = next((x for x in a.model("none")["boxes"] if x["name"] == "Inside"), None)
    check(mine and not str(mine["jid"]).startswith("#"), "the new mailbox stays, after the next look too", mine)
    check([x["name"] for x in ana.boxes()].count("Inside") == 1, "and there is one", [x["name"] for x in ana.boxes()])
    deliver("ana", "For the inside"); until(lambda: ana.email("For the inside"))
    ana.ask("Email/set", update={ana.email("For the inside")["id"]: {"mailboxIds": {ana.box("Inside")["id"]: True}}})
    # Open, it is looked at every 12 s, not once a minute (399)
    a.do('click "Inside" treeitem', "wait 500"); t = time.time()
    got = until(lambda: a.email("For the inside"), 20)
    check(got, "a letter in it is seen", time.time() - t)
    deliver("ana", "Later inside"); until(lambda: ana.email("Later inside"))
    ana.ask("Email/set", update={ana.email("Later inside")["id"]: {"mailboxIds": {ana.box("Inside")["id"]: True}}}); t = time.time()
    check(until(lambda: a.email("Later inside"), 16), "one that comes while it is open is seen within 12 s", time.time() - t); note(f"seen after {time.time() - t:.1f} s")
    a.quit()
@test("434")
def only_a_calendar():
    """Only a calendar is shared: that mail and contacts are refused is no trouble of the server, and once a mailbox is shared too it comes"""
    dato = Server("dato"); home = dato.ask("Calendar/get", ids=None)["list"][0]
    r = dato.ask("Calendar/set", update={home["id"]: {"shareWith": {ana.id: {"mayReadItems": True}}}}); check(home["id"] in (r.get("updated") or {}), "the calendar is shared", r)
    a = App("onlycal", size="1400x960"); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    said = lambda: [(x["email"], x.get("state"), x.get("error")) for x in a.model("none")["accounts"] if x.get("error")]
    other = lambda: next((x for x in a.model("none")["accounts"] if x["email"].split("@")[0] == "dato"), None)
    becomes(other, "dato's account is there", 20)
    for _ in range(6): time.sleep(2); check(not said() and a.tell('absent "Try again" button')[0], "nobody speaks of trouble", said())
    a.shot("rights-only-calendar"); a.do("cmd go-calendar", "wait 800"); a.shot("rights-only-calendar-view")
    # dato shares a mailbox as well
    dato.ask("Mailbox/set", create={"x": {"name": "From dato", "shareWith": {ana.id: FULL}}}); time.sleep(1); a.do("cmd go-inbox", "wait 300", "cmd refresh")
    check(until(lambda: any(b["name"] == "From dato" for b in a.model("none")["boxes"]), 20), "a mailbox that is shared later comes", a.model("none")["boxes"]); check(not said(), "and still no trouble", said())
    dato.ask("Mailbox/set", update={dato.box("From dato")["id"]: {"shareWith": {}}}); time.sleep(1); a.do("cmd refresh")
    check(until(lambda: not any(b["name"] == "From dato" for b in a.model("none")["boxes"]), 20), "and goes when it no longer is"); check(not said() and other(), "the calendar stays, and no trouble", said())
    a.quit()
@test("438", "439", "440", "442")
def taken_back():
    """One of several shared mailboxes is taken back, and shared again: its letters go with it and come with it, and what was done to them meanwhile is not called done"""
    ALL = {**FULL, "mayCreateChild": True, "mayRename": True, "mayDelete": True}
    b = beka.id
    share = lambda name, may: ana.ask("Mailbox/set", update={ana.box(name)["id"]: {"shareWith": {b: may} if may else {}}})
    r = ana.ask("Mailbox/set", create={"e": {"name": "Every", "shareWith": {b: ALL}}, "a": {"name": "Add", "shareWith": {b: ALL}}}); check(len(r.get("created") or {}) == 2, "two are shared", r)
    runs = [f"Run {i}" for i in range(1, 7)]
    for s in runs + ["Stays", "Also inside", "Also inside 2"]:
        deliver("ana", s); until(lambda: ana.email(s))
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box("Add" if s == "Stays" else "Every")["id"]: True, **({ana.box(role="inbox")["id"]: True} if "Also" in s else {})}}})
    a = App("back", size="1400x960"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    becomes(lambda: all(a.email(s) for s in runs + ["Stays", "Also inside"]), "the letters are there", 25)
    said = lambda: [x.get("error") for x in a.model("none")["accounts"] if x.get("error")]
    # 442: a letter that lies in the owner's inbox too, which beka does not see
    a.do('click "Every" treeitem', "wait 500", 'click "Outside, Also inside" listitem', "wait 2500"); a.quiet(20); time.sleep(1)
    check(not said(), "only opening it says nothing", said()); note(f"seen there: {'$seen' in ana.keywords('Also inside')}, here: {'seen' in a.email('Also inside')['flags']}")
    check(("$seen" in ana.keywords("Also inside")) == ("seen" in a.email("Also inside")["flags"]), "and here it is as there")
    if "$seen" not in ana.keywords("Also inside"): a.do('do seen "Also inside"', "wait 800"); a.quiet(20); time.sleep(1); check(said(), "marked by hand and refused, it is told", said())  # 467
    a.do('do star "Also inside"', "wait 800"); a.quiet(20); time.sleep(1); there = "$flagged" in ana.keywords("Also inside"); note(f"star there: {there}, said {said()}"); a.shot("rights-back-star")
    check(there or (said() and "another mailbox of" in said()[0]), "a star that is refused is explained", said()); check(there == ("star" in a.email("Also inside")["flags"]), "and is here as there")
    a.do('click "Every" treeitem', "wait 300", 'click "Outside, Also inside 2" listitem', "wait 500", "cmd delete", "wait 500"); a.shot("rights-back-delete"); a.tell('click "Delete" button'); until(lambda: ana.where("Also inside 2") == ["inbox"], 30); a.quiet(20); time.sleep(1); a.shot("rights-back-deleted")
    check(ana.where("Also inside 2") == ["inbox"] and not a.email("Also inside 2"), "deleted, it leaves the mailbox that beka sees", (ana.where("Also inside 2"), said()))
    # 465: 1.3.2 refuses some of them, and nobody can know that before; so no number is said
    a.do('click "Every" treeitem', "wait 400", "cmd mark-all-read", "wait 200"); a.shot("rights-back-all-read"); check(a.tell('expect "Marked as read" alert')[0], "all marked as read: said without a number"); a.quiet(20); time.sleep(1.5)
    wrong = {s: ("$seen" in ana.keywords(s), "seen" in a.email(s)["flags"]) for s in runs + ["Also inside"] if ("$seen" in ana.keywords(s)) != ("seen" in a.email(s)["flags"])}; check(not wrong and all("$seen" in ana.keywords(s) for s in runs), "and here they are as there", wrong)
    a.do('click "Every" treeitem', "wait 300", "cmd select-all", "wait 300", "cmd star", "wait 200"); a.shot("rights-back-all-star"); a.quiet(20); a.do("cmd undo", "wait 200"); check(a.tell('expect "Undone: Starred the letters" alert')[0] or a.tell('expect "Undone: Removed the star from the letters" alert')[0], "nor for a star on all of them"); a.quiet(20); time.sleep(1)
    seen = a.model("none"); hers = next(x["email"] for x in seen["accounts"] if x["id"] == next(q["account"] for q in seen["boxes"] if q["name"] == "Every"))
    # 439: done just after it was taken back
    share("Every", None)
    # All four in one piece: the program obeys them before it looks at the line again, where it hears that the mailbox has gone. "Stays" is the last, so what it is told for stands there
    orders = [f'do move "Run 1" {hers}/Add', f'do move "Run 2" {hers}/Add', 'do star "Run 3"', f'do move "Stays" {hers}/Every']; a.p.stdin.write("".join(x + "\n" for x in orders).encode())
    for x in orders: how = a.line(30 * kit.SLOW); check(how.split(" ")[0] == "ok", f"command: {x}", how)
    a.quiet(20); time.sleep(2); a.shot("rights-back-moved")
    check(ana.where("Stays") == ["Add"] and a.email("Stays") and [str(x).lower() for x in a.email("Stays")["where"]] == ["add"], "what was moved into it lies where it was", (ana.where("Stays"), a.email("Stays")))
    check(ana.where("Run 1") == ["Every"] and ana.where("Run 2") == ["Every"], "on the server they have not moved", (ana.where("Run 1"), ana.where("Run 2")))
    check(said() and all("no longer shared" in x for x in said()), "it is said that this is not done, and why: the mailbox has gone, and no letter lies in another one", said())
    check(not a.email("Run 1") and not a.email("Run 2") and not a.email("Run 3"), "and they do not stand in Add", (a.email("Run 1"), a.email("Run 3")))
    # 438: the rest goes with the mailbox, and stays away
    a.do("cmd refresh"); check(until(lambda: not any(a.email(s) for s in runs + ["Also inside"]), 20), "the letters of the mailbox are gone", [s for s in runs if a.email(s)])
    check(a.email("Stays"), "the others stay"); a.quit()
    a = App("back", size="1400x960"); time.sleep(4); check(a.email("Stays") and not any(a.email(s) for s in runs), "after another start, too", [s for s in runs if a.email(s)])
    # 440: shared again
    share("Every", ALL); time.sleep(1); a.do("cmd refresh")
    check(until(lambda: all(a.email(s) for s in runs), 25), "shared again they come without another start", [s for s in runs if not a.email(s)])
    # killed between the mailbox and its letters
    share("Every", None); time.sleep(.5); a.tell("cmd refresh"); time.sleep(.15); a.kill()
    a = App("back", size="1400x960"); check(until(lambda: not any(a.email(s) for s in runs), 25), "killed meanwhile: they go at the next start", [s for s in runs if a.email(s)]); check(a.email("Stays"), "and the others stay"); check(not said(), "no trouble", said())
    a.quit()
@test("423")
def files_come_along():
    """Forward out of a shared mailbox: the files lie in the other account, and have to reach the one who gets the letter, whole. Written by oneself, with nothing left in the other account"""
    import base64, hashlib
    dato, blob, pic = Server("dato"), os.urandom(300000), os.urandom(9000)
    if not ana.box("Files"): ana.ask("Mailbox/set", create={"f": {"name": "Files", "shareWith": {beka.id: {"mayReadItems": True}}}})
    raw = ("From: Dato <dato@example.org>\r\nTo: ana@example.org\r\nSubject: With files\r\nMessage-ID: <files@example.org>\r\nDate: Sun, 27 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n"
           "--m\r\nContent-Type: multipart/related; boundary=r\r\n\r\n--r\r\nContent-Type: text/html; charset=utf-8\r\n\r\n<p>See <b>this</b> <img src=\"cid:p1@x\"></p>\r\n--r\r\nContent-Type: image/png; name=p.png\r\nContent-ID: <p1@x>\r\nContent-Disposition: inline\r\nContent-Transfer-Encoding: base64\r\n\r\n"
           + base64.encodebytes(pic).decode().replace("\n", "\r\n") + "--r--\r\n--m\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=plan.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(blob).decode().replace("\n", "\r\n") + "--m--\r\n")
    deliver("ana", "With files", raw=raw); until(lambda: ana.email("With files"), 20)
    ana.ask("Email/set", update={ana.email("With files")["id"]: {"mailboxIds": {ana.box("Files")["id"]: True}}})
    before = len(ana.emails())
    a = App("files", size="1400x1000"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("With files"), "it is there", 30)
    for how, commands in (("forwarded", ["cmd forward"]), ("as a file", ["cmd forward-file"])):
        a.do('click "Files" treeitem', "wait 300", 'click "Dato, With files" listitem', "wait 1500", *commands, "wait 1000", "type dato@example.org,", 'click "Letter" text', f"type mine {how}", "wait 3000"); a.quiet(20); a.shot("rights-files-" + how.split()[0])
        a.do("key ctrl+enter", "wait 400"); a.tell('click "Send anyway" button')
        e = until(lambda: next((x for x in dato.emails(full=True) if any(f"mine {how}" in v["value"] for v in x["bodyValues"].values())), None), 40)
        if not check(e, f"{how}: it goes", a.model("none")["outbox"]): a.shot("rights-files-stays"); continue
        check(e["from"][0]["email"] == "beka@example.org", f"{how}: from oneself", e["from"])
        got = {f["name"]: dato.blob(f["blobId"]) for f in e["attachments"]}; same = lambda n, d: hashlib.sha256(got.get(n) or b"").digest() == hashlib.sha256(d).digest()
        if how == "forwarded": check(same("plan.bin", blob) and same("p.png", pic), f"{how}: with its file and its picture, whole", {k: len(v) for k, v in got.items()})
        else: check(len(got) == 1 and b"Message-ID: <files@example.org>" in list(got.values())[0] and base64.encodebytes(blob)[:60] in list(got.values())[0], f"{how}: the whole letter is in it", {k: len(v) for k, v in got.items()})
        check(until(lambda: beka.where(e["subject"]) == ["sent"], 15), f"{how}: and the copy lies in one's own Sent", beka.where(e["subject"]))
    check(len(ana.emails()) == before, "nothing was left in the other account", (before, len(ana.emails())))
    a.quit()
@test("437")
def their_draft_with_files():
    """Going on with a letter that somebody else has begun, in a mailbox he shares: it becomes one of our own, its files come along whole or it says that it cannot go, and his stays as it is"""
    import base64
    dato, blob, pic = Server("dato"), os.urandom(200000), base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")
    if not ana.box("Begun"): ana.ask("Mailbox/set", create={"f": {"name": "Begun", "shareWith": {beka.id: FULL}}, "g": {"name": "Begun look", "shareWith": {beka.id: {"mayReadItems": True}}}})
    b64 = lambda d: base64.encodebytes(d).decode().replace("\n", "\r\n")
    for s, box in (("Begun by ana", "Begun"), ("Begun to look at", "Begun look")):
        raw = (f"From: Ana Test <ana@example.org>\r\nTo: dato@example.org\r\nSubject: {s}\r\nMessage-ID: <{box.replace(' ', '')}@example.org>\r\nDate: Sun, 27 Dec 2026 01:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=m\r\n\r\n"
               "--m\r\nContent-Type: multipart/related; boundary=r\r\n\r\n--r\r\nContent-Type: text/html; charset=utf-8\r\n\r\n<p>As ana <b>began</b> it <img src=\"cid:p1@x\"></p>\r\n--r\r\nContent-Type: image/png; name=p.png\r\nContent-ID: <p1@x>\r\nContent-Disposition: inline; filename=p.png\r\nContent-Transfer-Encoding: base64\r\n\r\n"
               + b64(pic) + "--r--\r\n--m\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=plan.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + b64(blob) + "--m--\r\n")
        deliver("ana", s, raw=raw); until(lambda: ana.email(s), 20)
        ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {ana.box(box)["id"]: True}, "keywords": {"$draft": True, "$seen": True}}})
    before = sorted((e["id"], e["blobId"]) for e in ana.emails(full=True))
    a = App("begun", size="1400x1000"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("Begun to look at"), "it is there", 30)
    for s, box in (("Begun by ana", "Begun"), ("Begun to look at", "Begun look")):
        i = a.email(s)["id"]
        a.do(f'click "{box}" treeitem', "wait 500"); a.do(f"draft {i}", "wait 1500"); a.shot("begun-" + box.replace(" ", "-"))
        c = a.json("writing")
        if not check(len(c) == 1 and c[0]["files"] == 2 and not c[0]["file_error"] and not c[0]["trouble"], f"{s}: open, with its files", c): continue
        a.do('click "Letter" text', "key ctrl+end", "type beka goes on", "wait 3500"); a.quiet(20)
        a.do("key ctrl+enter", "wait 500"); a.shot("begun-sent-" + box.replace(" ", "-")); a.tell('click "Send anyway" button')
        e = until(lambda: next((x for x in dato.emails(full=True) if x["subject"] == s), None), 40)
        if not check(e, f"{s}: it goes", (a.model("none")["outbox"], a.json("writing"))): continue
        got = {f["name"]: dato.blob(f["blobId"]) for f in e["attachments"]}
        check(got.get("plan.bin") == blob and got.get("p.png") == pic, f"{s}: with its file and its picture, whole", {k: len(v) for k, v in got.items()})
        check(e["from"][0]["email"] == "beka@example.org" and any("beka goes on" in v["value"] and "began" in v["value"] for v in e["bodyValues"].values()), f"{s}: written on, from oneself", e["bodyValues"])
        check(until(lambda: beka.where(s) == ["sent"], 15), f"{s}: one copy, in one's own Sent", beka.where(s))
    # Without a connection the files cannot be had: then it stops and says so, and never goes without them
    kit.server("stop"); until(lambda: a.model("none")["accounts"][0]["state"] != 0, 60)
    files = lambda: [(x["files"], " ".join(x["each"])[:300] if any(" error -" not in e for e in x["each"]) else "") for x in a.json("writing")]
    a.do('click "Begun" treeitem', "wait 300", f'draft {next(e["id"] for e in a.emails("Begun by ana") if e["where"] == ["Begun"])}'); until(lambda: a.tell('expect "Letter" text')[0], 20); a.do("wait 500", 'click "Letter" text', "key ctrl+end", "type and without a line"); time.sleep(3); a.shot("begun-offline")
    check(files() and files()[0][0] == 2 and files()[0][1], "without a connection the files say that they are not here", files())
    a.do("key ctrl+enter", "wait 500"); a.shot("begun-offline-send")
    check(len(a.json("writing")) == 1 and not a.model("none")["outbox"], "and it does not go without them", a.model("none")["outbox"])
    a.do('click "Keep writing" button', "wait 300")
    kit.server("start"); t = time.time(); states = lambda: [x["state"] for x in a.model("none")["accounts"]]
    until(lambda: states()[0] == 0, 90); own = time.time() - t; check(until(lambda: not any(states()), 150), "both are connected again", states())
    note(f"connected again after {own:.0f} s, what is shared after {time.time() - t:.0f} s"); a.quiet(20)
    check(until(lambda: files() == [(2, "")], 10), "the files are fetched by themselves", files()); a.shot("begun-connected")
    a.do('click "Close and keep the draft" button', "wait 500")
    # Kept without its files, and opened once more, in the same run and in the next one
    for when in ("in the same run", "after a new start"):
        if when != "in the same run": a.quit(); a = App("begun", size="1400x1000"); until(lambda: a.model("none")["accounts"][0]["state"] == 0, 60); time.sleep(3)
        mine = lambda: next((e["id"] for e in a.emails("Begun by ana") if e["where"] == ["drafts"]), 0)
        if not check(until(mine, 20), f"{when}: it is among the drafts", a.emails("Begun by ana")): break
        a.do("cmd go-drafts", "wait 300", f"draft {mine()}", "wait 2500"); a.shot("begun-again-" + when.split()[0])
        check(files() == [(2, "")], f"{when}: its files are there, or it says that they are not", files())
        note(f"{when}: {files()}")
        if when == "in the same run": a.do('click "Close and keep the draft" button', "wait 1500")
    a.do("key ctrl+enter", "wait 500"); a.shot("begun-again-send"); a.tell('click "Send anyway" button')
    late = until(lambda: next((x for x in dato.emails(full=True) if any("without a line" in v["value"] for v in x["bodyValues"].values())), None), 25)
    check(late and {f["name"]: dato.blob(f["blobId"]) for f in late["attachments"]}.get("plan.bin") == blob, "with a connection again it goes, whole", late and late["attachments"])
    now = sorted((e["id"], e["blobId"]) for e in ana.emails(full=True))
    check(now == before, "what ana began is as it was", (before, now))
    a.quit()
sys.exit(kit.run(sys.argv[1:]))
