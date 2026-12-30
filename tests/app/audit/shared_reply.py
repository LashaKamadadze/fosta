"""An answer to a letter in a mailbox that somebody else shares: written as oneself, kept and sent from one's own account.  RUN=../audit/shared_reply.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka, dato = Server("ana"), Server("beka"), Server("dato")
@test("A07")
def answer_from_a_shared_mailbox():
    ana.ask("Mailbox/set", create={"x": {"name": "Look", "shareWith": {beka.id: {"mayReadItems": True}}}}); deliver("ana", "Ask 1", frm="Dato <dato@example.org>"); until(lambda: ana.email("Ask 1"), 20)
    ana.ask("Email/set", update={ana.email("Ask 1")["id"]: {"mailboxIds": {ana.box("Look")["id"]: True}}})
    a = App("answer", size="1400x1000"); a.do('expect "Welcome to Fosta"'); sign_in(a, "beka"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "beka is in", 30); a.do("wait 300", 'click "Open the inbox"', "wait 300"); becomes(lambda: a.email("Ask 1"), "hers is there", 30)
    errors = lambda: [(x["email"], x["error"]) for x in a.model("none")["accounts"] if x["error"]]
    for n, how in enumerate(("key r", "key a", "key f", "field")):
        a.do('click "Look" treeitem', "wait 300", 'click "Dato, Ask 1" listitem', "wait 700"); w = f"answer number{n} here"
        if how == "field": a.do('click "Reply to Dato" button', "wait 300", f"type {w}")
        else: a.do(how, "wait 600"); a.do("type dato@example.org,") if how == "key f" else None; a.do('click "Letter" text', f"type {w}")
        time.sleep(4); a.quiet(10); a.shot(f"answer-{n}")
        where = [s.user for s in (ana, beka) for e in s.emails(full=True) if any(w in v["value"] for v in e["bodyValues"].values())]
        check(where == ["beka"], f"{how}: the draft lies with the person who writes", where); check(not errors(), f"{how}: no complaint", errors())
        note(f"{how}: from {[x.get('from') for x in json.loads(a.tell('writing')[1])]}")
        a.do("key ctrl+enter", "wait 400"); a.tell('click "Send anyway" button'); got = until(lambda: [e for e in dato.emails(full=True) if any(w in v["value"] for v in e["bodyValues"].values())], 25)
        check(got and got[0]["from"][0]["email"] == "beka@example.org", f"{how}: it goes, from oneself", got and got[0]["from"]); check(not errors(), f"{how}: still no complaint", errors()); a.shot(f"answer-{n}-sent")
    a.quit()
sys.exit(kit.run([]))
