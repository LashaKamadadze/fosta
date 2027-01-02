"""N02: the desktop names a proxy, and there is a way past it that works. It is watched, so that nobody can take it unseen: a portal that hangs, dies, comes late or
says nonsense, a setting that changes while connections are open, a proxy that dies with a letter in its hands. Nothing goes past a proxy, nothing goes twice, and
the window never stands still. Each test makes its surroundings itself, so one can run alone.
  RUN=proxy_past.py, by tests/app/proxy_past.sh"""
import json, os, shutil, socket, subprocess, sys, threading, time
sys.dont_write_bytecode = True
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
TINY = os.environ["SYS_TINYPROXY"]; OUT = "10.77.0.1"
def sh(*c): subprocess.run(c, check=True)
past, moved, ended = [], [], {}   # connections that came straight to the server; (time, bytes, which connection, the first five) of what the program said over them; and when it was over
def straight():
    s = socket.create_server((OUT, 443), backlog=50)
    def pump(a, b, mine, which):
        try:
            while True:
                d = a.recv(65536)
                if not d: break
                if mine: moved.append((time.time(), len(d), which, d[:5]))
                b.sendall(d)
        except OSError: pass
        if mine: ended[which] = time.time()
        for x in (a, b):
            try: x.shutdown(socket.SHUT_RDWR)
            except OSError: pass
    def loop():
        while True:
            c, w = s.accept(); past.append((time.time(), w)); o = socket.create_connection(("127.0.0.1", 443))
            threading.Thread(target=pump, args=(c, o, True, w), daemon=True).start(); threading.Thread(target=pump, args=(o, c, False, w), daemon=True).start()
    threading.Thread(target=loop, daemon=True).start()
def networks():
    h = f"{DIR}/hosts-inside"; shutil.copy("/etc/hosts", h); open(h, "a").write(f"{OUT} mail.example.org example.org jmap.example.org\n")
    open("/etc/hosts", "a").write("127.0.0.1 mail.example.org example.org\n")
    p = subprocess.Popen(["unshare", "-nm", "sh", "-c", f"ip link set lo up; mount --bind {h} /etc/hosts; echo up; exec sleep infinity"], stdout=subprocess.PIPE); p.stdout.readline()
    sh("ip", "link", "add", "out", "type", "veth", "peer", "name", "in", "netns", str(p.pid))
    i = ["nsenter", f"--net=/proc/{p.pid}/ns/net", f"--mount=/proc/{p.pid}/ns/mnt"]
    sh("ip", "addr", "add", OUT + "/24", "dev", "out"); sh("ip", "link", "set", "out", "up"); sh(*i, "ip", "addr", "add", "10.77.0.2/24", "dev", "in"); sh(*i, "ip", "link", "set", "in", "up")
    return i
class Proxy:
    def __init__(s, port, who=None):
        s.port, s.dir = port, f"{DIR}/tiny-{port}"; os.makedirs(s.dir, exist_ok=True); s.log = s.dir + "/log"
        open(s.dir + "/conf", "w").write(f'Port {port}\nListen {OUT}\nTimeout 600\nLogFile "{s.log}"\nLogLevel Connect\nMaxClients 100\nAllow 10.77.0.0/24\nConnectPort 443\n' + (f"BasicAuth {who[0]} {who[1]}\n" if who else "")); s.start()
    def start(s): s.p = subprocess.Popen([TINY + "/bin/tinyproxy", "-d", "-c", s.dir + "/conf"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); until(lambda: socket.socket().connect_ex((OUT, s.port)) == 0, 10)
    def stop(s): s.p.kill(); s.p.wait()
    def n(s): return open(s.log, errors="replace").read().count("CONNECT ") if os.path.exists(s.log) else 0
    url = property(lambda s: f"http://{OUT}:{s.port}")
PORTAL = r'''
import asyncio, json, sys
from dbus_next.aio import MessageBus
from dbus_next import Message, MessageType
async def main():
    bus = await MessageBus().connect()
    async def answer(m, w):
        await asyncio.sleep(w.get("late", 0))
        if w.get("error"): r = Message.new_error(m, "org.freedesktop.portal.Error.Failed", "broken")
        else: r = Message.new_method_return(m, w.get("sig", "as"), [w["ways"]])
        await bus.send(r)
    def on(m):
        if m.message_type == MessageType.METHOD_CALL and m.member == "Lookup":
            w = json.load(open(sys.argv[1])); open(sys.argv[2], "a").write(m.body[0] + "\n")
            if not w.get("hang"): asyncio.ensure_future(answer(m, w))
            return True
    bus.add_message_handler(on)
    await bus.request_name("org.freedesktop.portal.Desktop"); print("up", flush=True); await asyncio.Future()
asyncio.run(main())
'''
class Desk:
    def __init__(s, name):
        s.d = f"{DIR}/{name}"; os.makedirs(s.d); s.addr = f"unix:path={s.d}/bus"; s.m = None
        open(s.d + "/bus.conf", "w").write(f'<busconfig><type>session</type><listen>{s.addr}</listen><policy context="default"><allow send_destination="*"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>')
        s.b = subprocess.Popen([os.environ.get("SYS_DBUS") or shutil.which("dbus-daemon"), f"--config-file={s.d}/bus.conf", "--nofork"]); until(lambda: os.path.exists(s.d + "/bus"), 5)
        open(s.d + "/portal.py", "w").write(PORTAL)
    def says(s, **w): w.setdefault("ways", ["direct://"]); open(s.d + "/w.new", "w").write(json.dumps(w)); os.rename(s.d + "/w.new", s.d + "/w")
    def up(s): s.m = subprocess.Popen([os.environ["SYS_PYTHON"], "-I", s.d + "/portal.py", s.d + "/w", s.d + "/asked"], stdout=subprocess.PIPE, env={**os.environ, "DBUS_SESSION_BUS_ADDRESS": s.addr}); s.m.stdout.readline()
    def down(s):
        if s.m: s.m.kill(); s.m.wait(); s.m = None
    def asked(s): return len(open(s.d + "/asked").read().split()) if os.path.exists(s.d + "/asked") else 0
    def end(s): s.down(); s.b.kill(); s.b.wait()
inside = []
def app(home, desk, **more):
    env = {"WRAP": " ".join(inside), "APP_BUS": desk.addr, **more}; os.environ.update(env)
    try: return App(home, size="1280x1000")
    finally:
        for k in env: os.environ.pop(k, None)
class Pulse: # does the window ever stand still? asks it all the time, from this thread only
    def __init__(s, a): s.a, s.worst = a, 0
    def watch(s, fn, seconds):
        end = time.time() + seconds
        while time.time() < end:
            t = time.time(); s.a.tell("count"); s.worst = max(s.worst, time.time() - t)
            if fn(): return True
            time.sleep(.02)
        return False
ok = lambda a: a.model("none")["accounts"] and all(x["state"] == 0 for x in a.model("none")["accounts"])
def in_(a): a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); return becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 40)
def ground(): # once: the networks, the watched way past, and ana's account
    if inside: return
    inside.extend(networks()); straight()
    deliver("ana", "The first") # without any letter kit.App waits five seconds for one
    d = Desk("first"); d.says(); d.up(); a = app("home", d); in_(a); a.do('click "Open the inbox"', "wait 1000"); a.quit(); d.end(); check(past, "without a proxy it goes straight, and that is seen", len(past))
@test("N02")
def no_portal():
    ground()
    d = Desk("no"); past.clear(); a = app("home", d); t = time.time(); becomes(lambda: ok(a), "connected without a portal", 15); note(f"no portal: connected after {time.time()-t:.1f} s"); a.quit(); d.end()
def say(a, s): a.do("key c", "wait 400", "type beka@example.org", "key enter", "key tab", f"type {s}", "key tab", "type One.", "wait 600", "key ctrl+enter")
def none_past(t, seconds): # since t, when a proxy was set, no new connection at all. Over an old one TLS says goodbye when it is closed: one record of 24 bytes, with its header. What is in
    # it nobody can see from here, but no request has room in it; and then the connection ends
    old, new = {w for at, w in past if at <= t}, [(round(at - t, 2), w) for at, w in past if at > t]; late = {}
    for at, n, w, head in moved:
        if at > t + seconds: late.setdefault(w, []).append((at, n, head))
    check(not new, "no new connection goes straight", new)
    for w, v in late.items(): check(w in old and [x[1:] for x in v] == [(24, b"\x17\x03\x03\x00\x13")] and until(lambda: w in ended, 3) and ended[w] - v[0][0] < 3, "over an old one one record of 24 bytes more, and it ends", (v, ended.get(w)))
@test("N02")
def never_answers(): # and never did: then nothing goes out, and it says why
    ground()
    d = Desk("never"); d.says(hang=True); d.up(); past.clear(); a = app("home", d); t = time.time(); p = Pulse(a); got = p.watch(lambda: ok(a), 70)
    note(f"never answers: connected {got} after {time.time()-t:.1f} s, straight {len(past)}, asked {d.asked()}, slowest answer of the window {p.worst*1000:.0f} ms"); check(not got and not past and d.asked() > 1, "nothing goes straight, and it is asked again", (got, len(past), d.asked())); check("does not say whether there is a proxy" in a.model("none")["accounts"][0]["error"], "and it says why", a.model("none")["accounts"][0]["error"]); check(p.worst < .7, "the window never stands still", p.worst); a.quit()
    a = app("home", d); time.sleep(2); t = time.time(); a.quit(); note(f"quit while it waits: {time.time()-t:.1f} s"); check(time.time() - t < 6, "it ends while the portal thinks")
    a = app("new-home", d); a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter", "wait 1500"); p = Pulse(a); p.watch(lambda: False, 3); a.shot("val-never-setup"); a.tell("key esc"); p.watch(lambda: False, 2); t = time.time(); a.quit(); note(f"setup: worst {p.worst*1000:.0f} ms, quit in the search for the server {time.time()-t:.1f} s"); check(p.worst < .7 and time.time() - t < 6, "setup does not stand still, and ends", (p.worst, time.time() - t)); d.end()
BAR, GO = "Your desktop does not say whether there is a proxy. Fosta waits, so that nothing goes past one.", "Connect without one"
def bar(a): return a.tell(f'expect "{BAR}"')[0]
@test("N02")
def without_one(): # a new start, the portal hangs or fails, and nothing is known: it waits, and after three seconds it says why and offers to go on. That holds until the portal speaks
    ground(); x = Proxy(4030); d = Desk("alone"); d.up()
    for how, w in (("hangs", dict(hang=True)), ("fails", dict(error=True))):
        d.says(ways=[x.url], **w); past.clear(); moved.clear(); t = time.time(); a = app("home", d); said_ = until(lambda: bar(a), 9); took = time.time() - t; note(f"it {how}: said after {took:.1f} s"); check(said_ and 2.5 < took < 6 and not past, "it says so after three seconds, and nothing goes out", (said_, took, len(past)))
        a.do("wait 400"); a.shot("alone-" + how); a.do("size 420 900 1.5", "theme light", "wait 400"); a.shot(f"alone-{how}-narrow")
        say(a, f"Without one, it {how}"); check(not until(lambda: beka.email(f"Without one, it {how}"), 6) and not past, "no letter goes out")
        t = time.time(); a.do(f'click "{GO}"'); check(until(lambda: ok(a), 5) and past, "then it connects at once", time.time() - t); check(until(lambda: beka.email(f"Without one, it {how}"), 20), "and the letter goes"); check(not bar(a), "the bar is gone")
        # It speaks again, and a letter is written at once. That it speaks is heard at the next question: five seconds after the last one at most, or when the one that hangs has ended. Till then the click holds, as the person wanted it, over what is open already
        d.says(ways=[x.url]); n, sent, by = x.n(), len(past), []; say(a, f"It speaks, it {how}"); end = time.time() + 40
        def both():
            if not by and x.n() > n: by.append(time.time())
            return by and beka.email(f"It speaks, it {how}")
        check(until(both, end - time.time()) and len(past) == sent, "the letter goes and the proxy is used, in forty seconds, and there is no new straight connection", (bool(beka.email(f"It speaks, it {how}")), x.n() - n, len(past) - sent)); t = by[0] if by else time.time()
        say(a, f"It spoke, it {how}"); check(until(lambda: beka.email(f"It spoke, it {how}"), 40), "the next letter goes"); none_past(t, 1); check(len(beka.emails(f"It speaks, it {how}")) == 1, "once"); a.quit()
        # And without a click: a letter that waits goes by itself when it speaks
        d.says(ways=[x.url], **w); past.clear(); moved.clear(); a = app("home", d); check(until(lambda: bar(a), 9), "it waits"); say(a, f"By itself, it {how}"); check(not until(lambda: beka.email(f"By itself, it {how}"), 6) and not past, "no letter goes out")
        d.says(ways=[x.url]); n = x.n(); check(until(lambda: beka.email(f"By itself, it {how}"), 90) and x.n() > n and not past, "it goes when the portal speaks, by the proxy and not straight", (x.n() - n, len(past))); check(not bar(a), "the bar is gone"); a.quiet(40); a.quit(); check(len(beka.emails(f"By itself, it {how}")) == 1, "once")
    d.says(hang=True); a = app("home", d, LANGUAGE="ka", LANG="ka_GE.UTF-8"); check(until(lambda: a.tell('expect "დაკავშირება პროქსის გარეშე"')[0], 9), "in Georgian"); a.do("size 420 900 1", "wait 400"); a.shot("alone-ka"); a.quit()
    d.says(hang=True); a = app("alone-home", d); a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter"); check(until(lambda: a.tell(f'expect "{GO}" button')[0], 9), "the sign-in offers it too"); a.do("wait 300"); a.shot("alone-setup"); past.clear(); a.do(f'click "{GO}"'); check(until(lambda: past, 9), "and goes on"); a.quit()
    # And in the step after that, where it signs in
    a = app("alone-work", d); a.do('expect "Welcome to Fosta"', "type ana@example.org", 'click "Set up by hand"', "wait 400", 'click "Your name"', "key ctrl+a", "type Ana Test", 'click "Server"', "key ctrl+a", "type mail.example.org"); a.tell('click "Password" tab'); a.do("wait 100", 'click "Password" password', "type ana-secret", "key enter")
    check(until(lambda: not a.tell('expect "Password" password')[0] and a.tell(f'expect "{GO}" button')[0], 12), "it offers it there as well"); a.do("wait 300"); a.shot("alone-work"); a.do(f'click "{GO}"'); agree(a); check(until(lambda: a.tell('expect "Open the inbox"')[0], 20), "and goes on to the end"); a.quit()
    d.end(); x.stop()
@test("N02")
def gone_or_dead(): # a proxy is known in this run, and the portal hangs, fails or is away: only by the proxy. It is dead: no letter, and the letter goes once when there is a way. And a new start
    ground(); x = Proxy(4031); d = Desk("dead"); d.up()
    for how, w in (("hangs", dict(hang=True)), ("fails", dict(error=True)), ("is away", None)):
        d.says(ways=[x.url]); past.clear(); a = app("home", d); check(until(lambda: ok(a), 20), "connected by the proxy")
        d.says(ways=[x.url], **w) if w else d.down()
        x.stop(); a.tell("key ctrl+r"); say(a, f"It is dead, and it {how}"); check(not until(lambda: beka.email(f"It is dead, and it {how}"), 15), "the proxy is dead: no letter arrives")
        n = x.n(); x.start(); a.tell("key ctrl+r"); check(until(lambda: beka.email(f"It is dead, and it {how}"), 40) and x.n() > n, "it goes when the proxy is there again, by a new tunnel", x.n() - n); a.quiet(40); a.quit(); check(len(beka.emails(f"It is dead, and it {how}")) == 1 and not past, "once, and nothing ever went straight", len(past))
    past.clear(); a = app("home", d); check(until(lambda: ok(a), 15) and past, "a new start, and there is no portal at all: straight"); a.quit(); d.end(); x.stop()
@test("N02")
def late():
    ground(); x = Proxy(4001); d = Desk("late"); d.says(ways=[x.url], late=7); d.up(); past.clear(); a = app("home", d); t = time.time(); p = Pulse(a); got = p.watch(lambda: ok(a), 60)
    note(f"late by 7 s: connected {got} after {time.time()-t:.1f} s, slowest {p.worst*1000:.0f} ms"); check(got and not past and x.n(), "only by the proxy", (len(past), x.n())); check(p.worst < .7, "the window never stands still", p.worst); a.quit()
    d.says(ways=[x.url], late=27); past.clear(); a = app("home", d); t = time.time(); p = Pulse(a); p.watch(lambda: ok(a) or past, 60); note(f"late by 27 s: straight {len(past)} after {time.time()-t:.1f} s"); check(not past, "nor when it takes longer than we wait", len(past)); a.quit()
    d.end(); x.stop()
@test("N02")
def rubbish():
    ground()
    x = Proxy(4002); d = Desk("rubbish"); d.says(); d.up()
    straight_, by_it, nowhere = "straight", "by the proxy", "nowhere"
    for name, w, want in (("empty", dict(ways=[]), straight_), ("one empty word", dict(ways=[""]), nowhere), ("no list", dict(ways="http://x:1", sig="s"), nowhere), ("numbers", dict(ways=[1, 2], sig="au"), nowhere), ("error", dict(error=True), nowhere),
                          ("nonsense", dict(ways=["%%%", "\x01\x02", "http://"]), nowhere), ("bad port", dict(ways=["http://10.77.0.1:99999"]), nowhere), ("two in one", dict(ways=[f"direct://\n{x.url}"]), nowhere), ("long", dict(ways=["socks5://" + "a" * 3000 + ":1"] * 50), nowhere),
                          ("empty, then ours", dict(ways=["", x.url]), by_it), ("in capitals", dict(ways=["HTTP" + x.url[4:]]), by_it), ("spaces", dict(ways=[" " + x.url]), nowhere), ("socks, then straight", dict(ways=["socks5://10.77.0.1:1", "direct://"]), straight_), ("with a path", dict(ways=[x.url + "/"]), by_it)):
        d.says(**w); past.clear(); n = x.n(); a = app("home", d); p = Pulse(a); got = p.watch(lambda: ok(a), 6); e = (a.model("none")["accounts"] or [{}])[0].get("error"); time.sleep(.3)
        is_ = straight_ if got and past and x.n() == n else by_it if got and x.n() > n and not past else nowhere if not got and not past else "both"
        check(is_ == want, f"{name}: {want}", (is_, got, len(past), x.n() - n, e)); check(want != nowhere or e, f"{name}: it says why", e); check(p.worst < .7, "the window", p.worst); a.quit()
    d.end(); x.stop()
@test("N02")
def several():
    ground()
    x, y = Proxy(4003), Proxy(4004, ("u", "pw")); d = Desk("several"); d.says(); d.up()
    for name, ways, via in (("dead, dead, ours", ["http://10.77.0.1:4999", "http://10.77.0.1:4998", x.url], True), ("nobody there at all, ours", ["http://10.77.0.99:3128", x.url], True), ("a name nobody knows, ours", ["http://proxy.nowhere:3128", x.url], True), ("wants a password, ours", [y.url, x.url], False), ("wants a password", [y.url], False), ("password there", [f"http://u:pw@10.77.0.1:4004"], True), ("dead", ["http://10.77.0.1:4999"], False), ("dead, dead", ["http://10.77.0.1:4999", "http://10.77.0.1:4998"], False)):
        d.says(ways=ways); past.clear(); a = app("home", d); p = Pulse(a); t = time.time(); got = p.watch(lambda: ok(a), 45 if via else 8); e = a.model("none")["accounts"][0].get("error"); note(f"{name}: connected {got} after {time.time()-t:.1f} s, straight {len(past)}; {e}"); check(got == via and not past, f"{name}: as the list says, never straight", (got, len(past))); check(p.worst < .7, "the window", p.worst); a.quit()
    d.end(); x.stop(); y.stop()
@test("N02")
def change():
    ground()
    x = Proxy(4005); d = Desk("change"); d.says(); d.up(); past.clear(); moved.clear(); a = app("home", d); becomes(lambda: ok(a), "connected straight", 15); time.sleep(3)
    t = time.time(); d.says(ways=[x.url]); before = len(past); note(f"a proxy is set now; {before} straight connections are open")
    for i in range(int(os.environ.get("ROUNDS", 6))):
        if i: x.stop(); x.start() # the tunnels of the letter before are cut, so this one needs its own
        sent, n = len(past), x.n(); say(a, f"After the change {i}"); check(until(lambda: beka.email(f"After the change {i}"), 30) and x.n() > n and len(past) == sent, f"letter {i} arrives by a tunnel of its own, and by no new straight connection", (x.n() - n, len(past) - sent)); time.sleep(12)
        late = [(round(w - t, 1), n) for w, n, *_ in moved if w > t + 1]
        note(f"{time.time()-t:.0f} s after: new straight connections {len(past)-before}, still said straight: {sum(n for _, n in late)} bytes, last at {late[-1][0] if late else None} s; by the proxy {x.n()}")
    none_past(t, 5); check(x.n(), "by the proxy")
    a.quit(); d.end(); x.stop()
@test("N02")
def portal_goes():
    ground()
    x = Proxy(4006); d = Desk("goes"); d.says(ways=[x.url]); d.up(); past.clear(); moved.clear(); a = app("home", d); becomes(lambda: ok(a), "connected by the proxy", 15); time.sleep(2); check(not past, "nothing straight", len(past))
    def cut(): x.stop(); x.start(); a.tell("key ctrl+r") # what it has open breaks, as a proxy or a router does now and then; new ones are needed
    d.down(); cut(); say(a, "Without the portal"); check(until(lambda: beka.email("Without the portal"), 40), "the letter arrives by the proxy that is known"); note(f"the portal is started anew at that moment: straight {len(past)}"); check(not past, "a proxy was set and known; with the portal away nothing goes past it", len(past))
    past.clear(); d.says(hang=True); d.up(); d.says(hang=True); cut(); say(a, "Portal hangs"); check(until(lambda: beka.email("Portal hangs"), 60), "the letter arrives by the proxy that is known"); note(f"the portal hangs: straight {len(past)}"); check(not past, "a proxy was set and known; while the portal hangs nothing goes past it", len(past))
    past.clear(); d.says(ways=[x.url]); time.sleep(1); cut(); say(a, "Portal well"); check(until(lambda: beka.email("Portal well"), 60), "the letter arrives"); time.sleep(20); cut(); time.sleep(10); note(f"the portal is well again: straight {len(past)}, by the proxy {x.n()}, asked {d.asked()}"); check(not past, "the portal answers again: the proxy is used again", len(past))
    a.quit(); d.end(); x.stop()
@test("N02")
def hangs_once(): # the setting is a proxy all the time; the portal is stuck once, for 30 s, and then as good as ever
    ground()
    x = Proxy(4010); d = Desk("hangs"); d.says(ways=[x.url]); d.up(); past.clear(); moved.clear(); a = app("home", d); becomes(lambda: ok(a), "connected by the proxy", 15); time.sleep(2); check(not past, "nothing straight", len(past))
    t = time.time(); d.says(ways=[x.url], hang=True); x.stop(); x.start(); a.tell("key ctrl+r"); until(lambda: past, 40); note(f"stuck: the first straight connection after {time.time()-t:.1f} s" if past else "stuck: none straight")
    d.says(ways=[x.url]); time.sleep(3); n, asked = len(past), d.asked(); a.quit(); a = app("home", d); time.sleep(3); a.quit(); note(f"(a new start asks again: straight {len(past)-n})")
    d.says(ways=[x.url]); past.clear(); a = app("home", d); becomes(lambda: ok(a), "by the proxy again", 15); d.says(ways=[x.url], hang=True); x.stop(); x.start(); a.tell("key ctrl+r"); until(lambda: past, 40); d.says(ways=[x.url]); time.sleep(5); k, asked = x.n(), d.asked()
    say(a, "Well again"); check(until(lambda: beka.email("Well again"), 30), "the letter arrives"); deliver("ana", "For the blob", headers={"Content-Type": "text/plain"}); time.sleep(20); note(f"the portal is well for 25 s and more: straight {len(past)}, asked again {d.asked()-asked} times, by the proxy {x.n()-k}")
    check(not past, "a proxy is set all the time: nothing goes past it", len(past)); a.quit(); d.end(); x.stop()
@test("N02")
def letters_past(): # the proxy that is set is dead: a letter that arrives has gone past it
    ground()
    dead = "http://10.77.0.1:4999"; x = Proxy(4020)
    d = Desk("lp1"); d.says(); d.up(); a = app("home", d); becomes(lambda: ok(a), "connected straight", 15); time.sleep(3); d.says(ways=[dead]); t = time.time()
    for i in range(4): time.sleep(15); say(a, f"Set while it runs {i}"); check(not until(lambda: beka.email(f"Set while it runs {i}"), 15), f"{time.time()-t:.0f} s after a dead proxy was set no letter arrives")
    a.quit(); d.end()
    d = Desk("lp2"); d.says(ways=[x.url]); d.up(); past.clear(); a = app("home", d); becomes(lambda: ok(a), "by the proxy", 15); check(not past, "nothing straight")
    d.says(ways=[x.url], hang=True); x.stop(); a.tell("key ctrl+r"); until(lambda: past, 40); d.says(ways=[x.url]); time.sleep(40)
    say(a, "After the hiccup"); check(not until(lambda: beka.email("After the hiccup"), 20), "the proxy is set and dead, the portal is well for 40 s: no letter arrives", (len(past), a.model("none")["accounts"][0]["error"])); a.shot("val-past"); a.quit(); d.end()
    x.start(); d = Desk("lp3"); d.says(ways=[x.url]); d.up(); past.clear(); a = app("home", d); becomes(lambda: ok(a), "by the proxy", 15); d.down(); x.stop(); a.tell("key ctrl+r"); time.sleep(1); say(a, "Portal away"); check(not until(lambda: beka.email("Portal away"), 20), "the proxy is dead and the portal away: no letter arrives", len(past)); a.quit(); d.end()

class Cut: # a proxy of this file: it can die at a byte, or keep the answer to itself and die
    def __init__(s, port): s.port, s.live, s.mode, s.left, s.dead, s.count = port, [], None, 0, 0, 0; s.l = socket.create_server((OUT, port), backlog=50); threading.Thread(target=s.loop, daemon=True).start()
    url = property(lambda s: f"http://{OUT}:{s.port}")
    def loop(s):
        while True:
            c, _ = s.l.accept()
            if time.time() < s.dead: c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b"\1\0\0\0\0\0\0\0"); c.close(); continue
            threading.Thread(target=s.one, args=(c,), daemon=True).start()
    def one(s, c):
        try:
            h = b""
            while not h.endswith(b"\r\n\r\n"): 
                x = c.recv(1)
                if not x: return
                h += x
            o = socket.create_connection(("127.0.0.1", 443)); c.sendall(b"HTTP/1.1 200 ok\r\n\r\n"); s.count += 1
        except OSError: return
        s.live.append((c, o)); threading.Thread(target=s.pump, args=(c, o, True), daemon=True).start(); s.pump(o, c, False)
    def pump(s, a, b, up):
        try:
            while True:
                d = a.recv(4096)
                if not d: break
                if s.mode == "cut" and up:
                    b.sendall(d[:s.left]); s.left -= len(d)
                    if s.left <= 0: s.die(); return
                    continue
                if s.mode == "mute" and up and s.after is None: b.sendall(d); s.after = threading.Timer(s.left, s.die); s.after.start(); continue
                if s.mode == "mute" and not up and s.after: continue # swallowed
                b.sendall(d)
        except OSError: pass
        for x in (a, b):
            try: x.shutdown(socket.SHUT_RDWR)
            except OSError: pass
    def arm(s, mode, left): s.after = None; s.left = left; s.mode = mode
    def die(s, seconds=2):
        s.mode = None; s.dead = time.time() + seconds; l, s.live = s.live, []
        for c, o in l:
            for x in (c, o):
                try: x.shutdown(socket.SHUT_RDWR)
                except OSError: pass
DOUBT = "cannot tell whether it arrived"
def write(a, s): a.do("key c", "wait 300", "type beka@example.org", "key enter", "key tab", f"type {s}", "key tab", "type One.", "wait 900", "key ctrl+enter")
@test("N02")
def dying():
    ground()
    p, q = Cut(4101), Cut(4102); d = Desk("dying"); d.says(ways=[p.url]); d.up(); a = app("home", d); becomes(lambda: ok(a), "connected", 20); past.clear(); sent = []
    def outcome(s): return next((o for o in a.model("none")["outbox"] if o["subject"] == s), None)
    plans = [(w, m, k) for w in ("one", "two") for m, k in (("cut", 1), ("cut", 700), ("cut", 1700), ("cut", 2600), ("cut", 4200), ("cut", 7000), ("mute", .05), ("mute", .4), ("mute", 1.5))]
    for n, (w, m, k) in enumerate(plans):
        d.says(ways=[p.url] if w == "one" else [p.url, q.url]); s = f"Letter {n} {w} {m} {k}"; write(a, s); time.sleep(2.7); p.arm(m, k)
        until(lambda: beka.emails(s) or (outcome(s) and DOUBT in (outcome(s)["error"] or "")), 45); p.mode = None; o = outcome(s); time.sleep(1)
        sent.append(s); note(f"{s}: arrived {len(beka.emails(s))}, outbox {o and (o['state'], (o['error'] or '')[:60])}")
        check(beka.emails(s) or (o and DOUBT in o["error"]), f"{s}: there, or said that nobody knows", o)
    for k in (.3, 1): # and the program is killed while the answer is on its way
        s = f"Killed {k}"; sent.append(s); write(a, s); time.sleep(2.7); p.arm("mute", 5); until(lambda: p.after, 10); time.sleep(k); a.kill(); p.die(1); a = app("home", d); until(lambda: beka.emails(s) or (outcome(s) and DOUBT in (outcome(s)["error"] or "")), 45); time.sleep(3); o = outcome(s); note(f"{s}: arrived {len(beka.emails(s))}, outbox {o and (o['state'], (o['error'] or '')[:60])}"); check(beka.emails(s) or (o and DOUBT in o["error"]), f"{s}: there, or in doubt", o)
    a.quit(); a = app("home", d); becomes(lambda: ok(a), "connected again", 20); time.sleep(8); a.quit(); a = app("home", d); time.sleep(8); a.quit()
    for s in sent: check(len(beka.emails(s)) <= 1, f"{s}: never twice", len(beka.emails(s)))
    check(not past, "nothing went straight", len(past)); d.end()
@test("N02")
def still(): # setup, and the way out of it, while the portal says nothing
    ground()
    for name, steps in (("look around while it searches", ['click "Look around first"']), ("back, then look around", ["key esc", "wait 300", 'click "Look around first"'])):
        d = Desk("still" + name[:4]); d.says(hang=True); d.up(); a = app("still-" + name[:4], d); a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter", "wait 1500"); a.shot("val-still-" + name[:4]); worst = 0
        for c in steps + ["wait 100", "count"]:
            t = time.time(); r = a.tell(c, 60); worst = max(worst, time.time() - t); note(f"{name}: {c}: {r} {time.time()-t:.1f} s")
        a.shot("val-still-after-" + name[:4]); check(worst < 2, f"{name}: the window does not stand still", worst); t = time.time(); a.quit(); note(f"and it ends after {time.time()-t:.1f} s"); d.end()
sys.exit(kit.run(sys.argv[1:]))
