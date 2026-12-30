"""407 with windows, a compositor, a tray and a keyring: a form that is open when the compositor dies, when the session ends it (SIGTERM), while its window is
in the tray, and one that waits for a keyring that is still locked.  RUN=audit/forms_ended.py tests/app/closing.sh"""
import os, signal, sys
here = os.path.dirname(os.path.abspath(__file__))
sys.argv = [sys.argv[0], "a_home"]
src = open(here + "/../closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src.replace("os.path.abspath(__file__)", repr(os.path.dirname(here) + "/closing.py")), "closing.py", "exec"))
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
os.makedirs(os.environ["SHOTS"], exist_ok=True)
def events(title): return [e for e in ana.ask("CalendarEvent/get", ids=None)["list"] if title in e.get("title", "")]
def entry(s, name): return next((n[2] for n in s.d.nodes() if n[1] == name), None)
def write(s, title):
    """The small form, then the large one, with notes"""
    s.d.press("Calendar"); time.sleep(.8); s.type("c"); time.sleep(.5); s.type(title); time.sleep(.3); s.d.press("More details", "button"); time.sleep(.8)
    s.d.at(s.d.owner, s.d.see("Notes", "entry")[4], "GrabFocus", None, "Component"); time.sleep(.3); s.type("words of the last second"); time.sleep(.05)
def back(s, title, what):
    got = until(lambda: entry(s, "Title") == title, 15); s.d.shot(os.environ["SHOTS"] + f"/ended-{what}.png")
    check(got, f"{what}: the form lies open again", [n[:3] for n in s.d.nodes()][:40]); check(entry(s, "Notes") == "words of the last second", f"{what}: with the words of the last second", entry(s, "Notes")); check(not events(title), f"{what}: and nothing is saved")

@test("407")
def compositor_dies_with_a_form():
    s = Screen("formdies", tray=False)
    try: write(s, "rowing"); screen_dies(s); new_screen(s); back(s, "rowing", "compositor")
    finally: s.end()

@test("407")
def session_ends():
    """SIGTERM as at a logout, with the window open and with it in the tray; nobody is asked, the program goes at once"""
    for n, tray in enumerate((False, True)):
        s = Screen(f"formends{n}")
        try:
            write(s, "sailing")
            if tray: s.d.close_window(); desk_until(lambda: not s.d.windows(), 5, "the window to go"); time.sleep(.5)
            t = time.time(); s.p.send_signal(signal.SIGTERM); check(until(lambda: s.p.poll() is not None, 10), "it ends"); check(time.time() - t < 5, "soon", time.time() - t)
            s.p = s.d.fosta(); desk_until(s.d.windows, 10, "the window"); back(s, "sailing", "tray" if tray else "logout")
        finally: s.end()

@test("407")
def keyring_locked():
    """After the login the keyring is still locked: the form stays on the disk, and comes when it is open"""
    s = Screen("formlock"); d = s.d
    try:
        d.ask("start_secrets()"); d.ask("secrets.lock(False)"); time.sleep(1)
        d.press("Settings"); d.press("Accounts", "page tab"); d.press("Move them to the keyring", "button"); file = d.path("data/fosta/secrets/store")
        check(until(lambda: not os.path.exists(file), 10), "the passwords and the key are in the keyring"); check(d.stop(s.p, 15) == 0, "it ends well")
        s.p = d.fosta(); desk_until(d.windows, 10, "the window"); time.sleep(3); write(s, "diving"); time.sleep(1.2); s.p.send_signal(signal.SIGKILL); s.p.wait(); check(len(kept(d.dir)) == 1, "it is kept", kept(d.dir))
        d.ask("setattr(secrets, 'dismiss', True)"); d.ask("secrets.lock(True)"); s.p = d.fosta(); desk_until(d.windows, 10, "the window"); time.sleep(6); d.shot(os.environ["SHOTS"] + "/ended-locked.png")
        check(entry(s, "Title") is None and len(kept(d.dir)) == 1, "locked: it waits on the disk", (entry(s, "Title"), kept(d.dir)))
        d.ask("setattr(secrets, 'dismiss', False)"); d.ask("secrets.lock(False)"); time.sleep(3)
        if d.find("Sign in again", "button"): d.press("Sign in again", "button")  # the mail waits for that, and the form for its calendar
        got = until(lambda: entry(s, "Title") == "diving", 25)
        if not got: # the program asks for the password instead, as its account was refused meanwhile: then it comes at the next start
            note("not in this run"); check(len(kept(d.dir)) == 1, "it still waits", kept(d.dir)); d.stop(s.p, 15); s.p = d.fosta(); desk_until(d.windows, 10, "the window"); got = until(lambda: entry(s, "Title") == "diving", 20)
        d.shot(os.environ["SHOTS"] + "/ended-unlocked.png"); check(got, "unlocked: here it is", [n[:3] for n in d.nodes()][:30])
    finally: s.end()
sys.exit(kit.run(["a_home"] + (os.environ["ONLY"].split() if "ONLY" in os.environ else [t[0].__name__ for t in kit.tests[1:]])))
