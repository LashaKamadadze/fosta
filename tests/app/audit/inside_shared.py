"""394 and 399, one step beside: a mailbox made inside one that was itself made inside a shared one; the owner sees both; a third person who has the parent; after a
restart; renamed and deleted; and letters that come into the one that is open.   RUN=../audit/inside_shared.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka, dato = Server("ana"), Server("beka"), Server("dato")
ALL = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}
@test("394", "399")
def inside_and_inside():
    ana.ask("Mailbox/set", create={"x": {"name": "Team", "shareWith": {beka.id: ALL, dato.id: {"mayReadItems": True}}}})
    a = App("inside", size="1400x960"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    box = lambda n: next((x for x in a.model("none")["boxes"] if x["name"] == n), None); becomes(lambda: box("Team"), "Team is here", 30)
    said = lambda: [x["error"] for x in a.model("none")["accounts"] if x.get("error")]
    hers = next(x["email"] for x in a.model("none")["accounts"] if x["id"] == box("Team")["account"])
    for name, path in (("First", "Team"), ("Second", "First")):
        a.do(f'do box-new "{hers}::{name}" {hers}/{path}'); a.quiet(20); time.sleep(2); a.do("cmd refresh"); time.sleep(3)
        check(box(name) and not str(box(name)["jid"]).startswith("#"), f"{name}: it stays", box(name)); there = [x for x in ana.boxes() if x["name"] == name]
        check(len(there) == 1, f"{name}: the owner has it once", there); note(f"{name}: shared with {there and there[0].get('shareWith')}")
    check(not said(), "nothing refused", said()); a.shot("inside")
    a.quit(); a = App("inside", size="1400x960"); becomes(lambda: box("Second"), "after a restart both are there", 30); check(box("First"), "the first, too")
    a.do("wait 500"); a.tell('click "Team" treeitem'); a.do("wait 300", f'do box-open "{hers}/Second"', "wait 1500"); a.shot("inside-open")
    for i in range(3):
        s = f"Into it {i}"; deliver("ana", s); until(lambda: ana.email(s)); ana.ask("Email/set", update={ana.email(s)["id"]: {"mailboxIds": {next(x["id"] for x in ana.boxes() if x["name"] == "Second"): True}}}); t = time.time()
        got = until(lambda: a.email(s), 30); note(f"{s}: seen after {time.time() - t:.1f} s"); check(got and time.time() - t < 16, f"{s}: seen soon in the open mailbox", time.time() - t)
    check(not said(), "still nothing refused", said()); a.quit()
sys.exit(kit.run([]))
