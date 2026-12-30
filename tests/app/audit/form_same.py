"""407, beside it: a new event that has the name and the time of one that is there already (two people, the same lunch; a copy), with notes, a place and a guest: after a
sudden end it comes back like any other, for none of that is in the event that is there.   RUN=../audit/form_same.py tests/app/withdraw.sh"""
import os, sys
live = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"); sys.path.insert(0, live); sys.argv[1:] = []
exec(compile(open(live + "/forms.py").read().split("\nnames = sys.argv[1:]")[0], live + "/forms.py", "exec"))
import kit
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "begins"]
@test("407")
def the_same_name_and_time():
    for k, (there, mine) in enumerate(((True, "words"), (True, "none"), (False, "words"))):
        t = f"Lunch{k}"
        if there: large(f"{t} tomorrow 13:00"); app[0].do('click "Create" button', "wait 700"); same(lambda: len(events(title=t)), 1, f"{t}: one is there")
        large(f"{t} tomorrow 13:00"); a = app[0]
        if mine == "words": a.do('click "Place" text', "type Mtatsminda", 'click "Notes" text', "type Ask him for the seventeen signatures")
        a.do("wait 1200"); was = form(); n = len(kept()); a.shot(f"same-{k}-was"); ends("kill"); start(); back = until(lambda: "Title" in fields(), 15); app[0].shot(f"same-{k}")
        note(f"{t}: another of this name and time was there {there}, mine had {mine}: kept {n}, came back {bool(back)}, fields {form() if back else None}, still kept {len(kept())}, on the server {len(events(title=t))}")
        if mine == "words": check(back and form().get("Notes") == was.get("Notes"), f"{t}: what was written is back", (was, form() if back else None))
        away()
@test("407")
def a_key_meant_for_a_letter():
    """After the sudden end one begins a letter at once; the form of a meeting comes back over it, and the Ctrl+Enter that was to send the letter comes a moment later"""
    a, t = app[0], "Council"; large(f"{t} tomorrow 15:00"); a.do('click "Guests" text', "type beka@example.org,", "wait 1200"); ends("kill"); app[0] = a = App("one")
    a.do("cmd compose", "wait 100", "type dato@example.org", "key enter", 'click "Subject"', "type A letter", 'click "Letter" text', "type words"); until(lambda: "Title" in fields(), 15, .02); a.do("key ctrl+enter", "wait 1500"); a.shot("same-key")
    time.sleep(5); note(f"events {len(events(title=t))}, beka has {[x['subject'] for x in beka.emails() if t in x['subject']]}, letters open {[w['subject'] for w in json.loads(a.tell('writing')[1])]}, dato has {[x['subject'] for x in dato.emails()]}")
    check(not events(title=t) and not [x for x in beka.emails() if t in x["subject"]], "nobody is invited by a key that was pressed for something else", [x["subject"] for x in beka.emails()])
sys.exit(kit.run([]))
