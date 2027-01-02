"""Which properties may be asked of a letter? ask_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
jid = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "subject": "x", "bodyValues": {"t": {"value": "words"}}, "textBody": [{"partId": "t", "type": "text/plain"}]}})["created"]["e"]["id"]
for props, body in ((["id", "bodyStructure"], None), (["id", "bodyStructure"], ["partId", "type"]), (["id", "bodyStructure"], ["partId", "header:X-A:asText"]), (["id", "attachments"], ["partId", "header:X-A:asText"]), (["textBody"], ["partId"]), (["id", "textBody"], ["partId"]), (["id", "textBody"], ["type"]), (["id", "textBody"], ["partId", "headers"]), (["id", "textBody"], ["partId", "header:Content-Type"]), (["textBody"], None), (["subject"], None), (["id", "bodyStructure"], ["partId", "blobId", "size", "name", "type", "charset", "disposition", "cid", "language", "location", "subParts"])):
    try: r = "taken " + json.dumps(a.ask("Email/get", ids=[jid], properties=props, **({"bodyProperties": body} if body else {}))["list"])[:200]
    except RuntimeError as e: r = str(e)[:200]
    print(props, body, "->", r)
