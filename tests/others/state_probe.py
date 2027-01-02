"""ifInState and the states: what does the server do with them? Nothing of Fosta. state_probe.py"""
import os, sys, http.client, urllib.parse, uuid
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a, b = Server("ana"), Server("beka")
U = "urn:ietf:params:jmap:"; CAPS = [c for c in a.session["capabilities"]]
u = urllib.parse.urlparse(URL); line = http.client.HTTPConnection(u.hostname, u.port, timeout=30)
def ask(*calls, s=a):
    line.request("POST", "/jmap" if OTHER == "james" else "/jmap/", json.dumps({"using": CAPS, "methodCalls": [[m, {"accountId": s.id, **g}, str(i)] for i, (m, g) in enumerate(calls)]}), {"Authorization": s.auth, "Content-Type": "application/json"})
    r = line.getresponse(); t = r.read()
    try: return [(x[0], x[1]) for x in json.loads(t)["methodResponses"]]
    except Exception: return [("no JMAP", {"status": r.status, "said": t[:200].decode("utf-8", "replace")})] * len(calls)
def short(x): return x[0] + " " + json.dumps(x[1])[:170]
def state(t):
    r = ask((f"{t}/get", {"ids": []}))[0]; return r[1].get("state") if r[0] != "error" else None
print("capabilities:", ", ".join(c.rsplit(":", 1)[-1] for c in CAPS))
TYPES = ["Email", "Mailbox", "EmailSubmission", "Identity", "CalendarEvent", "ContactCard", "Calendar", "AddressBook", "SieveScript", "VacationResponse"]
print("\n1. a state that never was, and nothing to do; 3. the state for ids []")
for t in TYPES:
    g = ask((f"{t}/get", {"ids": []}))[0]
    if g[0] == "error": print(f"  {t}: get: {short(g)}")
    r = ask((f"{t}/set", {"ifInState": "no-such-state", "update": {}}))[0]; st = g[1].get("state")
    k = ask((f"{t}/set", {"ifInState": st, "update": {}}))[0] if st else ("-", {})
    print(f"  {t}: wrong state: {short(r)} | state {st!r} | right state: {short(k)}")
print("  Email/import:", short(ask(("Email/import", {"ifInState": "no-such-state", "emails": {}}))[0]))
print("  Email/copy:", short(ask(("Email/copy", {"ifInState": "no-such-state", "fromAccountId": a.id, "create": {}}))[0]))
print("  Email/copy between two:", short(ask(("Email/copy", {"ifInState": "no-such-state", "fromAccountId": b.id, "create": {}}))[0]))
drafts, inbox = a.box(role="drafts")["id"], a.box(role="inbox")["id"]
new = lambda subject: {"mailboxIds": {drafts: True}, "keywords": {"$draft": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": subject, "bodyValues": {"t": {"value": "words"}}, "textBody": [{"partId": "t", "type": "text/plain"}]}
count = lambda s, box: len(s.emails(box=box))
print("\n2. a real order with a wrong state: is anything done?")
e = ask(("Email/set", {"create": {"e": new("One")}}))[0][1]["created"]["e"]["id"]
r = ask(("Email/set", {"ifInState": "no-such-state", "update": {e: {"keywords/$flagged": True}}}))[0]
print("  star:", short(r), "| is it there:", "$flagged" in ask(("Email/get", {"ids": [e], "properties": ["keywords"]}))[0][1]["list"][0]["keywords"])
was = count(a, drafts); r = ask(("Email/set", {"ifInState": "no-such-state", "create": {"e": new("Two")}, "destroy": [e]}))[0]
print("  create and destroy:", short(r), "| letters before and after:", was, count(a, drafts))
r = ask(("Mailbox/set", {"ifInState": "no-such-state", "create": {"m": {"name": "Nowhere"}}}))[0]; print("  mailbox:", short(r), "| there:", any(x["name"] == "Nowhere" for x in a.boxes()))
raw = b"From: o@example.net\r\nTo: ana@example.org\r\nSubject: Brought\r\nMessage-ID: <br@example.net>\r\nDate: Tue, 01 Dec 2026 10:00:00 +0000\r\n\r\nwords\r\n"
blob = json.loads(a.http(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL), raw, "message/rfc822"))["blobId"]
was = count(a, inbox); r = ask(("Email/import", {"ifInState": "no-such-state", "emails": {"i": {"blobId": blob, "mailboxIds": {inbox: True}}}}))[0]; print("  import:", short(r), "| letters before and after:", was, count(a, inbox))
me = (ask(("Identity/get", {"ids": None}))[0][1].get("list") or [{}])[0].get("id")
sub = lambda st, extra={}: ("EmailSubmission/set", {**({"ifInState": st} if st else {}), "create": {"s": {"emailId": e, "identityId": me, "envelope": {"mailFrom": {"email": "ana@example.org"}, "rcptTo": [{"email": "beka@example.org"}]}}}, **extra})
r = ask(sub("no-such-state"))[0]; time.sleep(4); print("  sending:", short(r), "| arrived at beka:", len(b.emails("One")))
r = ask(("Email/set", {"ifInState": "no-such-state", "update": {e: {"keywords/$flagged": True}}}), sub(None))
time.sleep(4); print("  Email/set with a wrong state, and in the same request a sending without one:", short(r[0]), "|", short(r[1]), "| arrived:", len(b.emails("One")))
print("\n3. and 5. what a set does to the states")
ALL = ["Email", "Mailbox", "Thread", "EmailSubmission"]
def step(what, *calls):
    before = {t: state(t) for t in ALL}; r = ask(*calls)[0]; after = {t: state(t) for t in ALL}; time.sleep(3); later = {t: state(t) for t in ALL}
    print(f"  {what}: {r[0]} {'' if r[0] != 'error' else json.dumps(r[1])[:160]} oldState is the state before: {r[1].get('oldState') == before['Email' if r[0].startswith('Email/') else 'EmailSubmission']}, newState is the state after: {r[1].get('newState') == after['Email' if r[0].startswith('Email/') else 'EmailSubmission']}")
    print("     changed at once:", [t for t in ALL if before[t] != after[t]], "| in the next 3 s:", [t for t in ALL if after[t] != later[t]])
e = ask(("Email/set", {"create": {"e": new("Three")}}))[0][1]["created"]["e"]["id"]; time.sleep(1)
step("star, with the right state", ("Email/set", {"ifInState": state("Email"), "update": {e: {"keywords/$flagged": True}}}))
step("read or unread", ("Email/set", {"ifInState": state("Email"), "update": {e: {"keywords/$seen": True}}}))
step("the same star once more", ("Email/set", {"ifInState": state("Email"), "update": {e: {"keywords/$flagged": True}}}))
step("sending", sub(None)); step("sending, with onSuccessUpdateEmail", sub(None, {"onSuccessUpdateEmail": {"#s": {"keywords/$draft": None}}}))
s = state("EmailSubmission"); r = ask(sub(s))[0]; print("  sending with the right state:", short(r))
st = state("Email"); r = ask(("Email/set", {"ifInState": st, "update": {e: {"keywords/$answered": True}}}), ("Email/set", {"ifInState": st, "update": {e: {"keywords/$answered": None}}})); print("  two with one state in one request:", short(r[0]), "|", short(r[1]))
print("\n4. examples:", {t: state(t) for t in ALL}, "sessionState", a.session.get("state"), "| of beka:", {t: ask((f"{t}/get", {"ids": []}), s=b)[0][1].get("state") for t in ALL})
sock = line.sock and line.sock.getsockname(); ask(("Mailbox/get", {"ids": []})); print("\n6. one connection for all of this:", bool(line.sock) and line.sock.getsockname() == sock)
