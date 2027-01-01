"""Contacts at this server, with nothing of Fosta. cards_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana")
def go(m, **k):
    try: r = a.ask(m, **k)
    except Exception as e: r = str(e)
    print(m, json.dumps(k)[:260], "->", json.dumps(r)[:700], flush=True); return r
go("AddressBook/get", ids=None)
r = go("ContactCard/set", create={"x": {"@type": "Card", "version": "1.0", "name": {"full": "Nino"}, "emails": {"1": {"address": "nino@example.net"}}, "addressBookIds": {"Default": True}}})
i = r["created"]["x"]["id"] if isinstance(r, dict) and r.get("created") else None
for p in ({"phones": {"p1": {"number": "+995 555 01 00 14"}}}, {"phones": {"p1": {"@type": "Phone", "number": "+995 555 01 00 14"}}}, {"phones/p1": {"number": "+995 555 01 00 15"}}): go("ContactCard/set", update={i: p}); go("ContactCard/get", ids=[i], properties=["phones", "name", "addressBookIds"])
go("ContactCard/changes", sinceState="0")
print("--- as Fosta makes one")
u = "urn:uuid:3a8911b1-9118-4b17-a752-28113830e23a"
go("ContactCard/set", create={"x": {"@type": "Card", "version": "1.0", "uid": u, "name": {"full": "Nino Beridze"}, "emails": {"1": {"@type": "EmailAddress", "address": "nino@example.net", "contexts": {"private": True}}}, "addressBookIds": {"Default": True}}})
go("ContactCard/set", update={u: {"notes": {"f1": {"@type": "Note", "note": "Allergic to walnuts"}}}})
go("ContactCard/set", update={u: {"phones": {"p1": {"number": "+995 555 01 00 14"}}}}); go("ContactCard/get", ids=[u])
go("ContactCard/set", update={u: {"anniversaries": {"f62d36bd": {"@type": "Anniversary", "kind": "birth", "date": {"@type": "PartialDate", "year": 1991, "month": 5, "day": 14}}}}})
go("ContactCard/set", update={u: {"phones": {"p1": {"number": "+995 555 01 00 14"}}}}); go("ContactCard/get", ids=[u])
