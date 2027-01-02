"""Can one share at this server at all, with nothing of Fosta? share_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a, b = Server("ana"), Server("beka")
def go(s, m, **k):
    try: r = s.ask(m, **k)
    except Exception as e: r = str(e)
    print(m, json.dumps(k)[:200], "->", json.dumps(r)[:900], flush=True); return r
go(a, "Principal/query", filter=None); go(a, "Principal/query", filter={"email": "beka@example.org"}); go(a, "Principal/query", filter={"text": "beka"}); go(a, "Principal/get", ids=["beka", "ana", "nobody"])
box = go(a, "Mailbox/set", create={"m": {"name": "Common", "parentId": None}})["created"]["m"]["id"]
who = b.id
go(a, "Mailbox/set", update={box: {"shareWith": {who: {"mayReadItems": True, "mayAddItems": True, "mayRemoveItems": False, "maySetSeen": True, "maySetKeywords": True, "mayCreateChild": False, "mayRename": False, "mayDelete": False, "maySubmit": False}}}})
go(a, "Mailbox/set", update={box: {f"shareWith/{who}": {"mayReadItems": True}}}); go(a, "Mailbox/get", ids=[box], properties=["name", "shareWith", "myRights", "rights"])
time.sleep(1); s = json.loads(b.http(("/jmap/" if OTHER == "cyrus" else "/jmap/session"))); print("beka's accounts", json.dumps({k: {"name": v["name"], "caps": list(v["accountCapabilities"])} for k, v in s["accounts"].items()})[:900])
for k in s["accounts"]:
    if k != b.id: go(b, "Mailbox/get", accountId=k, ids=None, properties=["name", "myRights"])
c = go(a, "Calendar/get", ids=None)
if isinstance(c, dict) and c.get("list"):
    c = c["list"][0]["id"]; go(a, "Calendar/set", update={c: {f"shareWith/{who}": {"mayReadFreeBusy": True, "mayReadItems": True}}}); go(a, "Calendar/get", ids=[c], properties=["name", "shareWith"])
print("--- and the other way: beka shares hers with ana")
c = go(b, "Calendar/get", ids=None, properties=["name"])
if isinstance(c, dict) and c.get("list"):
    c = c["list"][0]["id"]; go(b, "Calendar/set", update={c: {f"shareWith/{a.id}": {"mayReadFreeBusy": True, "mayReadItems": True, "mayWriteAll": True}}}); time.sleep(1)
    go(a, "Principal/query", filter=None); go(a, "Principal/query", filter={"email": "beka@example.org"}); go(a, "Principal/query", filter={"text": "beka"})
    s = json.loads(a.http("/jmap/")); print("ana's accounts", json.dumps({k: {"name": v["name"], "personal": v["isPersonal"], "caps": list(v["accountCapabilities"])} for k, v in s["accounts"].items()})[:900])
    for k in s["accounts"]:
        if k != a.id: go(a, "Calendar/get", accountId=k, ids=None)
