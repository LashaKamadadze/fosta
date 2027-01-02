"""Does the server take a file with nothing in it? empty_probe.py"""
import os, sys, http.client, urllib.parse
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
u = urllib.parse.urlparse(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL)); print(URL, u.path)
for what, head, body in (("length 0", {"Content-Length": "0"}, b""), ("chunked, empty", {"Transfer-Encoding": "chunked"}, b"0\r\n\r\n"), ("length 0, json", {"Content-Length": "0", "Accept": "application/json"}, b""), ("one byte", {"Content-Length": "1"}, b"x")):
    c = http.client.HTTPConnection(u.hostname, u.port); c.putrequest("POST", u.path); c.putheader("Authorization", a.auth); c.putheader("Content-Type", "text/plain")
    for k, v in head.items(): c.putheader(k, v)
    c.endheaders(); c.send(body); r = c.getresponse(); print(what, r.status, r.read()[:200])
r = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "subject": "x", "bodyValues": {"t": {"value": "words"}, "f": {"value": ""}}, "textBody": [{"partId": "t", "type": "text/plain"}], "attachments": [{"partId": "f", "type": "text/plain", "name": "empty.txt", "disposition": "attachment"}]}}); print("a part of no words", json.dumps(r)[:400])
if r.get("created"): print(json.dumps(a.ask("Email/get", ids=[r["created"]["e"]["id"]], properties=["id", "attachments", "textBody"])["list"])[:600])
r = a.ask("Blob/upload", create={"b": {"data": [{"data:asText": ""}], "type": "text/plain"}}) if any("blob" in c for c in a.session["capabilities"]) else "no Blob/upload"; print(r)
