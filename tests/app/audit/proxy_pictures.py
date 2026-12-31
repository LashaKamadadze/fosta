"""346, 671: pictures go through the proxy as well, and nowhere else when it does not answer; those at http:// addresses are asked for at https:// only.  RUN=../audit/proxy_pictures.py tests/app/withdraw.sh"""
import os, socket, sys, threading, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana, beka = Server("ana"), Server("beka")
PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGM4YRMFRAwQCgAoDgV5D3pylwAAAABJRU5ErkJggg==")
seen, asked = [], []
def listen(port, log, answer):
    l = socket.create_server(("127.0.0.1", port))
    def one(c):
        head = b""
        while b"\r\n\r\n" not in head:
            m = c.recv(1)
            if not m: return c.close()
            head += m
        log.append(head.decode("latin-1").split("\r\n")[0]); c.sendall(answer(head.decode("latin-1"))); c.close()
    def run():
        while True: threading.Thread(target=one, args=(l.accept()[0],), daemon=True).start()
    threading.Thread(target=run, daemon=True).start()
def proxy(head):
    if head.startswith("CONNECT"): return b"HTTP/1.1 403 No\r\nContent-Length: 0\r\n\r\n"
    if "/again" in head.split("\r\n")[0]: return b"HTTP/1.1 302 There\r\nLocation: http://far.example.net/there.png\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
    return b"HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: %d\r\n\r\n" % len(PNG) + PNG
def names(): # who asks for the address of the picture's server has gone past the proxy
    path = "/etc/hosts"
    open(path, "a").write("127.0.0.1 pics.example.net far.example.net sealed.example.net\n")
@test("346")
def pictures_behind_a_proxy():
    names(); listen(3131, seen, proxy); listen(80, asked, proxy)
    page = '<p>Look</p>' + "".join(f'<img width=200 height=100 src="{u}">' for u in ("http://pics.example.net/one.png", "http://pics.example.net/again", "https://sealed.example.net/two.png"))
    for n, env in enumerate(({"ALL_PROXY": "http://127.0.0.1:3131"}, {"http_proxy": "http://127.0.0.1:3131"}, {"all_proxy": "http://127.0.0.1:3199"})):
        seen.clear(); asked.clear()
        env = {**env, "NO_PROXY": "example.org"} # past a proxy nobody is asked where the server of an address is, so that has to be allowed here
        os.environ.update(env)
        try: a = App(f"pics{n}", size="1280x860")
        finally:
            for k in env: del os.environ[k]
        a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
        becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
        s = f"Pictures {n}"; deliver("ana", s, text=page, headers={"Content-Type": "text/html; charset=utf-8"}); becomes(lambda: a.email(s), "it is here", 15)
        a.do(f'click "Outside, {s}"', "wait 900"); check(not any("GET" in x for x in seen) and not asked, "nothing is fetched before it is allowed", (seen, asked))
        a.do('click "Show pictures"', "wait 3500"); a.shot(f"pics-{n}")
        note(f"{env}: the proxy was asked {seen}; past it {asked}")
        check(not asked, "nobody is asked past the proxy", asked)
        check(not any("GET" in x for x in seen), "nothing is asked for in the clear", seen)
        if n == 0: check(any("CONNECT pics.example.net:443" in x for x in seen) and any("CONNECT sealed.example.net:443" in x for x in seen), "the proxy is asked for them, and only so that it cannot read along", seen)
        a.quit()
sys.exit(kit.run([]))
