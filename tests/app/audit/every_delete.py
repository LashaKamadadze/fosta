"""380, 381, one by one: what is said when one of three may be archived, and Delete for good in a mailbox with every right.  RUN=../audit/every_delete.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
R = lambda *k: {x: True for x in k}
@test("380", "381")
def one_by_one():
    for k, r in {"Look": R("mayReadItems"), "Every": R("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems", "mayCreateChild", "mayRename", "mayDelete")}.items():
        ana.ask("Mailbox/set", create={"x": {"name": k, "shareWith": {beka.id: r}}})
        for i in (1, 2, 3): deliver("ana", f"{k} {i}"); until(lambda: ana.email(f"{k} {i}"), 15); ana.ask("Email/set", update={ana.email(f"{k} {i}")["id"]: {"mailboxIds": {ana.box(k)["id"]: True}}})
    for i in (1, 2, 3): deliver("beka", f"Mine {i}")
    a = App("one1", size="1300x1200"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("Every 3") and a.email("Look 3") and a.email("Mine 3"), "all are there", 30)
    errors = lambda: [x["error"] for x in a.model("none")["accounts"] if x["error"]]
    def toasts(): return [w for w in ("Archived 3 conversations", "Archived 1 conversation", "Archived: Mine 1", "ana lets you only read Look.", "ana does not share Archive with you.", "2 of them") if a.tell(f'expect "{w}"')[0]]
    for how in ("click", "keys"):
        a.do("key esc", "cmd go-all", "wait 300")
        if how == "click": a.do('click "Outside, Mine 1" listitem', "wait 200", "hold ctrl", 'click "Outside, Look 1" listitem', 'click "Outside, Every 1" listitem', "hold", "wait 150")
        else: a.do('click "Outside, Mine 1" listitem', "key esc", "wait 150"); [a.do(f'hold ctrl', f'click "Outside, {x}" listitem', "hold", "wait 60") for x in ("Mine 1", "Look 1", "Every 1")]
        n = [i for i in range(5) if a.tell(f"check selected {i}")[0]]; a.do("key e", "wait 300"); a.shot(f"one-{how}"); note(f"{how}: selected {n}, said {toasts()}, own letter in {beka.where('Mine 1')}"); a.quiet(8); time.sleep(.5); note(f"   then: {beka.where('Mine 1')} {ana.where('Look 1')} {ana.where('Every 1')} {errors()}"); a.do("key ctrl+z", "wait 300"); a.quiet(8)
    for i, how in enumerate(("click", "keys", "shift+delete")):
        s = f"Every {i + 1}"; a.do("key esc", 'click "Every" treeitem', "wait 300", f'click "Outside, {s}" listitem', "wait 300", "key shift+delete" if how == "shift+delete" else "key delete", "wait 400"); a.shot(f"one-d{i}")
        if how == "keys": a.do("key tab", "wait 80", "key enter")
        else: a.do('click "Delete" button')
        a.do("wait 300"); a.shot(f"one-d{i}-after"); until(lambda: ana.where(s) is None, 40, .5); note(f"{s} by {how}: on the server {ana.where(s)}, here {(a.email(s) or {}).get('where')}, {errors()}")
        check(ana.where(s) is None, f"{s}, {how}: deleted for good", ana.where(s))
    a.quit()
sys.exit(kit.run([]))
