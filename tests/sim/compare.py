#!/usr/bin/env python3
"""Asks the simulated server and a real Stalwart the same questions, and compares the answers. Started by compare.sh.
    compare.py OURS REAL        both as http://127.0.0.1:PORT
Names that each server gives (ids, states, blobs) become the order in which they were seen, and what is only left out (IGNORE)
does not count. Every other difference is printed; the exit code is the number of them, or 1."""
import base64, http.client, json, re, sys, time

IGNORE = {"sessionState", "size", "myRights", "shareWith", "receivedAt", "sendAt", "sentAt", "updatedProperties", "queryState", "description", "uidValidity", "threadsPerMailbox"}
ALICE = "Basic " + base64.b64encode(b"ana:ana-secret").decode()
USING = ["urn:ietf:params:jmap:core", "urn:ietf:params:jmap:mail", "urn:ietf:params:jmap:submission"]

class Server:
    def __init__(self, url):
        self.host = url.split("//")[1]
        self.names, self.seen = {}, {}
        self.session = json.loads(self.http("GET", "/jmap/session")[1])
        self.id = self.session["primaryAccounts"][USING[1]]
        self.name(self.id, "account")
    def http(self, method, path, body=None, kind="application/json", auth=ALICE):
        c = http.client.HTTPConnection(self.host, timeout=20)
        c.request(method, re.sub(r"^https?://[^/]+", "", path), body, {"Authorization": auth, "Content-Type": kind})
        r = c.getresponse()
        out = r.status, r.read()
        c.close()
        return out
    def ask(self, calls):
        status, body = self.http("POST", "/jmap/", json.dumps({"using": USING, "methodCalls": calls}))
        return json.loads(body)["methodResponses"] if status == 200 else [["HTTP", {"status": status}, ""]]
    def name(self, value, kind):
        if (kind, value) not in self.names:
            self.seen[kind] = self.seen.get(kind, 0) + 1
            self.names[kind, value] = f"<{kind} {self.seen[kind]}>"
        return self.names[kind, value]
OF = {"emailId": "Email", "threadId": "Thread", "blobId": "blob", "accountId": "account", "identityId": "Identity"}
def plain(s, v, kind, key=None):
    """An answer as both should give it. kind: what the method is about; key: where it stands"""
    if isinstance(v, dict):
        out = {}
        for k, x in v.items():
            if k in IGNORE or (k.startswith("$has") and x is True) or k in ("state", "oldState", "newState"): continue
            if k == "undoStatus" and "sendAt" in v: continue          # 1.3 says "pending" of what is just leaving
            named = s.name(k, "Mailbox") if key == "mailboxIds" else s.name(k, kind) if key in ("updated", "notUpdated", "notDestroyed") else k
            out[named] = plain(s, x, kind, k)
        return out
    if isinstance(v, list):
        v = [plain(s, x, kind, key) for x in v]
        return sorted(v, key=json.dumps) if key in ("created", "updated", "destroyed", "notFound", "ids", "list") else v
    if isinstance(v, str):
        if key in OF: return s.name(v, OF[key])
        if key in ("id", "ids", "created", "updated", "destroyed", "notFound"): return s.name(v, kind)
        if key and key.startswith("header:Content-Type"): return re.sub(r'boundary="?[^";]*"?', "boundary", re.sub(r"\s+", " ", v)).strip().rstrip(";")
        if key in ("smtpReply", "delivered"): return "?"                                     # 0.15 says Queued, 1.3 says OK
    return v
def answers(s, r): return [[m, plain(s, a, m.split("/")[0]), i] for m, a, i in r]

def play(s):
    """What the program asks for when it writes and sends, and the questions at the edge of that. Yields (title, answer)"""
    def one(title, *calls):
        r = s.ask([[m, {"accountId": s.id, **a}, str(i)] for i, (m, a) in enumerate(calls)])
        return title, r
    title, r = one("mailboxes", ("Mailbox/get", {"ids": None}))
    box = {b["role"]: b["id"] for b in r[0][1]["list"]}
    for role in ("inbox", "drafts", "sent", "junk", "trash"): s.name(box[role], "Mailbox")
    yield title, r
    yield one("who writes", ("Identity/get", {"ids": None, "properties": ["id", "name", "email"]}))
    state = s.ask([["Email/get", {"accountId": s.id, "ids": []}, "0"]])[0][1]["state"]
    yield one("nothing there yet", ("Email/get", {"ids": []}), ("Email/query", {"limit": 1, "calculateTotal": True}))
    meta = ["id", "threadId", "mailboxIds", "keywords", "from", "to", "cc", "bcc", "replyTo", "subject", "hasAttachment", "preview", "messageId", "inReplyTo", "references", "attachments", "header:List-Id", "header:Content-Type"]
    def draft(mid, text, **more):
        return {"mailboxIds": {box["drafts"]: True}, "keywords": {"$seen": True, "$draft": True}, "from": [{"name": "Ana Test", "email": "ana@example.org"}], "to": [{"name": None, "email": "beka@example.org"}], "subject": "First",
                "messageId": [mid], "sentAt": "2026-12-29T20:31:45+04:00", "header:User-Agent:asText": "Fosta", "bodyValues": {"t": {"value": text}, "h": {"value": f"<div>{text}</div>"}},
                "bodyStructure": {"type": "multipart/alternative", "subParts": [{"partId": "t", "type": "text/plain"}, {"partId": "h", "type": "text/html"}]}, **more}
    def made(r, key, what="created"): return r[0][1].get(what, {}).get(key, {}).get("id", "none")
    title, r = one("a draft is made", ("Email/set", {"create": {"d": draft("one@example.org", "words of the first")}}))
    first = made(r, "d"); yield title, r
    yield one("and read", ("Email/get", {"ids": [first], "properties": meta, "bodyProperties": ["type", "name"]}))
    yield one("its words", ("Email/get", {"ids": [first], "properties": ["id", "bodyValues", "textBody", "htmlBody", "attachments"], "bodyProperties": ["partId", "type"], "fetchTextBodyValues": True, "fetchHTMLBodyValues": True}))
    yield one("what has changed", ("Email/changes", {"sinceState": state, "maxChanges": 500}), ("Email/get", {"#ids": {"resultOf": "0", "name": "Email/changes", "path": "/created"}, "properties": ["id", "subject"]}),
              ("Email/get", {"#ids": {"resultOf": "0", "name": "Email/changes", "path": "/updated"}, "properties": ["id"]}))
    title, r = one("the next version", ("Email/set", {"create": {"d": draft("two@example.org", "words of the second, and more", cc=[{"name": "Dato T", "email": "dato@example.org"}], bcc=[{"name": None, "email": "big@example.org"}], inReplyTo=["one@example.org"], references=["one@example.org"])}}))
    second = made(r, "d"); yield title, r
    yield one("has all of it", ("Email/get", {"ids": [second], "properties": meta, "bodyProperties": ["type", "name"]}))
    yield one("the one before goes, and one that is not there", ("Email/set", {"destroy": [first, "zzzz"]}))
    yield one("it is gone", ("Email/get", {"ids": [first, second], "properties": ["id", "subject"]}))
    yield one("drafts by their keyword", ("Email/query", {"filter": {"hasKeyword": "$draft"}, "sort": [{"property": "receivedAt", "isAscending": False}], "position": 0, "limit": 200}), ("Email/get", {"#ids": {"resultOf": "0", "name": "Email/query", "path": "/ids"}, "properties": ["id", "messageId"]}))
    yield one("drafts by their mailbox", ("Email/query", {"filter": {"inMailbox": box["drafts"]}, "limit": 50}))
    yield one("none in Sent", ("Email/query", {"filter": {"inMailbox": box["sent"]}, "limit": 50, "calculateTotal": True}))
    yield one("a keyword goes on", ("Email/set", {"update": {second: {"keywords/$fosta-tried": True}}}), ("Email/get", {"ids": [second], "properties": ["id", "keywords"]}))
    yield one("and off", ("Email/set", {"update": {second: {"keywords/$fosta-tried": None}}}), ("Email/get", {"ids": [second], "properties": ["id", "keywords"]}))
    yield one("a letter that is not there is changed", ("Email/set", {"update": {"zzzz": {"keywords/$seen": True}}}))
    env = {"mailFrom": {"email": "ana@example.org"}, "rcptTo": [{"email": "beka@example.org"}, {"email": "dato@example.org"}]}
    me = s.ask([["Identity/get", {"accountId": s.id, "ids": None}, "0"]])[0][1]["list"][0]["id"]
    after = {"#s": {f"mailboxIds/{box['drafts']}": None, f"mailboxIds/{box['sent']}": True, "keywords/$draft": None}}
    title, r = one("nobody sent anything", ("EmailSubmission/query", {"filter": {"emailIds": [second]}})); yield title, r
    title, r = one("it is sent", ("EmailSubmission/set", {"create": {"s": {"identityId": me, "emailId": second, "envelope": env}}, "onSuccessUpdateEmail": after}))
    sub = made(r, "s"); yield title, r
    time.sleep(.5)
    yield one("and lies in Sent", ("Email/get", {"ids": [second], "properties": ["id", "mailboxIds", "keywords"]}))
    yield one("the note of it", ("EmailSubmission/get", {"ids": [sub], "properties": ["id", "undoStatus", "deliveryStatus"]}))
    yield one("found by its letter", ("EmailSubmission/query", {"filter": {"emailIds": [second]}}))
    yield one("none is pending", ("EmailSubmission/query", {"filter": {"undoStatus": "pending"}}))
    yield one("too late to call it off", ("EmailSubmission/set", {"update": {sub: {"undoStatus": "canceled"}}}))
    yield one("a letter that is not there is sent", ("EmailSubmission/set", {"create": {"s": {"identityId": me, "emailId": "zzzz", "envelope": env}}}))
    yield one("a letter to nobody", ("EmailSubmission/set", {"create": {"s": {"identityId": me, "emailId": second, "envelope": {"mailFrom": env["mailFrom"], "rcptTo": []}}}}))
    yield one("the note goes", ("EmailSubmission/set", {"destroy": [sub, "zzzz"]}), ("EmailSubmission/get", {"ids": [sub], "properties": ["id"]}))
    raw = ("From: Ana Test <ana@example.org>\r\nTo: beka@example.org\r\nSubject: Shut\r\nMessage-ID: <three@example.org>\r\nDate: Tue, 29 Dec 2026 16:31:45 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"; boundary=b\r\n\r\n"
           "--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n--b\r\nContent-Type: application/octet-stream; name=\"encrypted.asc\"\r\n\r\n-----BEGIN PGP MESSAGE-----\r\nabc\r\n-----END PGP MESSAGE-----\r\n--b--\r\n").encode()
    status, body = s.http("POST", s.session["uploadUrl"].replace("{accountId}", s.id), raw, "message/rfc822")
    up = json.loads(body); yield "a finished letter is uploaded", [["Blob/upload", {k: v for k, v in up.items() if k != "type"}, str(status)]]
    status, body = s.http("GET", s.session["downloadUrl"].replace("{accountId}", s.id).replace("{blobId}", up["blobId"]).replace("{name}", "x").replace("{type}", "text/plain"))
    yield "and comes back as it was", [["download", {"same": body == raw}, str(status)]]
    title, r = one("it is imported", ("Email/import", {"emails": {"e": {"blobId": up["blobId"], "mailboxIds": {box["drafts"]: True}, "keywords": {"$seen": True, "$draft": True, "fosta-part-1": True}}}}))
    third = made(r, "e"); yield title, r
    yield one("and read", ("Email/get", {"ids": [third], "properties": meta, "bodyProperties": ["type", "name"]}))
    yield one("a blob that nobody has", ("Email/import", {"emails": {"e": {"blobId": "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", "mailboxIds": {box["drafts"]: True}, "keywords": {}}}}))
    forgotten = up["blobId"][:3] + ("b" if up["blobId"][3:4] != "b" else "c") + up["blobId"][4:] if len(up["blobId"]) > 20 else up["blobId"][0] + "99999"
    yield one("a blob that it has forgotten", ("Email/import", {"emails": {"e": {"blobId": forgotten, "mailboxIds": {box["drafts"]: True}, "keywords": {}}}}))
    title, r = one("one more draft", ("Email/set", {"create": {"d": draft("four@example.org", "to be deleted")}}))
    fourth = made(r, "d"); yield title, r
    seen = s.ask([["Email/get", {"accountId": s.id, "ids": [fourth], "properties": ["id", "keywords"]}, "0"]])[0][1]["state"]
    yield one("it is sent by somebody else", ("Email/set", {"update": {fourth: {"keywords/$draft": None}}}))
    yield one("and deleted by who has not seen that", ("Email/set", {"ifInState": seen, "destroy": [fourth]}), ("Email/get", {"ids": [fourth], "properties": ["id", "keywords"]}))
    seen = s.ask([["Email/get", {"accountId": s.id, "ids": [fourth], "properties": ["id"]}, "0"]])[0][1]["state"]
    yield one("and by who has", ("Email/set", {"ifInState": seen, "destroy": [fourth]}), ("Email/get", {"ids": [fourth], "properties": ["id"]}))
    yield one("a method that nobody has", ("Email/frobnicate", {}))
    yield one("a reference to nothing", ("Email/get", {"#ids": {"resultOf": "7", "name": "Email/query", "path": "/ids"}}))
    hold = {"mailFrom": {"email": "ana@example.org", "parameters": {"HOLDFOR": "600"}}, "rcptTo": [{"email": "beka@example.org"}]}
    title, r = one("one for later", ("EmailSubmission/set", {"create": {"s": {"identityId": me, "emailId": third, "envelope": hold}}}))
    later = made(r, "s"); yield title, r
    yield one("it waits", ("EmailSubmission/get", {"ids": [later], "properties": ["id", "undoStatus"]}), ("EmailSubmission/query", {"filter": {"undoStatus": "pending"}}))
    yield one("asked for in other ways", ("EmailSubmission/query", {"filter": {"undoStatus": "final"}}), ("EmailSubmission/query", {"limit": 500}), ("EmailSubmission/query", {"position": 1, "limit": 500}), ("EmailSubmission/get", {"ids": None, "properties": ["id", "undoStatus"]}))
    yield one("and is called off", ("EmailSubmission/set", {"update": {later: {"undoStatus": "canceled"}}}), ("EmailSubmission/get", {"ids": [later], "properties": ["id", "undoStatus"]}))
    yield one("found by what became of it", ("EmailSubmission/query", {"filter": {"undoStatus": "canceled"}}), ("EmailSubmission/query", {"filter": {"undoStatus": "final"}}), ("EmailSubmission/query", {}))
    yield one("and once more", ("EmailSubmission/set", {"update": {later: {"undoStatus": "canceled"}}}), ("EmailSubmission/get", {"ids": [later], "properties": ["id", "undoStatus"]}))
    yield one("its note goes, and once more", ("EmailSubmission/set", {"destroy": [later]}), ("EmailSubmission/set", {"update": {later: {"undoStatus": "canceled"}}}), ("EmailSubmission/get", {"ids": [later], "properties": ["id", "undoStatus"]}))
    yield one("all that is left", ("Email/changes", {"sinceState": state, "maxChanges": 500}), ("Mailbox/get", {"ids": [box["drafts"], box["sent"]], "properties": ["id", "name", "role", "totalEmails", "unreadEmails"]}))
    yield "without a password", [["session", {}, str(s.http("GET", "/jmap/session", auth="Basic eDp5")[0])]]

def diff(a, b, at=""):
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a: yield f"{at}/{k}: only the real one has it: {json.dumps(b[k])[:120]}"
            elif k not in b: yield f"{at}/{k}: only ours has it: {json.dumps(a[k])[:120]}"
            else: yield from diff(a[k], b[k], f"{at}/{k}")
    elif isinstance(a, list) and isinstance(b, list) and len(a) == len(b):
        for i, (x, y) in enumerate(zip(a, b)): yield from diff(x, y, f"{at}/{i}")
    elif a != b: yield f"{at}: ours {json.dumps(a)[:140]}, the real one {json.dumps(b)[:140]}"

ours, real = Server(sys.argv[1]), Server(sys.argv[2])
asked = wrong = 0
for (title, a), (title2, b) in zip(play(ours), play(real), strict=True):
    asked += 1
    d = list(diff(answers(ours, a), answers(real, b)))
    if d: wrong += 1; print(f"DIFFERS  {title}"); [print("    " + x) for x in d[:12]]
print(f"{asked} questions, {wrong} answered in another way")
sys.exit(1 if wrong else 0)
