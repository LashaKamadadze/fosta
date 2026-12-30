"""Beside ending_desk.py: what goes on while the last Fosta still works on, without a window (488, 489): links clicked twice, a first one that hangs for good, the
icon in the tray, letters in windows of their own, a question that stands.   RUN=ending_beside.py tests/app/closing.sh [part of a test's name]    Found by "chaos"."""
import json, os, re, sys
here = os.path.dirname(os.path.abspath(__file__))
names, sys.argv = sys.argv[1:], [sys.argv[0], "a_home"]
src = open(here + "/closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src, here + "/closing.py", "exec"))
import moody as mm
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
class Slow(mm.Ask):
    def do_GET(self, body=None):
        if body and b"EmailSubmission/set" in body and b'"create"' in body: self.server.sends += 1; time.sleep(self.server.hold)
        super().do_GET(body)
d = mm.Moody(); d.RequestHandlerClass = Slow; d.sends, d.hold = 0, 0
SHOTS_ = os.environ["SHOTS"]
def begun(name, tray=False, **more):
    """Fosta on a desktop, its account behind the slow server"""
    s = Screen(name, tray=tray); s.p.send_signal(signal.SIGTERM); s.p.wait(10); f = s.d.path("data/fosta/accounts.json"); j = json.load(open(f))
    for x in j["accounts"]: x["url"] = re.sub(r"^\w+://[^/]*", d.base, x["url"])
    json.dump(j, open(f, "w")); s.p = s.d.fosta(**more); desk_until(s.d.windows, 10, "the window"); time.sleep(3); s.more = more
    if tray: desk_until(lambda: s.d.ask("len(watcher.items)") != "0", 5, "the tray"); s.d.ask("item.open(watcher.items[-1])")
    return s
def sending(s, subject, hold=6):
    d.sends, d.hold = 0, hold; s.d.fosta(f"mailto:beka@example.org?subject={subject.replace(' ', '%20')}", **s.more).wait(8); time.sleep(1.2); s.type("still going"); time.sleep(1.2); s.ctrl_enter()
    return check(until(lambda: d.sends, 20), f"{subject}: it is on its way")
def link(s, word): return s.d.fosta(f"mailto:beka@example.org?subject={word}", **s.more)
def on_screen(s, word): return any(word in str(x) for n in s.d.nodes() for x in n[1:3]) # a name, or what stands in a field
def alive(ps): return [p for p in ps if p.poll() is None]
def in_log(s, word):
    with open(s.d.path("fosta.log"), errors="replace") as f: return word in f.read()
def watch(s, seconds, until_, what=()):
    """What is on the screen, moment by moment"""
    t, seen = time.time(), []
    while time.time() - t < seconds:
        w = (len(s.d.windows()), s.p.poll() is None, *[f() for f in what])
        if not seen or seen[-1][1] != w: seen.append((round(time.time() - t, 1), w))
        if until_(w): break
        time.sleep(.02)
    return seen

@test("489")
def two_links():
    """Two links are clicked while the last one still ends, or one and the menu: both letters are open afterwards, in one Fosta"""
    for bus in (True, False):
        for gaps, words in (((1, 1.6), ("Apple", "Berry")), ((1, 5.5), ("Cherry", "Date")), ((1, 1.05, 1.1), ("Elder", "Fig", "Grape"))):
            n = f"{'bus' if bus else 'socket'} {'+'.join(words)}"; s = begun(n.replace(" ", "").replace("+", ""), **({} if bus else {"DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent"}))
            try:
                if not sending(s, f"Going {words[0]}{int(bus)}"): continue
                t = time.time(); s.p.send_signal(signal.SIGTERM); ps = []
                for g, w in zip(gaps, words): time.sleep(max(0, g - (time.time() - t))); ps.append(link(s, w))
                until(s.d.windows, 20); w_at = time.time() - t; until(lambda: len(alive(ps)) == 1, 25); done = time.time() - t; time.sleep(2.5); s.d.shot(f"{SHOTS_}/two-{n.replace(' ', '-').replace('+', '-')}.png")
                have = [w for w in words if any(w in str(e["subject"]) for e in ana.emails(box=ana.box(role="drafts")["id"]))]; shown = [w for w in words if bus and on_screen(s, w)] if bus else None
                note(f"{n}: a window after {w_at:.1f} s, one process left after {done:.1f} s; letters open: {shown}; windows {s.d.windows()}; processes {[p.poll() for p in ps]}")
                if bus: check(shown == list(words), f"{n}: every letter that was clicked is open", shown)
                check(len(alive(ps)) == 1, f"{n}: one Fosta", [p.poll() for p in ps])
            finally: d.hold = 0; s.end()

def kept_letters(s, word): # the letters with this subject that lie open: each stands once by its subject, in a field or on a tab
    return [n for n in s.d.nodes() if n[0] in ("text", "page tab", "entry") and any(word == str(x) for x in n[1:3])]
@test("489", "503")
def hangs_for_good():
    """The first one does not answer, and keeps its name: how long the second waits, and what it says"""
    for bus in (True, False):
        s = begun(f"hangs{int(bus)}", **({} if bus else {"DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent"}))
        try:
            os.kill(s.p.pid, signal.SIGSTOP); size = os.path.getsize(s.d.path("fosta.log")); t = time.time(); q = link(s, "Lost"); ended_ = until(lambda: q.poll() is not None, 40) ; took = time.time() - t
            with open(s.d.path("fosta.log"), errors="replace") as f: f.seek(size); said = f.read()
            told = s.d.ask("notes[-1:] if 'notes' in globals() else 'no notes'") if bus else "-"
            note(f"{'bus' if bus else 'socket'}: the second gives up after {took:.1f} s with {q.poll()}; it writes {said[-300:]!r}; notification {str(told)[:200]}"); s.d.shot(f"{SHOTS_}/hangs-{int(bus)}.png")
            check(ended_ and took < 20 and q.poll() == 1 and "does not answer" in said, f"{'bus' if bus else 'socket'}: the second one says that the first does not answer, and ends", (took, q.poll(), said[-200:]))
            os.kill(s.p.pid, signal.SIGCONT); until(lambda: len(kept_letters(s, "Lost")) > 0, 12 if bus else 4); time.sleep(2); n = len(kept_letters(s, "Lost")); bus and check(n == 1, "awake again it opens the letter, and only once", n); s.d.shot(f"{SHOTS_}/hangs-{int(bus)}-back.png"); back = bus and on_screen(s, "Lost"); note(f"when it comes back the letter is {'open' if back else 'not to be seen' if bus else 'see the picture'}")
        finally:
            try: os.kill(s.p.pid, signal.SIGCONT)
            except ProcessLookupError: pass
            s.end()

@test("488")
def tray_and_windows():
    """Quit in the tray, with a letter in a window of its own and one on its way: windows and icon go at once, and a second start gets a window and an icon"""
    s = begun("tray", tray=True)
    try:
        if not sending(s, "Going tray", 7): return
        s.d.fosta("mailto:beka@example.org?subject=Own%20window", **s.more).wait(8); time.sleep(1); s.d.press("Open in a new window"); time.sleep(1); check(len(s.d.windows()) == 2, "a letter in a window of its own", s.d.windows()); s.type("lantern"); time.sleep(.1)
        name = s.d.ask("watcher.items[-1]"); there = lambda: s.d.has(name); check(there(), "the icon is there", name)
        s.d.ask("item.menu.call_event(5, 'clicked', Variant('i', 0), 0)"); seen = watch(s, 3, lambda w: w[0] == 0 and not w[2], (there,)); note(f"(seconds, (windows, program there, icon there)): {seen}"); check(seen[-1][0] < 1 and seen[-1][1] == (0, True, False), "windows and icon are gone at once, and the program works on", seen)
        q = link(s, "Afterwards"); check(until(s.d.windows, 15), "a second start brings a window"); check(until(lambda: on_screen(s, "Afterwards"), 8), "with its letter"); check(until(lambda: s.d.ask("len(watcher.items)") != "1" and s.d.has(s.d.ask("watcher.items[-1]")), 8), "and a new icon", s.d.ask("watcher.items")); time.sleep(1); s.d.shot(f"{SHOTS_}/tray-again.png")
        check(until(lambda: on_screen(s, "Own window") or any("lantern" in body(e) for e in ana.emails("Own window", full=True)), 8), "the letter from the window of its own is not lost"); s.p = q
    finally: d.hold = 0; s.end()

@test("488", "407")
def a_question_stands():
    """'Leave without saving?' stands there: a second start, SIGTERM, and the answer, each with a letter on its way"""
    for what in ("second start", "SIGTERM", "answered", "answered, and a link at once"):
        s = begun("asks" + re.sub("[^a-z]", "", what), tray=True)
        try:
            s.d.press("Calendar", "button"); time.sleep(.6); s.d.press("New event"); time.sleep(.6)
            if s.d.find("More details", "button"): s.d.press("More details"); time.sleep(.5)
            s.type("dinner"); time.sleep(.5); s.d.ask("item.menu.call_event(5, 'clicked', Variant('i', 0), 0)"); time.sleep(1); yes = s.d.find("Leave", "button"); s.d.shot(f"{SHOTS_}/asks-{what.replace(' ', '-').replace(',', '')}.png")
            if not check(yes, f"{what}: it asks", [x[:2] for x in s.d.nodes()][-8:]): continue
            if what == "second start":
                q = link(s, "Meanwhile"); q.wait(20); time.sleep(1.5); s.d.shot(f"{SHOTS_}/asks-link.png"); check(q.returncode == 0 and s.p.poll() is None, "it goes on"); check(s.d.find("Leave", "button") or on_screen(s, "Meanwhile"), "question or letter are to be seen", [x[:2] for x in s.d.nodes()][-12:])
                note(f"after the link: question {bool(s.d.find('Leave', 'button'))}, letter {bool(on_screen(s, 'Meanwhile'))}"); s.d.press("Keep editing", "button"); time.sleep(.8); s.d.shot(f"{SHOTS_}/asks-kept.png"); event = on_screen(s, "dinner"); note(f"after Keep editing: event {event}, letter {on_screen(s, chr(77) + "eanwhile")}"); check(event, "what was written in the event is there"); s.type("\x1b"); time.sleep(.6); s.d.find("Leave", "button") and s.d.press("Leave", "button"); check(until(lambda: on_screen(s, "Meanwhile"), 5), "and behind it the letter that was clicked")
            elif what == "SIGTERM": t = time.time(); s.p.send_signal(signal.SIGTERM); check(until(lambda: not s.d.windows(), 5, .02), f"{what}: the window goes"); check(until(lambda: s.p.poll() is not None, 10), f"{what}: it ends"); note(f"{what}: ended after {time.time() - t:.1f} s, {s.p.poll()}")
            else:
                t = time.time(); s.d.press("Leave", "button"); q = link(s, "Quickly") if "link" in what else None; seen = watch(s, 5, lambda w: not w[1]); note(f"{what}: (seconds, (windows, program there)): {seen}, {s.p.poll()}")
                if q: check(until(s.d.windows, 20) and until(lambda: on_screen(s, "Quickly"), 8), f"{what}: the link brings its letter", (q.poll(), s.d.windows())); s.d.shot(f"{SHOTS_}/asks-quickly.png")
                else: check(until(lambda: s.p.poll() is not None, 10), f"{what}: it ends")
        finally: d.hold = 0; s.end()

sys.exit(kit.run(["a_home"] + (names or [f.__name__ for f, _ in kit.tests if f.__name__ != "a_home"])))
