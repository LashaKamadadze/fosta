"""Which name does the server take for a letter that waits: hold.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]; me = a.ask("Identity/get", ids=None)["list"][0]
for p in ("HOLDFOR", "holdFor", "holdfor", "HOLDUNTIL", "holdUntil"):
    m = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": p, "textBody": [{"partId": "t", "type": "text/plain"}], "bodyValues": {"t": {"value": "x"}}}})["created"]["e"]["id"]
    v = "600" if "OR" in p.upper()[-3:] else time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + 600))
    try: print(p, json.dumps(a.ask("EmailSubmission/set", create={"s": {"identityId": me["id"], "emailId": m, "envelope": {"mailFrom": {"email": "ana@example.org", "parameters": {p: v}}, "rcptTo": [{"email": "beka@example.org"}]}}}))[:400])
    except Exception as e: print(p, e)
time.sleep(3); print("arrived:", [e["subject"] for e in Server("beka").emails()])
