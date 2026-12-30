"""Somebody starts Fosta again while the last one is still ending (it waits up to 8 s for a letter on its way, a password, a sign-in: 486), from the menu or
with an address in the browser: a window comes, and the address is not forgotten.   RUN=ending_desk.py tests/app/closing.sh [part of a test's name]    Found by "chaos"."""
import json, os, re, sys
here = os.path.dirname(os.path.abspath(__file__))
names, sys.argv = sys.argv[1:], [sys.argv[0], "a_home"]
src = open(here + "/closing.py").read().split("\nnames = sys.argv[1:]")[0]
exec(compile(src, here + "/closing.py", "exec"))
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
with open(os.environ["DIR"] + "/pid") as f: SERVER = int(f.read())

def seen(s, what):
    try: return s.d.find(what)
    except Exception: return None
import moody as mm
kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "a_home"]
class Slow(mm.Ask):
    def do_GET(self, body=None):
        if body and b"EmailSubmission/set" in body and b'"create"' in body: self.server.sends += 1; time.sleep(self.server.hold)
        super().do_GET(body)
@test("486")
def the_window_goes_at_once():
    """A letter is being sent, the server needs 6 s for it, and Fosta is closed: the window is off the screen at once, though the program works on. Who starts it
    meanwhile, from the menu or with an address, gets a window with that letter in it"""
    d = mm.Moody(); d.RequestHandlerClass = Slow; d.sends, d.hold = 0, 0
    for by_bus in (True, False):
        for gap, args in ((1, ()), (1, ("mailto:beka@example.org?subject=Clicked",)), (4.5, ("mailto:beka@example.org?subject=Clicked",))):
            n = f"{'bus' if by_bus else 'socket'} {gap} {'address' if args else 'menu'}"; s = Screen(n.replace(" ", ""), tray=False); more = {} if by_bus else {"DBUS_SESSION_BUS_ADDRESS": "unix:path=/nonexistent"}
            try:
                s.p.send_signal(signal.SIGTERM); s.p.wait(10); f = s.d.path("data/fosta/accounts.json"); j = json.load(open(f))
                for x in j["accounts"]: x["url"] = re.sub(r"^\w+://[^/]*", d.base, x["url"])
                json.dump(j, open(f, "w")); s.p = s.d.fosta(**more); desk_until(s.d.windows, 10, "the window"); time.sleep(3); d.sends, d.hold = 0, 6
                subject = f"Slow {n}"; s.d.fosta(f"mailto:beka@example.org?subject={subject.replace(' ', '%20')}", **more).wait(8); time.sleep(1.2); s.type("still going"); time.sleep(1.5); s.ctrl_enter()
                if not check(until(lambda: d.sends, 20), f"{n}: the letter is on its way"): s.d.shot(f"{os.environ['SHOTS']}/desk-{n.replace(' ', '-')}-no.png"); continue
                t = time.time(); s.p.send_signal(signal.SIGTERM); went, ended_, q, came = None, None, None, None
                while time.time() - t < 20:
                    now = time.time() - t; w = s.d.windows()
                    if went is None and not w: went = now
                    if ended_ is None and s.p.poll() is not None: ended_ = now
                    if q is None and now >= gap: q = s.d.fosta(*args, **more); began = now; old = went is None and ended_ is None
                    if q and came is None and (went is not None or not old) and w: came = now
                    if ended_ is not None and (came is not None or q and q.poll() is not None and now > ended_ + 2): break
                    if now > 2 and went is None and ended_ is None and int(now * 10) % 20 == 0: s.d.shot(f"{os.environ['SHOTS']}/desk-{n.replace(' ', '-')}-meanwhile.png")
                    time.sleep(.02)
                time.sleep(1); s.d.shot(f"{os.environ['SHOTS']}/desk-{n.replace(' ', '-')}.png")
                note(f"{n}: the window left the screen after {went and round(went, 1)} s, the program ended after {ended_ and round(ended_, 1)} s; the second start at {began:.1f} s: a window at {came and round(came, 1)} s, its process {'goes on' if q.poll() is None else f'has ended with {q.returncode}'}; arrived {len(beka.emails(subject))}")
                check(went is not None and went < 1, f"{n}: the window is gone at once", went); check(came is not None, f"{n}: the second start brings a window")
            finally: d.hold = 0; s.end()

@test("486")
def the_keyring_asks():
    """A keyring that is locked and asks for its password first; an account is added, and Fosta is ended while that question stands there"""
    for takes, dismiss in ((2, False), (5, False), (30, False), (2, True)):
        for how in ("quit", "SIGTERM"):
            n = f"asks{takes}{dismiss}{how}"; d = Desk(os.environ["FOSTA"]); a = None
            try:
                d.ask("start_secrets()"); d.ask(f"setattr(G['secrets'], 'takes', {takes})"); d.ask(f"setattr(G['secrets'], 'dismiss', {dismiss})")
                asked = lambda: int(d.ask("G['secrets'].prompts"))
                def start():
                    os.environ["WRAP"] = f"env DBUS_SESSION_BUS_ADDRESS={d.env['DBUS_SESSION_BUS_ADDRESS']}"
                    try: return App(n)
                    finally: del os.environ["WRAP"]
                a = start(); a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter"); until(lambda: a.tell('expect "Use this server"')[0] or a.tell('expect "Your name"')[0], 20)
                if a.tell('expect "Use this server"')[0]: a.do("wait 900", 'click "Use this server"')
                until(lambda: a.tell('expect "Your name"')[0], 20); a.tell('click "Password" tab'); a.do("wait 100", 'click "Password" password', "type ana-secret"); was = asked(); a.do("key enter")
                if not until(lambda: asked() > was, 4) and a.tell('expect "Use this server"')[0]: a.do("wait 900", 'click "Use this server"')
                if not check(until(lambda: asked() > was, 20), f"{n}: the keyring asks"): a.shot(f"{n}-no"); a.kill(); continue
                t = time.time(); (a.quit() if how == "quit" else (a.p.send_signal(signal.SIGTERM), a.p.wait(40))); t = time.time() - t
                time.sleep(max(0, min(takes, 8) - t) + .5); have = d.ask("[i.attrs for i in G['secrets'].items.values()]"); d.ask("setattr(G['secrets'], 'takes', 0.05)"); d.ask("setattr(G['secrets'], 'dismiss', False)"); d.ask("G['secrets'].lock(True)")
                a = start(); ok = until(lambda: (m := a.model("none")["accounts"]) and m[0]["state"] == 0, 15); a.shot(n)
                note(f"the keyring's question takes {takes} s{', and is refused' if dismiss else ''}, {how}: ended after {t:.1f} s; in the keyring {have[:160]}; at the next start: {[(x['state'], x.get('error')) for x in a.model('none')['accounts']]}")
                check(t < 10, f"{n}: nobody waits for long", t)
                if takes < 8 and not dismiss: check(ok, f"{n}: signed in at the next start")
                a.quit()
            finally: a and a.p.poll() is None and a.kill(); d.end()

@test("486")
def logged_out():
    """The person logs out: the bus, the compositor and SIGTERM, in each order, while one letter is on its way and another one is being written"""
    d = mm.Moody(); d.RequestHandlerClass = Slow; d.sends, d.hold = 0, 0
    for i, order in enumerate((("bus", "screen", "TERM"), ("TERM", "screen", "bus"), ("screen", "TERM", "bus")) * int(os.environ.get("TIMES", 1))):
        n = "".join(x[0] for x in order) + str(i); s = Screen("out" + n, tray=False)
        try:
            s.p.send_signal(signal.SIGTERM); s.p.wait(10); f = s.d.path("data/fosta/accounts.json"); j = json.load(open(f))
            for x in j["accounts"]: x["url"] = re.sub(r"^\w+://[^/]*", d.base, x["url"])
            json.dump(j, open(f, "w")); s.p = s.d.fosta(); desk_until(s.d.windows, 10, "the window"); time.sleep(3); d.sends, d.hold = 0, 4
            s.d.fosta(f"mailto:beka@example.org?subject=Goes%20{n}").wait(8); time.sleep(1.2); s.type("still going"); time.sleep(1.5); s.ctrl_enter()
            if not check(until(lambda: d.sends, 20), f"{n}: the letter is on its way"): continue
            s.d.fosta(f"mailto:beka@example.org?subject=Written%20{n}").wait(8); time.sleep(.8); s.type("ochre lantern"); time.sleep(.05)
            names_ = {"screen": "sway", "bus": "dbus-daemon"}; t = time.time()
            for x in order: s.p.send_signal(signal.SIGTERM) if x == "TERM" else [os.killpg(p.pid, signal.SIGTERM) for p in s.d.running if p.args[0] == names_[x] and p.poll() is None]
            ok = until(lambda: s.p.poll() is not None, 15); took = time.time() - t; check(ok, f"{n}: it ends", s.p.poll()); d.hold = 0; time.sleep(4.5)
            print("    LOG 1: " + " | ".join(l.split(" ", 2)[-1][:90] for l in open(s.d.path("fosta.log"), errors="replace").read().splitlines()[-22:]), flush=True) if os.environ.get("TELL") else None
            home = s.d.dir; came = len(beka.emails(f"Goes {n}")); copies = lambda: [(e["id"], e["receivedAt"][14:19], str(e["messageId"])[2:60], len(body(e))) for e in ana.emails(f"Written {n}", full=True)]; first = copies()
            # In the same home: a copy of it counts as another computer, whose version of a draft is never thrown away
            for p in s.d.running:
                if p.poll() is None: p.kill(); p.wait()
            for x in os.listdir(s.d.path("run")):
                if x.startswith(("wayland-", "sway-ipc")): os.unlink(s.d.path("run/" + x))
            if os.path.exists(s.d.path("bus")): os.unlink(s.d.path("bus"))
            s.d.running = []; s.d.sway(); s.d.bus(); s.hands.kill(); s.hands.wait(); s.p = s.d.fosta(); desk_until(s.d.windows, 10, "the window"); time.sleep(6); s.new_hands()
            there = lambda: [body(e) for e in ana.emails(f"Written {n}", full=True)]; until(lambda: any("ochre lantern" in b for b in there()) or s.d.find("Letter", "entry"), 10); s.d.shot(f"{os.environ['SHOTS']}/out-{n}.png")
            time.sleep(10); last = copies(); note(f"{' then '.join(order)}: ended after {took:.1f} s; the letter arrived {came}, after the next start {len(beka.emails(f'Goes {n}'))}; the one being written lies on the server as {first} when Fosta has ended, and as {last} 16 s after the next start")
            check(len(beka.emails(f"Goes {n}")) == 1, f"{n}: what was on its way has arrived once"); check(any("ochre lantern" in b for b in there()) or letter_says(s, "ochre lantern"), f"{n}: what was written is there to its last letter", there()); check(len(last) < 2, f"{n}: and not twice", last)
        finally: d.hold = 0; s.end()

@test("486")
def screen_gone_same_home():
    """The compositor goes while one letter is on its way and another one is being written; it comes back, and Fosta is started in the same home: once among the drafts"""
    d = mm.Moody(); d.RequestHandlerClass = Slow; d.sends, d.hold = 0, 0; twice = 0; times = int(os.environ.get("TIMES", 6))
    s = Screen("same", tray=False)
    try:
        s.p.send_signal(signal.SIGTERM); s.p.wait(10); f = s.d.path("data/fosta/accounts.json"); j = json.load(open(f))
        for x in j["accounts"]: x["url"] = re.sub(r"^\w+://[^/]*", d.base, x["url"])
        json.dump(j, open(f, "w")); s.p = s.d.fosta(); desk_until(s.d.windows, 10, "the window")
        for i in range(times):
            going = i % 2 == 0; time.sleep(3); d.sends, d.hold = 0, 4 if going else 0
            if going:
                s.new_hands(); s.d.fosta(f"mailto:beka@example.org?subject=Same%20goes%20{i}").wait(8); time.sleep(1.2); s.type("still going"); time.sleep(1.5); s.ctrl_enter()
                if not check(until(lambda: d.sends, 20), f"{i}: the letter is on its way"): break
            else: s.new_hands()
            s.d.fosta(f"mailto:beka@example.org?subject=Same%20written%20{i}").wait(8); time.sleep(.8); s.type("ochre lantern"); time.sleep(.05)
            no_screen(s) if "no_screen" in globals() else os.killpg([p for p in s.d.running if p.args[0] == "sway"][-1].pid, signal.SIGKILL); until(lambda: s.p.poll() is not None, 15); s.hands.kill(); s.hands.wait(); d.hold = 0; time.sleep(4.5)
            copies = lambda: [(e["id"], e["receivedAt"][14:19], str(e["messageId"])[2:50]) for e in ana.emails(f"Same written {i}", full=True)]; first = copies(); new_screen(s); time.sleep(20); last = copies(); twice += len(last) > 1
            note(f"{'one on its way beside it' if going else 'alone'}: on the server when Fosta has ended {first}, 20 s after the next start {last}"); check(len(last) == 1, f"{i}: once among the drafts", len(last))
            s.new_hands(); s.type("\x1b"); time.sleep(1); s.hands.kill(); s.hands.wait()
        s.new_hands()
    finally: d.hold = 0; s.end()
    note(f"twice: {twice} of {times}")

sys.exit(kit.run(["a_home"] + (names or [f.__name__ for f, _ in kit.tests if f.__name__ != "a_home"])))
