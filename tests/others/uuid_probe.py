"""James: a state that could be one and is none. uuid_probe.py"""
import os, sys, uuid
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
for t, order in (("Mailbox", {"create": {"m": {"name": "Nowhere"}}}), ("Email", {"create": {"e": {"mailboxIds": {box: True}, "subject": "x"}}})):
    for how in ({"update": {}}, order):
        r = a.http("/jmap" if OTHER == "james" else "/jmap/", json.dumps({"using": a.using, "methodCalls": [[t + "/set", {"accountId": a.id, "ifInState": str(uuid.uuid4()), **how}, "0"]]}).encode())
        print(t, list(how), r.decode()[:420])
print("there:", [x["name"] for x in a.boxes()], len(a.emails(box=box)))
