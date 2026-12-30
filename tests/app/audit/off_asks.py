"""379 against the server: an answer to an encrypted letter, and Encrypt switched off. Nothing of it lies there before the question is answered with yes.
  RUN=../audit/off_asks.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.argv[1:] = []
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
import desks, kit, posting, sealed_doubt
from kit import *
from desks import ana, beka, body
from sealed_doubt import keys
from withdraw import on_its_disk
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_computers"]
WAYS = (("reply", ("key r",)), ("reply to a word", ("dclick", 'click "Reply to the selection" button')), ("forward", ("key f",)))
@test("379")
def it_asks_first():
    d = posting.A; keys(d); Q = 'expect "Turn Encrypt off?" heading'
    for k, (way, steps) in enumerate(WAYS):
        s, secret, w = f"Under seal {k}", f"zebra{k}secret", f"mine{k}words"
        d.do("cmd compose", "wait 250", "type ana@example.org", "key enter", 'click "Subject"', f"type {s}", 'click "More"', 'click "Sign and encrypt" menuitem', "wait 150", 'click "Encrypt" switch', "key esc", "wait 150", 'click "Letter" text', f"type {secret}", "key ctrl+enter")
        if os.environ.get("STALWART_IS", "0").startswith("0"): # 0.15 passes over a letter to oneself while the one sent, with the same Message-ID, lies in Sent: that one goes, and it is handed in once more
            until(lambda: ana.where(s) == ["sent"], 40); d.quiet(20); raw = ana.source(s); ana.ask("Email/set", destroy=[ana.email(s)["id"]]); deliver("ana", s, raw=raw, mail_from="ana@example.org")
        got = until(lambda: "inbox" in [x.lower() for x in ana.where(s) or []], 40); d.quiet(20); posting.reset()
        if not check(got and not on_its_disk(secret), f"{way}: an encrypted letter lies in the inbox", ana.where(s)): d.a.shot(f"off-{k}-none"); continue
        d.do("cmd go-inbox", "wait 400"); check(any(d.tell(f'click "{who}, {s}" listitem')[0] for who in ("Me", "To ana@example.org")), f"{way}: it is opened"); d.tell("wait 1500"); d.a.shot(f"off-{k}-read")
        for c in steps:
            if c == "dclick": next((y for y in (418, *range(280, 460, 8)) if d.tell(f"dclick 740 {y}") and d.tell("wait 300") and d.tell('expect "Reply to the selection" button')[0]), None) # alone in its conversation it stands higher
            else: d.tell(c)
            d.tell("wait 500")
        if way == "forward": d.tell("type beka@example.org,")
        d.tell('click "Letter" text'); d.tell(f"type {w}"); d.tell("wait 300"); x = [v for v in d.writing() if w in v["text"]]
        if not check(x and x[0]["encrypt"], f"{way}: Encrypt is on by itself", d.writing()): d.a.shot(f"off-{k}-open"); posting.reset(); continue
        note(f"{way}: the words of the letter stand in it: {secret in str(x)}")
        there = lambda: [q for q in (w, secret) if on_its_disk(q)]; time.sleep(3); check(not there(), f"{way}: written, and nothing of it there", there())
        switch = ('click "More"', 'click "Sign and encrypt" menuitem', "wait 200", 'click "Encrypt" switch', "wait 200"); [d.tell(c) for c in switch]
        check(d.tell(Q)[0], f"{way}: it asks"); d.a.shot(f"off-{k}-asked"); time.sleep(6); check(not there(), f"{way}: six seconds with the question open, nothing there", there())
        d.tell("key esc"); d.tell("wait 200"); d.a.shot(f"off-{k}-no"); time.sleep(4); x = [v for v in d.writing() if w in v["text"]]; check(x and x[0]["encrypt"] and not there(), f"{way}: Esc keeps it encrypted, nothing there", (x and x[0]["encrypt"], there()))
        sheet = d.tell('expect "Encrypt" switch')[0]; [d.tell(c) for c in (switch[3:] if sheet else switch)]; check(d.tell(Q)[0], f"{way}: it asks again"); d.tell('click "Turn it off" button'); d.tell("wait 200"); d.tell("key esc"); d.a.shot(f"off-{k}-yes")
        check(until(lambda: w in there(), 15), f"{way}: after yes it is an ordinary draft there (so the look above can see)", there()); time.sleep(2); note(f"{way}: there after yes: {there()}"); posting.reset()
sys.exit(kit.run([]))
