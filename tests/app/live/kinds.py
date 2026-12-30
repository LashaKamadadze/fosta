"""Conversations are switched off while one is open or several are chosen: the next command means the same letters, not those
that happen to have the numbers of the conversations (475). The demo cannot show it, there the numbers are alike.
  RUN=kinds.py tests/app/withdraw.sh"""
import sys
sys.dont_write_bytecode = True
import kit, world
from kit import *
from world import *
import t1_start

@test("475")
def another_kind_of_row():
    a = app[0]
    one = deliver("ana", "Long talk"); until(lambda: ana.email("Long talk"))
    for i in range(4):
        deliver("ana", "Re: Long talk", headers={"In-Reply-To": f"<{one}>", "References": f"<{one}>"})
    names = [f"Plain {i}" for i in range(6)]
    for s in names: deliver("ana", s, frm=f"Outside {s[-1]} <o{s[-1]}@example.net>"); until(lambda: a.email(s, "ana"), 15)
    a.quiet(); a.do("cmd go-inbox", "wait 500")
    def switch(): a.do("cmd settings", "wait 300", 'click "Reading" tab', "wait 300", 'click "Group letters into conversations" switch', "wait 300", "key esc", "wait 400")
    def gone(): a.quiet(); return [(e["subject"], e["id"]) for e in a.emails(account="ana") if e["where"] == ["trash"]]
    for how in ("open", "chosen"):
        a.do(f'click "Outside {4 if how == "open" else 2}, Plain {4 if how == "open" else 2}" listitem', "wait 400")
        if how == "chosen": a.do("hold ctrl", 'click "Outside 1, Plain 1" listitem', "hold", "wait 200")
        before = gone(); a.shot(f"kind-{how}-1"); switch(); a.shot(f"kind-{how}-2")
        a.do("key delete", "wait 700"); a.shot(f"kind-{how}-3")
        now = [x for x in gone() if x not in before]
        want = "Plain 4" if how == "open" else "Plain 2"  # nothing stays chosen: then the open one is meant
        check([s for s, _ in now] == [want], f"{how}: {want} is deleted, and nothing else", now)
        switch(); a.do("cmd go-inbox", "wait 300")

names = sys.argv[1:]
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts" or t[0].__module__ == "__main__"]
sys.exit(kit.run([]))
