"""491 and 425: an event of our own with a guest comes out of a file, is taken back and done again: the guest hears of none of it. The same with an event that is moved into
the calendar of another account of ours.   RUN=../audit/file_again.py tests/app/withdraw.sh"""
import os, sys
live = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"); sys.path.insert(0, live); sys.argv[1:] = []
exec(compile(open(live + "/invites.py").read().split("\nnames = sys.argv[1:]")[0], live + "/invites.py", "exec"))
import kit
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "begins"]
@test("491")
def out_of_a_file():
    a = app[0]; day = time.strftime("%Y%m%d", time.gmtime(SOON)); f = DIR + "/one.ics"
    open(f, "w", newline="").write(f"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:again-1\r\nDTSTAMP:20261220T000000Z\r\nDTSTART:{day}T110000Z\r\nDTEND:{day}T113000Z\r\nSUMMARY:Archived talk\r\nORGANIZER:mailto:ana@example.org\r\nATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:beka@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
    a.tell("key esc"); planner(); a.do(f"drop 700 500 {f}", "wait 1500"); t = "Archived talk"; same(lambda: len(events(ana, t)), 1, "it is there"); hears(beka, t, [], "out of a file")
    a.tell("key esc"); a.do("wait 300", "key ctrl+z"); same(lambda: len(events(ana, t)), 0, "taken back"); hears(beka, t, [], "taken back")
    a.do("wait 300", "key ctrl+shift+z"); same(lambda: len(events(ana, t)), 1, "done again"); a.shot("again-redo"); hears(beka, t, [], "done again")
@test("491")
def to_the_other_account():
    a = app[0]; a.do("cmd settings", "wait 300", 'click "Accounts" tab', "wait 300", 'click "Add an account" button', "wait 400"); sign_in(a, "dato"); becomes(lambda: seen("Open the inbox"), "dato is in as well", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500"); a.tell("key esc")
    until(lambda: len({c["account"] for c in a.json("calendar")["calendars"]}) > 1, 20); cals = a.json("calendar")["calendars"]; first = a.model("none")["accounts"][0]["id"]; hers = next(c["name"] for c in cals if c["account"] == first and c["default"]) if any(c.get("default") and c["account"] == first for c in cals) else next(c["name"] for c in cals if c["account"] == first); his = next(c["name"] for c in cals if c["account"] != first)
    t = "Moving day"; large(f"{t} tomorrow 12:00"); guest("beka"); button("Send invitations"); hears(beka, t, ["Invitation"], "new"); note(f"calendars {hers!r}, {his!r}")
    edit(t); a.shot("moved-0"); a.do("scroll 650 600 0 3000", "wait 500"); a.shot("moved-0b"); a.tell(f'click "{hers}" combobox') if a.tell(f'expect "{hers}" combobox')[0] else a.tell(f'click "{hers}"'); a.do("wait 400"); a.shot("moved-1"); ok = a.tell(f'click "{his}" menuitem')[0] or a.tell(f'click "{his}"')[0]; a.do("wait 400"); a.shot("moved-2")
    label = [x for x in ("Save", "Save and tell the guests", "Send invitations") if seen(x, "button")]; why = [x for x in ("These guests have not been invited yet.", "Guests are not told") if seen(x)]; had = len(letters(beka, t)); button(label[0]) if label else None; time.sleep(8)
    note(f"moved {ok}: the button says {label}, beside it {why}; ana has {len(events(ana, t))}, dato has {len(events(dato, t))}, organiser {organiser(ana, t) + organiser(dato, t)}; beka hears then {letters(beka, t)[had:]}, and has {[(e.get('status'), e['start']) for e in events(beka, t)]}"); a.shot("moved-3")
    check(len(events(dato, t)) == 1 and not events(ana, t), "it lies in the other calendar"); check(not [x for x in letters(beka, t)[had:] if x.startswith("Cancel")] and not all(e.get("status") == "cancelled" for e in events(beka, t)), "beka is not told that it is off", (letters(beka, t)[had:], events(beka, t)))
sys.exit(kit.run([]))
