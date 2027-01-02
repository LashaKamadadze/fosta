"""In front of the server stands something that closes the connection behind every answer. Nothing can be tied to a connection then, so each order says that it is only for the mailbox that
was looked at (ifInState). Stalwart 0.15 heeds that for letters and mailboxes, 1.3 for events and cards, too; what it does not heed for waits, and that is said. Files wait as well.
When the connection stays open again, all that waited goes.   RUN=closes.py tests/app/withdraw.sh [part of a test's name]"""
import sys
sys.dont_write_bytecode = True
import moody as mm
from moody import *
app = mm.app
NEW = os.environ.get("STALWART_IS", "0") == "1"
def says(): return " ".join(str(x.get("error") or "") for x in app[0].model("none")["accounts"])
def events(t): return [e for e in ana.ask("CalendarEvent/get", ids=None)["list"] if e.get("title", "").startswith(t)]

@test("closes")
def letters():
    """A star, a move, a deletion, a draft, a letter, one for later and its end: all of it is done, once"""
    a = app[0]; mm.moody.closes = True; mm.moody.set(""); a.do("key ctrl+r"); check(steady(90), "it works with such a server")
    a.do("size 1500 2600 1", "cmd go-all", "wait 300", 'click "Outside, Own 3" listitem', "wait 200", "cmd star", "wait 200", 'click "Outside, Own 4" listitem', "wait 200", "cmd archive", "wait 200")
    check(until(lambda: "$flagged" in ana.keywords("Own 3"), 30), "starred"); check(until(lambda: "rchive" in str(ana.where("Own 4")), 30), "archived", ana.where("Own 4"))
    letter("Goes all the same", "Withoutfile", True); check(until(lambda: len(gone("Goes all the same")) == 1, 60), "a letter goes", len(gone("Goes all the same")))
    letter("A draft there", "Draftwords", False); check(until(lambda: len(drafts("A draft there")) == 1, 60), "a draft is saved", len(drafts("A draft there")))
    a.do('do send "For later" beka@example.org later 9000'); check(until(lambda: "cheduled" in str(ana.where("For later")), 40), "one for later lies there", ana.where("For later")); check(a.quiet(60), "quiet")
    time.sleep(3); check(len(gone("Goes all the same")) == 1 and len(ana.emails("Goes all the same")) == 1, "once, and there is no second copy", (len(gone("Goes all the same")), len(ana.emails("Goes all the same"))))
    check("closes the connection" not in says(), "and there is nothing to say", says())

@test("closes")
def what_waits():
    """An event: 1.3 heeds the condition, 0.15 does not, and it waits and says why. A letter with a file waits at both. Then the connections stay open, and both arrive, once"""
    mm.moody.closes = True; mm.moody.set(""); a = app[0]; a.do("key ctrl+r"); check(a.quiet(90), "connected"); at = int(time.time()) // 3600 * 3600 + 86400; a.do(f'do event-new "Closed event" {at} 60')
    if NEW: check(until(lambda: len(events("Closed event")) == 1, 40), "the event is there", len(events("Closed event")))
    else: check(until(lambda: "closes the connection" in says(), 40) and not events("Closed event"), "it waits, and that is said", (says(), len(events("Closed event")))); a.shot("closes-waits")
    letter("With a picture", "Picturewords", True, picture=True)
    check(until(lambda: "closes the connection" in says(), 60) and not gone("With a picture"), "the letter with a file waits, and that is said", says()); a.shot("closes-file")
    mm.moody.closes = False; mm.moody.set(""); a.do("key ctrl+r")
    check(until(lambda: len(gone("With a picture")) == 1, 120), "it arrives when the connection stays", (len(gone("With a picture")), a.model("none")["outbox"], says())); a.shot("closes-end"); check(until(lambda: len(events("Closed event")) == 1, 90), "and the event", len(events("Closed event")))
    time.sleep(3); check(len(gone("With a picture")) == 1 and len(events("Closed event")) == 1, "each once"); check(a.quiet(90) and until(lambda: "closes the connection" not in says(), 20), "and nothing is said any more", (says(), a.model("none")["accounts"], a.model("none")["outbox"], a.quiet(5)))

if __name__ == "__main__":
    names = sys.argv[1:]
    code = kit.run(["begins"] + (names or ["letters", "what_waits"]))
    world.end(); sys.exit(code)
