"""Which of the fields that Fosta gives with a new letter are in it? Nothing of Fosta. head_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
given = {"subject": "Zażółć ფოსტა", "messageId": ["probe1@example.org"], "inReplyTo": ["one@example.net"], "references": ["zero@example.net", "one@example.net"], "sentAt": "2027-01-01T03:10:46+04:00",
         "cc": [{"name": "Cc, One", "email": "cc@example.org"}], "bcc": [{"name": None, "email": "bcc@example.org"}], "replyTo": [{"name": "ფოსტა", "email": "back@example.org"}],
         "header:User-Agent:asText": "Fosta", "header:X-Priority:asText": "1", "header:Importance:asText": "high", "header:X-Fosta-Draft:asText": "sign",
         "header:Disposition-Notification-To:asAddresses": [{"name": None, "email": "ana@example.org"}], "header:Autocrypt": " addr=ana@example.org; keydata=AAAA"}
r = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "keywords": {"$draft": True, "$seen": True}, "from": [{"name": "Ana", "email": "ana@example.org"}], "to": [{"name": None, "email": "beka@example.org"}], "bodyValues": {"t": {"value": "words"}}, "textBody": [{"partId": "t", "type": "text/plain"}], **given}})
made = (r.get("created") or {}).get("e"); print("created" if made else json.dumps(r)[:600])
if made:
    raw = a.http(a.session["downloadUrl"].replace("https://localhost:18443", URL).replace("{accountId}", a.id).replace("{blobId}", a.ask("Email/get", ids=[made["id"]], properties=["blobId"])["list"][0]["blobId"]).replace("{name}", "x").replace("{type}", "message/rfc822"))
    print(raw.decode("utf-8", "replace"))
