"""482 on a server: a paragraph that one quotes oneself, between formatted words, alone and above somebody's letter that is answered: kept, closed, opened, sent. Its
formatting stays, in the plain part the line has its sign, and what the other one wrote stays apart.   RUN=../audit/own_quote.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, posting
from kit import *
from desks import ana, beka, body
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
@test("482")
def formatted_around_it():
    d = posting.A; deliver("ana", "Asked", text="<p>HERSONE <i>x</i></p><p>HERSTWO</p>", headers={"Content-Type": "text/html; charset=utf-8"}, frm="Beka Test <beka@example.org>", mail_from="beka@example.org"); until(lambda: d.a.email("Asked"), 20)
    for how in ("new", "answer"):
        for reopened in (False, True):
            s = f"Own {how} {reopened}" if how == "new" else "Re: Asked"; k = f"{how}{'again' if reopened else 'once'}"
            if how == "new": d.do("cmd compose", "wait 250", "type beka@example.org", "key enter", 'click "Subject"', f"type {s}")
            else: d.do("cmd go-inbox", "wait 300"); d.tell('click "Beka Test, Asked" listitem') if d.tell('expect "Beka Test, Asked" listitem')[0] else d.tell('click "Beka, me, Asked" listitem'); d.do("wait 600", "key r", "wait 500")
            d.do('click "Letter" text', f"type {k}plain ", "key ctrl+b", "type boldword", "key ctrl+b", "key enter", "type > quotedline", "key enter", "key enter", "type behindit", "wait 1800"); d.quiet(); d.a.shot("own-" + k)
            if reopened: d.tell("key esc"); d.tell("wait 800"); e = d.open(f"{k}plain"); check(e, f"{k}: it opens again"); d.tell("wait 800"); d.a.shot("own-" + k + "-again")
            before = {e["id"] for e in beka.emails()}; d.tell("key ctrl+enter"); d.tell("wait 300"); d.tell('click "Send anyway" button'); got = until(lambda: [e for e in beka.emails(full=True) if e["id"] not in before and f"{k}plain" in body(e)], 25)
            if not check(got, f"{k}: it arrives", d.writing()): continue
            parts = {p["type"]: got[0]["bodyValues"][p["partId"]]["value"] for p in got[0]["textBody"] + got[0]["htmlBody"] if p["partId"] in got[0]["bodyValues"]}; h, t = parts.get("text/html", ""), parts.get("text/plain", "")
            own, his = (h.split('class="fosta-quote"') + [""])[:2]; note(f"{k}: plain {t[:150]!r}; own part {own[:330]!r}")
            check("<b>boldword</b>" in own or "font-weight" in own, f"{k}: bold stays", own[:400]); check("<blockquote" in own and "quotedline" in own, f"{k}: the quoted paragraph stays one", own[:400]); check("> quotedline" in t, f"{k}: in the plain part it has its sign", t[:200]); check("\n> behindit" not in t and "behindit" in own, f"{k}: what stands behind it is not quoted", t[:200])
            check("HERS" not in own and (how == "new" or "HERSONE" in his), f"{k}: his words stay apart", (own[-200:], his[:200])); posting.reset()
code = kit.run([])
for d in (posting.A, posting.B):
    if d and d.a and d.alive(): d.quit()
sys.exit(code)
