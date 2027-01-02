"""How does the server take a new letter: by bodyStructure, or by textBody, htmlBody and attachments (RFC 8621, 4.6)? Nothing of Fosta. body_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
up = lambda data, kind: json.loads(a.http(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL), data, kind))["blobId"]
png, pdf = up(b"\x89PNG fake picture", "image/png"), up(b"%PDF a file", "application/pdf")
V = {"t": {"value": "plain words"}, "h": {"value": "<p>rich words <img src=\"cid:pic1\"></p>"}}
T, H = {"partId": "t", "type": "text/plain"}, {"partId": "h", "type": "text/html"}
P, F = {"blobId": png, "type": "image/png", "name": "p.png", "cid": "pic1", "disposition": "inline"}, {"blobId": pdf, "type": "application/pdf", "name": "f.pdf", "disposition": "attachment"}
def m(kind, *p): return {"type": kind, "subParts": list(p)}
forms = {
 "bodyStructure, plain": {"bodyStructure": T, "bodyValues": {"t": V["t"]}},
 "bodyStructure, all": {"bodyStructure": m("multipart/mixed", m("multipart/alternative", T, m("multipart/related", H, P)), F), "bodyValues": V},
 "textBody": {"textBody": [T], "bodyValues": {"t": V["t"]}},
 "textBody and htmlBody": {"textBody": [T], "htmlBody": [H], "bodyValues": V},
 "htmlBody": {"htmlBody": [H], "bodyValues": {"h": V["h"]}},
 "all three": {"textBody": [T], "htmlBody": [H], "attachments": [P, F], "bodyValues": V},
 "textBody and attachments": {"textBody": [T], "attachments": [F], "bodyValues": {"t": V["t"]}}}
for name, how in forms.items():
    r = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "keywords": {"$draft": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": name, **how}})
    made = (r.get("created") or {}).get("e"); print("==", name, "->", json.dumps(made or r)[:400])
    if made: print(re.sub(r"\r", "", a.http(a.session["downloadUrl"].replace("https://localhost:18443", URL).replace("{accountId}", a.id).replace("{blobId}", made["blobId"]).replace("{name}", "x").replace("{type}", "message/rfc822")).decode("utf-8", "replace")))
