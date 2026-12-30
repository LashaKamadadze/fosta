#!/usr/bin/env python3
"""fill.py URL USER COUNT: puts COUNT made-up letters into a mailbox, over JMAP
(Email/set in large batches; SMTP would take minutes)."""
import base64, json, sys, time, urllib.request

url, user, count = sys.argv[1], sys.argv[2], int(sys.argv[3])
auth = "Basic " + base64.b64encode(f"{user}:{user}-secret".encode()).decode()

def ask(path, body=None):
    r = urllib.request.Request(url + path, data=json.dumps(body).encode() if body else None,
                               headers={"Authorization": auth, "Content-Type": "application/json"})
    return json.load(urllib.request.urlopen(r))

account = ask("/jmap/session")["primaryAccounts"]["urn:ietf:params:jmap:mail"]
def call(*calls):
    return ask("/jmap/", {"using": ["urn:ietf:params:jmap:core", "urn:ietf:params:jmap:mail"], "methodCalls": list(calls)})["methodResponses"]

boxes = call(["Mailbox/get", {"accountId": account, "ids": None}, "0"])[0][1]["list"]
inbox = next(b["id"] for b in boxes if b["role"] == "inbox")
start = int(time.time()) - count * 600
names = ["Nino Beridze", "Ana Kapanadze", "Dato Lomidze", "Weekly News", "Build Server", "Eka Gelashvili"]
for at in range(0, count, 500):
    create = {}
    for i in range(at, min(at + 500, count)):
        who = names[i % len(names)]
        create[f"m{i}"] = {
            "mailboxIds": {inbox: True}, "keywords": {"$seen": True} if i % 5 else {},
            "receivedAt": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(start + i * 600)),
            "from": [{"name": who, "email": who.split()[0].lower() + "@example.net"}],
            "to": [{"name": "Big Test", "email": user + "@example.org"}],
            "subject": f"Letter number {i} about {who.split()[-1]}",
            "bodyValues": {"t": {"value": f"This is letter {i}.\nIt says little, but it has to be somewhere among all the others.\n"}},
            "textBody": [{"partId": "t", "type": "text/plain"}]}
    r = call(["Email/set", {"accountId": account, "create": create}, "0"])[0][1]
    if len(r.get("created", {})) != len(create):
        sys.exit(f"fill.py: {json.dumps(r)[:400]}")
