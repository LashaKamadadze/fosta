"""The reply field under a letter, the program killed while its draft is on the way to the server, the answer sent after the restart: it arrives once, and no draft
of it stays behind (somebody would send it again).   RUN=../audit/field_left.py tests/app/withdraw.sh [rounds]"""
import os, sys, time
sys.dont_write_bytecode = True
ROUNDS, sys.argv[1:] = int(sys.argv[1]) if len(sys.argv) > 1 else 24, []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import kit, world, ways_out
from kit import *
from world import *
from ways_out import clean, drafts, again
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"]
@test("415")
def nothing_stays_behind():
    slow = stay = 0
    for i in range(ROUNDS):
        s, w = f"Field {i}", f"fieldword{i}x"; a = app[0]; deliver("ana", s); until(lambda: a.email(s), 15)
        wait = (2500, 1200, 1300, 1500, 2000, 3000)[i % 6]  # sooner than a second after the last key nothing is kept yet
        a.do("cmd go-inbox", "wait 300", f'click "Outside, {s}"', "wait 500", 'click "Reply to Outside" button', "wait 300", f"type {w}", f"wait {wait}"); a.kill(); time.sleep(.3); before = drafts(ana)
        a = again(); a.do("wait 1500"); wrote = a.tell("check writing 1")[0] or a.tell(f'expect "{w}"')[0]
        a.tell('click "Send" button'); a.tell('click "Send" button') if a.tell('expect "Before you send it"')[0] else None
        sent = lambda: [e for e in ana.emails(full=True) if "Re: " + s == e["subject"] and "$draft" not in e["keywords"]]; ok = until(sent, 20, .005); t = time.time(); first = [x for x in drafts(ana) if s in x]  # at once, as ways_out looks
        gone = until(lambda: not [x for x in drafts(ana) if x == "Re: " + s], 25); after = time.time() - t; a.quiet(15); time.sleep(3); gone = gone and not [x for x in drafts(ana) if x == "Re: " + s]; slow += bool(first and gone); stay += not gone; copies = len(sent())
        if first or not ok: note(f"{s}: killed after {wait} ms, drafts there {before}, after the start open {wrote}, sent {bool(ok)}; a draft just after {first}, gone {bool(gone)} after {after:.2f} s")
        if ok: check(copies == 1, f"{s}: sent once", copies); check(gone, f"{s}: no draft stays", [(e["subject"], e["id"], e["keywords"], e["messageId"]) for e in ana.emails("Re: " + s, full=True)])
        else: check(False, f"{s}: it could be sent", a.tell("writing")); a.shot(f"field-{i}")
        if not gone: a.shot(f"field-{i}-stays")
        clean()
    note(f"{ROUNDS} rounds: a draft for a moment {slow}, for good {stay}")
code = kit.run([])
world.end()
sys.exit(code)
