"""485, beside it: letters out of a mailbox that somebody shares are being exported, and one's own account, through which they came, is removed: the question says that
the export is not finished, as with one's own letters; nothing half stays.   RUN=../audit/export_goes.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit
from kit import *
from desks import ana, beka
kit.tests[:] = []
ALL = {k: True for k in ("mayReadItems", "maySetSeen", "maySetKeywords", "mayAddItems", "mayRemoveItems")}
@test("485")
def shared_letters():
    box = beka.ask("Mailbox/set", create={"x": {"name": "Team"}})["created"]["x"]["id"]; beka.ask("Mailbox/set", update={box: {"shareWith": {ana.id: ALL}}})
    for i in range(12): deliver("beka", f"Lent {i}"); until(lambda: beka.email(f"Lent {i}"), 10); beka.ask("Email/set", update={beka.email(f"Lent {i}")["id"]: {"mailboxIds": {box: True}}})
    for i in range(12): deliver("ana", f"Own {i}")
    d = desks.Desk("goes"); becomes(lambda: d.a.email("Lent 11") and d.a.email("Own 11"), "all are here", 70); d.quiet(); out = DIR + "/taken"; os.makedirs(out, exist_ok=True); me = d.a.model("none")["accounts"][0]["email"]
    for what in ("Own", "Lent"):
        d.line.set(1.0); d.tell(f'do export "{what} *" {out}/{what}.mbox'); d.tell("wait 200")
        d.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300"); d.tell(f'click "{me}"'); d.tell("wait 300"); d.do("scroll 800 800 0 3000", "wait 300", 'click "Remove" button', "wait 400"); d.a.shot(f"goes-{what}-ask")
        busy = d.a.model("none").get("exports", 0); says = d.tell(f'tells "Remove {me}?" The export is not finished')[0]; note(f"{what}: exports that run {busy}, the question says it {says}"); check(busy and says, f"{what}: the question says that the export is not finished", (busy, says))
        if what == "Own": d.do('click "Keep the account" button', "wait 300"); d.line.set("on"); until(lambda: not d.a.model("none").get("exports", 0), 40); d.tell("key esc"); d.tell("key esc"); d.tell("wait 300"); d.do("cmd go-inbox"); continue
        d.do('click "Remove" button', "wait 1500"); d.line.set("on"); d.a.shot("goes-after"); time.sleep(3); note(f"left: {os.listdir(out)}, exports {d.a.model('none').get('exports')}"); check("Lent.mbox" not in os.listdir(out), "no half file under its name", os.listdir(out))
    d.quit()
@test("485")
def the_next_export():
    """An export of letters of two accounts ends since one of them goes; the answer it still waited for must not land in the export that begins then"""
    box = beka.ask("Mailbox/set", create={"x": {"name": "Pool"}})["created"]["x"]["id"]; beka.ask("Mailbox/set", update={box: {"shareWith": {ana.id: ALL}}})
    for i in range(2): deliver("ana", f"Mixed own {i}"); until(lambda: ana.email(f"Mixed own {i}"), 10)
    time.sleep(1.2)
    for i in range(2): deliver("beka", f"Mixed lent {i}"); until(lambda: beka.email(f"Mixed lent {i}"), 10); beka.ask("Email/set", update={beka.email(f"Mixed lent {i}")["id"]: {"mailboxIds": {box: True}}})
    for i in range(4): deliver("ana", f"New {i}")
    for k in range(4):
        d = desks.Desk(f"next{k}"); becomes(lambda: d.a.email("Mixed lent 1") and d.a.email("New 3") and d.a.email("Mixed own 1"), "all are here", 70); d.quiet(); out = DIR + "/next"; os.makedirs(out, exist_ok=True)
        d.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300"); d.a.shot("next-0"); opened = d.tell('click "Shared by beka"')[0] or d.tell('click "beka"')[0]; d.tell("wait 400"); d.a.shot("next-1")
        d.line.set("held"); d.tell(f'do export "Mixed *" {out}/{k}Mixed.mbox'); d.tell("wait 200"); n0 = d.a.model("none").get("exports"); d.tell("scroll 800 800 0 3000"); d.tell("wait 200"); d.tell('click "Hide" button'); d.tell("wait 300"); d.a.shot("next-2"); d.tell('click "Hide" button'); d.tell("wait 300")
        n1 = d.a.model("none").get("exports"); d.tell(f'do export "New *" {out}/{k}New.mbox'); d.tell("wait 200"); d.line.set("on"); until(lambda: not d.a.model("none").get("exports"), 40); time.sleep(1); d.a.shot("next-3")
        got = [l[9:].strip() for l in open(f"{out}/{k}New.mbox") if l.startswith("Subject: ")] if os.path.exists(f"{out}/{k}New.mbox") else None
        note(f"{k}: first in the export {[e['subject'] for e in sorted(d.a.emails(''), key=lambda e: e['id'])][:3]}; the page of beka opened {opened}; exports before {n0}, after hiding {n1}; in New.mbox: {got}; errors {[x['error'] for x in d.a.model('none')['accounts']]}")
        check(n0 == 1 and n1 == 0, "the case was met", (n0, n1)); check(got and sorted(got) == [f"New {i}" for i in range(4)], "the new file has the four letters that were chosen", got); d.quit()
sys.exit(kit.run([]))
