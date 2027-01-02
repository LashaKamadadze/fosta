"""What does the server make of odd parts in a new letter? Two files of one name with a cid and a header each; a letter as a file; and how long do the files of a deleted draft answer? Nothing of Fosta. part_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="drafts")["id"]
def up(data, kind): return json.loads(a.http(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL), data, kind))["blobId"]
def down(blob):
    try: return a.http(a.session["downloadUrl"].replace("https://localhost:18443", URL).replace("{accountId}", a.id).replace("{blobId}", blob).replace("{name}", "x").replace("{type}", "application/octet-stream"))
    except Exception as e: return f"{type(e).__name__}: {e}"[:100]
def make(name, how):
    r = a.ask("Email/set", create={"e": {"mailboxIds": {box: True}, "keywords": {"$draft": True}, "from": [{"email": "ana@example.org"}], "to": [{"email": "beka@example.org"}], "subject": name, "bodyValues": {"t": {"value": "words"}}, **how}})
    made = (r.get("created") or {}).get("e"); print("==", name, "->", "taken" if made else json.dumps(r.get("notCreated") or r)[:400])
    return made and made["id"]
T = {"partId": "t", "type": "text/plain"}
one, two = up(b"first bytes", "application/octet-stream"), up(b"other bytes", "application/octet-stream")
for way in ("bodyStructure", "lists"):
    for what in ("both", "header", "cid"):
        files = [{"blobId": b, "type": "application/octet-stream", "name": "same.bin", "disposition": "attachment", **({"cid": f"fosta-f-{n}@fosta.invalid"} if what != "header" else {}), **({"header:X-Fosta-File:asText": n} if what != "cid" else {})} for b, n in ((one, "1111"), (two, "2222"))]
        jid = make(f"{way}, {what}", {"bodyStructure": {"type": "multipart/mixed", "subParts": [T] + files}} if way == "bodyStructure" else {"textBody": [T], "attachments": files})
        if not jid: continue
        for props, h in ((["id", "attachments", "bodyStructure"], ["header:X-Fosta-File:asText"]), (["id", "attachments"], ["header:X-Fosta-File:asText"]), (["id", "attachments"], ["header:X-Fosta-File"]), (["id", "attachments", "bodyStructure"], ["headers"]), (["id", "attachments", "bodyStructure"], [])):
            try: got = a.ask("Email/get", ids=[jid], properties=props, bodyProperties=["partId", "blobId", "size", "name", "type", "disposition", "cid"] + h); print("    asked for", props, h); break
            except RuntimeError as x: print("    asked for", props, h, "->", x)
        e = (got.get("list") or [None])[0]
        if not e: print("   ", json.dumps(got)[:500]); continue
        for p in e["attachments"]: print("   ", json.dumps(p, ensure_ascii=False))
        if not e["attachments"]: print("    no attachments;", json.dumps(e.get("bodyStructure"))[:300])
        blobs = [p["blobId"] for p in e["attachments"]]
        if what == "both" and blobs:
            print("    before:", [down(b) for b in blobs]); a.ask("Email/set", destroy=[jid]); print("    destroyed:", [down(b) for b in blobs])
            if way == "lists" or len(sys.argv) < 2: time.sleep(60); print("    after a minute:", [down(b) for b in blobs], "the uploads:", [down(b) for b in (one, two)])
L = b"From: a@example.net\nTo: b@example.net\nSubject: inner\nDate: Fri, 1 Jan 2027 10:00:00 +0000\n\nWords\nof it\n"
for name, data in (("letter, LF", L), ("letter, CRLF", L.replace(b"\n", b"\r\n")), ("letter with Message-ID, CRLF", b"Message-ID: <x@y.example>\r\n" + L.replace(b"\n", b"\r\n")), ("letter with MIME, CRLF", b"MIME-Version: 1.0\r\nContent-Type: text/plain\r\n" + L.replace(b"\n", b"\r\n")), ("letter with 8 bits", L.replace(b"\n", b"\r\n") + "ფოსტა\r\n".encode()), ("no letter at all", b"just words\n")):
    b = up(data, "message/rfc822")
    for kind in ("message/rfc822", "application/octet-stream"):
        for way in ("bodyStructure", "lists"):
            F = {"blobId": b, "type": kind, "name": "letter.eml", "disposition": "attachment"}
            jid = make(f"{name}, as {kind}, {way}", {"bodyStructure": {"type": "multipart/mixed", "subParts": [T, F]}} if way == "bodyStructure" else {"textBody": [T], "attachments": [F]})
            if not jid: continue
            e = a.ask("Email/get", ids=[jid], properties=["attachments", "textBody", "htmlBody"], bodyProperties=["partId", "blobId", "size", "name", "type"])["list"][0]
            print("   ", [(p["name"], p["type"], p["size"], len(data), down(p["blobId"]) == data) for p in e["attachments"]], "text", len(e["textBody"]))
