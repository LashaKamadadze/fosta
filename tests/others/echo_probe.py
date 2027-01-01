"""Small questions that other parts of Fosta rely on. echo_probe.py"""
import os, sys, http.client, urllib.parse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana")
def raw(body, conn=None):
    u = urllib.parse.urlparse(URL); c = conn or http.client.HTTPConnection(u.hostname, u.port, timeout=30)
    c.request("POST", "/jmap" if OTHER == "james" else "/jmap/", json.dumps(body), {"Authorization": a.auth, "Content-Type": "application/json"}); r = c.getresponse(); t = r.read(); return r.status, t[:300], c, r.getheader("Connection")
s, t, c, k = raw({"using": ["urn:ietf:params:jmap:core"], "methodCalls": [["Core/echo", {}, "0"]]}); print("Core/echo {}:", s, t, k)
s, t, c, k = raw({"using": ["urn:ietf:params:jmap:core"], "methodCalls": [["Core/echo", {"x": 1}, "0"]]}); print("Core/echo x:", s, t, k)
port = c.sock and c.sock.getsockname()
for i in range(5): s, t, c, k = raw({"using": ["urn:ietf:params:jmap:core"], "methodCalls": [["Core/echo", {}, "0"]]}, c)
print("the same connection after 6 answers:", bool(c.sock) and c.sock.getsockname() == port, k)
