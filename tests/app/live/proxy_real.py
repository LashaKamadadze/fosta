"""N02: the program sits in a network of its own that one cable joins to a proxy, tinyproxy or squid, and to nothing else. Sign-in, sync, push, letters
with files in both directions and pictures go through it; what the proxy refuses is said in plain words; a proxy that goes away and comes back is found again,
and nothing is sent twice over that; and the proxy may be named by the environment, or by the settings of the desktop, by way of its portal.
  RUN=proxy_real.py, by tests/app/proxy_real.sh, which says under which name the server is known outside"""
import base64, json, os, shutil, ssl, subprocess, sys, threading, time
sys.dont_write_bytecode = True
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
TINY, SQUID, PROXY = os.environ["SYS_TINYPROXY"], os.environ["SYS_SQUID"], "10.77.0.1"
WHO, WORD = "nino", "p@ss word" # squid's; tinyproxy's own file has no way to write a space
SHOWN = open(TOP + "/tests/media/p2-8.png", "rb").read()

# ── Two networks ────────────────────────────────────────────────
def sh(*cmd): subprocess.run(cmd, check=True)
def networks():
    """Ours has the server, the pictures and the proxies. Its names stand in a hosts file that only we see. Behind the cable nobody knows a name"""
    quiet_hosts = f"{DIR}/hosts-inside"; shutil.copy("/etc/hosts", quiet_hosts)
    open("/etc/hosts", "a").write("127.0.0.1 mail.example.org example.org\n127.0.0.2 pics.example.net\n")
    p = subprocess.Popen(["unshare", "-nm", "sh", "-c", f"ip link set lo up; mount --bind {quiet_hosts} /etc/hosts; echo up; exec sleep infinity"], stdout=subprocess.PIPE)
    p.stdout.readline()
    sh("ip", "link", "add", "out", "type", "veth", "peer", "name", "in", "netns", str(p.pid))
    inside = ["nsenter", f"--net=/proc/{p.pid}/ns/net", f"--mount=/proc/{p.pid}/ns/mnt"]
    sh("ip", "addr", "add", PROXY + "/24", "dev", "out"); sh("ip", "link", "set", "out", "up")
    sh(*inside, "ip", "addr", "add", "10.77.0.2/24", "dev", "in"); sh(*inside, "ip", "link", "set", "in", "up")
    # The name server in there knows nobody, and notes who asks
    ask = "import socket\ns=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(('127.0.0.53',53)); print('up',flush=True)\nwhile True:\n q,w=s.recvfrom(4096); open(%r,'ab').write(q[12:].split(b'\\0')[0]+b'\\n'); s.sendto(q[:2]+b'\\x85\\x83'+q[4:6]+bytes(6)+q[12:],w)" % NAMES
    d = subprocess.Popen([*inside, sys.executable, "-I", "-c", ask], stdout=subprocess.PIPE); d.stdout.readline()
    return inside
NAMES = f"{DIR}/names-asked"
def asked(): return open(NAMES, "rb").read().split(b"\n")[:-1] if os.path.exists(NAMES) else []

got = []
def pictures(): # https, with a certificate of the same authority as the server's
    d = DIR + "/server"
    sh("sh", "-c", f"""cd {d} && openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj /CN=pics -keyout pics.key -out pics.csr 2>/dev/null &&
      printf 'subjectAltName=DNS:pics.example.net\\nbasicConstraints=CA:FALSE\\nextendedKeyUsage=serverAuth\\n' >pics.ext &&
      openssl x509 -req -in pics.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 30 -out pics.pem -extfile pics.ext 2>/dev/null""")
    class H(BaseHTTPRequestHandler):
        def do_GET(self):
            got.append(self.path); self.send_response(200); self.send_header("Content-Type", "image/png"); self.send_header("Content-Length", str(len(SHOWN))); self.end_headers(); self.wfile.write(SHOWN)
        def log_message(self, *a): pass
    s = ThreadingHTTPServer(("127.0.0.2", 443), H)
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(d + "/pics.pem", d + "/pics.key"); s.socket = c.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()

# ── The proxies ─────────────────────────────────────────────────
class Proxy:
    """who: a name and a password, or None; closed: a host it does not let anybody go to"""
    def __init__(self, kind, port, who=None, closed=None):
        self.kind, self.port, self.dir = kind, port, f"{DIR}/{kind}-{port}"
        os.makedirs(self.dir)
        self.log = self.dir + "/log"
        if kind == "tinyproxy":
            conf = f'Port {port}\nListen {PROXY}\nTimeout 600\nLogFile "{self.log}"\nLogLevel Connect\nMaxClients 100\nAllow 10.77.0.0/24\nConnectPort 443\n'
            if who: conf += f"BasicAuth {who[0]} {who[1]}\n"
            if closed: conf += f'Filter "{self.dir}/closed"\nFilterType fnmatch\n'; open(self.dir + "/closed", "w").write(closed + "\n")
            self.cmd = [TINY + "/bin/tinyproxy", "-d", "-c", self.dir + "/conf"]
        else:
            conf = f"http_port {PROXY}:{port}\npid_filename {self.dir}/pid\ncache_log {self.dir}/cache.log\naccess_log stdio:{self.log}\nlogfile_rotate 0\ncache deny all\nshutdown_lifetime 1 seconds\nvisible_hostname proxy.example.org\n" \
                   f"coredump_dir {self.dir}\npinger_enable off\nmax_filedescriptors 1024\nacl CONNECT method CONNECT\nacl safe port 443\nhttp_access deny CONNECT !safe\n"
            if closed: conf += f"acl closed dstdomain {closed}\nhttp_access deny closed\n"
            if who:
                hash_ = subprocess.run(["openssl", "passwd", "-apr1", who[1]], capture_output=True, text=True, check=True).stdout
                open(self.dir + "/people", "w").write(f"{who[0]}:{hash_}")
                conf += f"auth_param basic program {SQUID}/libexec/basic_ncsa_auth {self.dir}/people\nauth_param basic children 2\nauth_param basic realm office\nacl people proxy_auth REQUIRED\nhttp_access allow people\n"
            conf += ("http_access deny all\n" if who else "http_access allow all\n")
            self.cmd = ["unshare", "-U", "--map-user=1000", "--map-group=1000", SQUID + "/bin/squid", "-N", "-f", self.dir + "/conf"] # it will not run as root, which we are in here
        open(self.dir + "/conf", "w").write(conf)
        self.start()
    def start(self):
        self.p = subprocess.Popen(self.cmd, stdout=open(self.dir + "/out", "ab"), stderr=subprocess.STDOUT)
        def up():
            import socket
            try: socket.create_connection((PROXY, self.port), 1).close(); return True
            except OSError: return False
        check(until(up, 15), f"{self.kind} listens", open(self.dir + "/out").read()[-600:])
    def stop(self): self.p.kill(); self.p.wait()
    def tunnels(self, host): # as its own log tells
        t = open(self.log, errors="replace").read() if os.path.exists(self.log) else ""
        return t.count(f"CONNECT {host}:443")
    def url(self, who=None): return f"http://{who + '@' if who else ''}{PROXY}:{self.port}"

inside = []
def behind(home, url, **more):
    """The program at the other end of the cable. Its settings for the proxy are what a login shell would set"""
    env = {"https_proxy": url, "http_proxy": url, "WRAP": " ".join(inside), **more}
    os.environ.update({k: v for k, v in env.items() if v is not None})
    try: return App(home, size="1280x1000")
    finally:
        for k in env: os.environ.pop(k, None)
OFF, OFF_KA = "You are offline. New mail will come when the connection is back. ", "კავშირი არ არის. ახალი ფოსტა კავშირის აღდგენისას მოვა. " # the bar: what is so, and then why
def says(a, words, seconds=20): # that it begins with these
    ok = until(lambda: a.tell(f'expect "{words}"')[0], seconds)
    return check(ok, f"it says: {words}") or a.shot("proxy-unsaid")

# ── The tests ───────────────────────────────────────────────────
@test("N02")
def refusals_in_plain_words():
    inside.extend(networks()); pictures()
    seen = subprocess.run([*inside, "sh", "-c", "curl -sS -m 3 --noproxy '*' https://mail.example.org/ 2>&1; curl -sS -m 3 --noproxy '*' http://127.0.0.1:18080/ 2>&1; ip route"], capture_output=True, text=True).stdout
    check("Could not resolve" in seen and "onnect" in seen and "default" not in seen, "past the proxy there is no way to anybody", seen)
    if asked(): os.unlink(NAMES) # that was curl
    tiny, squid = Proxy("tinyproxy", 3201, ("nino", "secret")), Proxy("squid", 3202, (WHO, WORD))
    shut, wall = Proxy("tinyproxy", 3203, closed="*example.org"), Proxy("squid", 3204, closed=".example.org")
    ways = [("no-word-tiny", tiny.url(), f"The proxy {PROXY} wants a name and password."), ("wrong-word-tiny", tiny.url("nino:wrong"), f"The proxy {PROXY} wants a name and password."),
            ("no-word-squid", squid.url(), f"The proxy {PROXY} wants a name and password."), ("wrong-word-squid", squid.url("nino:p%40ss"), f"The proxy {PROXY} wants a name and password."),
            ("shut-tiny", shut.url(), f"The proxy {PROXY} refused to connect to"), ("shut-squid", wall.url(), f"The proxy {PROXY} refused to connect to"),
            ("nobody", f"http://{PROXY}:3299", "There is no way out through the proxy"), ("no-proxy", "socks5://" + PROXY, "The proxy set in HTTPS_PROXY cannot be used.")]
    for name, url, words in ways:
        a = behind("refused-" + name, url)
        a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter"); says(a, words); a.do("wait 300"); a.shot("proxy-" + name); a.quit()
    for p in (tiny, squid, shut, wall): p.stop()
    check(not asked(), "nobody is asked for a name past the proxy", asked())

def once(*subjects):
    for s in subjects: same(lambda: len(beka.emails(s)), 1, f"{s}: arrived, and once", 1)
def work(kind, port, who, url_who):
    p = Proxy(kind, port, who)
    url = p.url(url_who); a = behind(kind, url)
    deliver("ana", f"First by {kind}")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 30); a.do('click "Open the inbox"')
    becomes(lambda: a.email(f"First by {kind}"), "the letters come", 30)
    # Push: the window is only open. Nobody asks, and it is there in a moment
    time.sleep(4)
    for n in range(3):
        t = time.time(); deliver("ana", f"Pushed {n} by {kind}")
        if becomes(lambda: a.email(f"Pushed {n} by {kind}"), f"news {n} comes by itself", 12): note(f"{kind}: after {time.time() - t:.1f} s")
    # A file each way, large enough for many records
    there, back = os.urandom(3 << 20), os.urandom(2 << 20)
    open(f"{DIR}/there.bin", "wb").write(there)
    a.do("key c", "wait 500", "type beka@example.org", "key enter", "key tab", f"type File by {kind}", "key tab", "type Here it is.", f'drop "Letter" text {DIR}/there.bin', "wait 1500")
    becomes(lambda: a.tell('expect "there.bin" file')[0], "the file hangs on the letter", 15); a.do("wait 3000", "key ctrl+enter")
    e = becomes(lambda: beka.email(f"File by {kind}", full=True), "it is sent, and arrives", 40)
    if e: check(len(e["attachments"]) == 1 and beka.blob(e["attachments"][0]["blobId"]) == there, "with its file, to the byte", e["attachments"])
    raw = (f"From: Beka <beka@example.org>\r\nTo: ana@example.org\r\nSubject: Back by {kind}\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nAnd one for you.\r\n--b\r\n"
           "Content-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=back.bin\r\nContent-Transfer-Encoding: base64\r\n\r\n" + base64.encodebytes(back).decode().replace("\n", "\r\n") + "--b--\r\n").encode()
    deliver("ana", f"Back by {kind}", raw=raw); becomes(lambda: a.email(f"Back by {kind}"), "a letter with a file comes", 20)
    a.do(f'click "Beka, Back by {kind}"', "wait 900", 'click "back.bin"', "wait 600", 'click "Save" button')
    saved = lambda: next((f"{r}/{f}" for r, _, fs in os.walk(a.home) for f in fs if f.startswith("back") and f.endswith(".bin")), None)
    becomes(lambda: saved() and open(saved(), "rb").read() == back, "it is saved to the byte", 25); a.shot(f"proxy-{kind}-file"); a.do("key esc", "wait 300")
    # Pictures: only when they are asked for, and then by the same way
    got.clear(); deliver("ana", f"Look by {kind}", text='<p>Look</p><img width=200 height=150 src="https://pics.example.net/one.png"><img width=200 height=150 src="http://pics.example.net/two.png">', headers={"Content-Type": "text/html; charset=utf-8"})
    becomes(lambda: a.email(f"Look by {kind}"), "a letter with pictures comes", 20); a.do(f'click "Outside, Look by {kind}"', "wait 900"); check(not got, "no picture is fetched unasked", got)
    a.do('click "Show pictures"'); becomes(lambda: sorted(set(got)) == ["/one.png", "/two.png"], "both are fetched", 15); a.do("wait 900"); a.shot(f"proxy-{kind}-pictures")
    check(p.tunnels("pics.example.net") >= 1 and p.tunnels("mail.example.org") >= 2, "by the proxy, says its log", open(p.log, errors="replace").read()[-1500:])
    # It goes away and comes back, as when somebody restarts it: nothing is lost, in neither direction
    p.stop(); deliver("ana", f"Meanwhile by {kind}"); a.do("key esc", "wait 500", "key c", "wait 500", "type beka@example.org", "key enter", "key tab", f"type Waited by {kind}", "key tab", "type For the proxy.", "wait 500", "key ctrl+enter", "wait 9000")
    check(not beka.email(f"Waited by {kind}"), "without the proxy nothing leaves"); a.shot(f"proxy-{kind}-away"); p.start()
    becomes(lambda: a.email(f"Meanwhile by {kind}"), "what came meanwhile is there", 90); becomes(lambda: len(beka.emails(f"Waited by {kind}")) == 1, "what waited has left, once", 90)
    a.quiet(); a.quit()
    once(f"File by {kind}", f"Waited by {kind}")
    a = behind(kind, url); becomes(lambda: a.model("none")["accounts"][0]["state"] == 0, "after a restart it is connected", 30); deliver("ana", f"Again by {kind}"); becomes(lambda: a.email(f"Again by {kind}"), "and hears what is new", 15); time.sleep(3); a.quiet(); a.quit()
    time.sleep(2); once(f"File by {kind}", f"Waited by {kind}") # also not a second one from the next start
    word = who and who[1].encode()
    lie = [f"{r}/{f}" for r, _, fs in os.walk(a.home) for f in fs if word and not f.startswith("back") and any(w in open(f"{r}/{f}", "rb").read() for w in (word, url_who.split(":")[1].encode()))]
    check(not lie, "the password of the proxy lies in no file, and not in the log", lie); check(not asked(), "nobody is asked for a name past the proxy", asked()); p.stop()
@test("N02")
def all_by_tinyproxy(): work("tinyproxy", 3211, ("nino", "secret-word"), "nino:secret-word")
@test("N02")
def all_by_squid(): work("squid", 3212, (WHO, WORD), "nino:p%40ss%20word")
@test("N02")
def an_open_one(): # and set in capital letters, as some systems do
    p = Proxy("squid", 3213)
    a = behind("open", None, https_proxy=None, http_proxy=None, HTTPS_PROXY=p.url())
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 30); check(p.tunnels("mail.example.org"), "by the proxy"); a.quit(); p.stop()
DOUBT = "cannot tell whether it arrived"
MOMENTS = [float(x) for x in os.environ.get("MOMENTS", "0 .02 .05 .1 .2 .4").split()]
@test("N02")
def nothing_twice(): # the proxy dies at every moment of a sending, with the answer on its way or before; the program is killed; Undo
    p = Proxy("tinyproxy", 3215)
    a = behind("twice", p.url()); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 30); a.do('click "Open the inbox"', "wait 1500")
    def write(s): a.do("key c", "wait 400", "type beka@example.org", "key enter", "key tab", f"type {s}", "key tab", "type Only once.", "wait 1500", "key ctrl+enter")
    sent, doubted = [], []
    for n, wait in enumerate(MOMENTS): # after what the settings give for Undo: 3 s
        s = f"Moment {n}"; sent.append(s); write(s); time.sleep(3 + wait); p.stop(); time.sleep(1.5); p.start(); a.tell("key ctrl+r")
        # Once; or, where the proxy had taken the letter in and died with it, it is said that nobody can tell, and it is not sent again by itself (posting.py)
        in_doubt = lambda: next((o for o in a.model("none")["outbox"] if o["subject"] == s and DOUBT in o["error"]), None)
        until(lambda: beka.emails(s) or in_doubt(), 90)
        if in_doubt(): doubted.append(s); sent.pop(); note(f"{s}: in doubt, arrived {len(beka.emails(s))}"); a.shot("proxy-in-doubt")
        else: check(beka.emails(s), f"{s} arrives", (a.model("none")["outbox"], ana.where(s), a.model("none")["accounts"][0]["state"]))
    write("Taken back"); time.sleep(1); p.stop(); a.do('click "Undo"', "wait 500"); time.sleep(4); p.start(); a.do("key esc", "wait 500")
    write("And killed"); sent.append("And killed"); time.sleep(3.05); p.stop(); a.kill(); p.start()
    a = behind("twice", p.url()); killed = lambda: next((o for o in a.model("none")["outbox"] if o["subject"] == "And killed" and DOUBT in o["error"]), None); until(lambda: beka.emails("And killed") or killed(), 90)
    if killed(): doubted.append(sent.pop()); note("And killed: in doubt")
    else: check(beka.emails("And killed"), "what the killed one had begun arrives", a.model("none")["outbox"])
    a.quiet(60); a.quit()
    a = behind("twice", p.url()); time.sleep(5); a.quiet()
    for s in doubted: check(len(beka.emails(s)) <= 1 and any(o["subject"] == s and DOUBT in o["error"] for o in a.model("none")["outbox"]), f"{s}: still in doubt after two starts, and never twice", (len(beka.emails(s)), a.model("none")["outbox"]))
    a.quit(); time.sleep(2)
    once(*sent); check(not beka.emails("Taken back"), "what was taken back never left"); p.stop()

# ── The settings of the desktop ─────────────────────────────────
PORTAL = """
import asyncio, json, sys
from dbus_next.aio import MessageBus
from dbus_next import DBusError
from dbus_next.service import ServiceInterface, method
class ProxyResolver(ServiceInterface):
    def __init__(self): super().__init__('org.freedesktop.portal.ProxyResolver')
    @method()
    async def Lookup(self, uri: 's') -> 'as':
        open(sys.argv[2], 'a').write(uri + chr(10)); ways = json.load(open(sys.argv[1])); w = next((w for host, w in ways.items() if host in uri), ways['*'])
        if w == 'silence': await asyncio.sleep(3600)
        if w == 'broken': raise DBusError('org.freedesktop.portal.Error.Failed', 'the script cannot be loaded')
        return w
async def main():
    bus = await MessageBus().connect(); bus.export('/org/freedesktop/portal/desktop', ProxyResolver()); await bus.request_name('org.freedesktop.portal.Desktop'); print('up', flush=True); await asyncio.Future()
asyncio.run(main())
"""
@test("N02")
def by_the_desktop(): # nothing in the environment; a mock of the portal says which way, and by a script it can be another one for every server
    d = DIR + "/desk"; os.makedirs(d); ways, uris, address = d + "/ways", d + "/asked", f"unix:path={d}/bus"
    def set_(**w): open(ways + ".new", "w").write(json.dumps({("*" if k == "all" else k): v for k, v in w.items()})); os.rename(ways + ".new", ways)
    open(d + "/bus.conf", "w").write(f'<busconfig><type>session</type><listen>{address}</listen><policy context="default"><allow send_destination="*"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>')
    procs = [subprocess.Popen([os.environ.get("SYS_DBUS") or shutil.which("dbus-daemon"), f"--config-file={d}/bus.conf", "--nofork"])]; until(lambda: os.path.exists(d + "/bus"), 5)
    open(d + "/portal.py", "w").write(PORTAL); set_(all=["direct://"])
    m = subprocess.Popen([os.environ["SYS_PYTHON"], "-I", d + "/portal.py", ways, uris], stdout=subprocess.PIPE, env={**os.environ, "DBUS_SESSION_BUS_ADDRESS": address}); m.stdout.readline(); procs.append(m)
    mail, pics, wall = Proxy("squid", 3231), Proxy("tinyproxy", 3232), Proxy("squid", 3233, closed=".example.org")
    if os.path.exists(NAMES): os.unlink(NAMES)
    start = lambda: behind("desk", None, https_proxy=None, http_proxy=None, APP_BUS=address)
    # The first one is gone: the next in the list is taken, as the script says
    set_(pics=[pics.url()], all=[f"http://{PROXY}:3299", mail.url()])
    a = start(); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 40); a.do('click "Open the inbox"')
    deliver("ana", "Pushed by the desktop"); becomes(lambda: a.email("Pushed by the desktop"), "news come by themselves", 12)
    got.clear(); deliver("ana", "Look by the desktop", text='<p>Look</p><img width=200 height=150 src="https://pics.example.net/one.png">', headers={"Content-Type": "text/html; charset=utf-8"})
    becomes(lambda: a.email("Look by the desktop"), "a letter with a picture comes", 20); a.do('click "Outside, Look by the desktop"', "wait 900", 'click "Show pictures"'); becomes(lambda: got == ["/one.png"], "the picture comes", 15); a.shot("proxy-desk-picture")
    check(mail.tunnels("mail.example.org") >= 2 and not mail.tunnels("pics.example.net") and pics.tunnels("pics.example.net") == 1 and not pics.tunnels("mail.example.org"), "each by its own way", (open(mail.log).read()[-800:], open(pics.log).read()[-800:]))
    seen = set(open(uris).read().split()); check(seen <= {f"https://{h}:443/" for h in ("example.org", "mail.example.org", "jmap.example.org", "pics.example.net")}, "the portal hears of servers, and not which page or picture", seen)
    a.quit(); check(not asked(), "nobody is asked for a name past the proxy", asked())
    # It changes while the program is not there; and what it refuses is said
    for name, w, words in (("wall", [wall.url()], f"The proxy {PROXY} refused to connect to"), ("gone", [f"http://{PROXY}:3299"], "There is no way out through the proxy in the settings of your desktop."), ("socks", [f"socks5://{PROXY}:1080"], "The proxy in the settings of your desktop cannot be used. Fosta needs an HTTP proxy.")):
        set_(all=w); a = start(); time.sleep(3); says(a, OFF + words, 20); a.shot(f"proxy-desk-{name}"); a.do("size 420 900 1.5", "theme light", "wait 400"); a.shot(f"proxy-desk-{name}-narrow")
        if name == "socks": # and while it runs: the next connection goes the new way
            set_(all=[mail.url()]); a.tell('click "Try now"'); becomes(lambda: a.model("none")["accounts"][0]["state"] == 0, "the setting is put right, and it is connected without a new start", 60)
        a.quit()
    # It gives an error, or none at all: then nobody is asked for a name and nothing goes out, for it could go past a proxy. It is said, and asked again
    if os.path.exists(NAMES): os.unlink(NAMES)
    silent = "Your desktop does not say whether there is a proxy. Fosta waits, so that nothing goes past one."
    for name, w in (("broken", "broken"), ("silent", "silence")):
        set_(all=w); open(uris, "w").close(); before = mail.tunnels("mail.example.org"); t = time.time(); a = start(); says(a, silent, 9); note(f"{name}: said after {time.time() - t:.1f} s"); a.do("wait 600"); a.shot(f"proxy-desk-{name}")
        a.do("size 420 900 1.5", "theme light", "wait 400"); a.shot(f"proxy-desk-{name}-narrow")
        check(not asked() and mail.tunnels("mail.example.org") == before, f"{name}: nobody is asked for a name, and nothing goes out", asked())
        once_ = len(open(uris).read().split()); becomes(lambda: len(open(uris).read().split()) > once_, f"{name}: it is asked again by itself", 90)
        set_(all=[mail.url()]); becomes(lambda: a.model("none")["accounts"][0]["state"] == 0, f"{name}: it answers, and there is a way without a new start", 90); a.quit()
    set_(all="broken"); a = behind("desk-first", None, https_proxy=None, http_proxy=None, APP_BUS=address); a.do('expect "Welcome to Fosta"', "type ana@example.org", "key enter"); says(a, "Your desktop does not say whether there is a proxy, and Fosta does not go past one.", 45); a.do("wait 300"); a.shot("proxy-desk-first"); a.quit()
    a = behind("desk", None, https_proxy=None, http_proxy=None, APP_BUS=address, LANGUAGE="ka", LANG="ka_GE.UTF-8"); says(a, "თქვენი სამუშაო გარემო არ პასუხობს, არის თუ არა პროქსი. Fosta ელოდება, რომ მას გვერდი არ აუაროს.", 9); a.do("size 420 900 1", "wait 400"); a.shot("proxy-desk-broken-ka"); a.quit()
    # The environment goes first
    set_(all=[wall.url()]); a = behind("desk", mail.url(), APP_BUS=address); becomes(lambda: a.model("none")["accounts"][0]["state"] == 0, "what the environment names goes first", 30); a.quit()
    set_(all=[f"http://{PROXY}:3299"]); a = behind("desk", None, https_proxy=None, http_proxy=None, APP_BUS=address, LANGUAGE="ka", LANG="ka_GE.UTF-8"); says(a, OFF_KA + "სამუშაო გარემოს პარამეტრებში მითითებული პროქსით", 20); a.do("size 420 900 1", "wait 400"); a.shot("proxy-desk-ka"); a.quit()
    for x in (mail, pics, wall): x.stop()
    for x in reversed(procs): x.kill(); x.wait()
@test("N02")
def it_refuses_later(): # the account is there, and the office changes its proxy
    p, q, r = Proxy("squid", 3221), Proxy("squid", 3222, (WHO, WORD)), Proxy("squid", 3223, closed=".example.org")
    a = behind("later", p.url()); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 30); a.do('click "Open the inbox"', "wait 1500"); a.quit()
    for name, url, words in (("word", q.url(), f"The proxy {PROXY} wants a name and password."), ("wall", r.url(), f"The proxy {PROXY} refused to connect to"), ("nobody", f"http://{PROXY}:3299", "There is no way out through the proxy")):
        a = behind("later", url); time.sleep(4); says(a, OFF + words, 15); a.shot(f"proxy-later-{name}")
        a.do("theme light", "size 420 900 1.5", "wait 500"); a.shot(f"proxy-later-{name}-narrow"); a.quit()
    a = behind("later", q.url(), LANGUAGE="ka", LANG="ka_GE.UTF-8"); says(a, OFF_KA + f"პროქსი {PROXY} სახელსა და პაროლს ითხოვს.", 15); a.shot("proxy-later-ka"); a.do("size 420 900 1", "wait 500"); a.shot("proxy-later-ka-narrow"); a.quit()
    for x in (p, q, r): x.stop()
sys.exit(kit.run(sys.argv[1:]))
