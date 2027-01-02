"""What does the server make of a letter that is imported? bytes.py"""
import os, sys, difflib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana"); box = a.box(role="inbox")["id"]
H = "From: O <o@example.net>\r\nTo: ana@example.org\r\nSubject: S{}\r\nMessage-ID: <b{}@example.net>\r\nDate: Tue, 01 Dec 2026 10:00:00 +0000\r\nMIME-Version: 1.0\r\n"
M = "Content-Type: multipart/mixed; boundary=xx\r\n\r\n--xx\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\nფოსტა\r\n--xx\r\nContent-Type: application/octet-stream; name=n.bin\r\nContent-Transfer-Encoding: base64\r\n\r\nAAAA\r\n--xx--"
for i, (what, body) in enumerate({"plain, no line end": "\r\nwords", "plain": "\r\nwords\r\n", "plain, two ends": "\r\nwords\r\n\r\n", "parts": M + "\r\n", "parts, no line end": M, "bare LF": "\r\none\ntwo\n"}.items()):
    raw = (H.format(i, i) + body).encode()
    up = json.loads(a.http(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL), raw, "message/rfc822"))
    r = a.ask("Email/import", emails={"m": {"blobId": up["blobId"], "mailboxIds": {box: True}}}); made = (r.get("created") or {}).get("m")
    if not made: print(what, r); continue
    got = a.http(a.session["downloadUrl"].replace("https://localhost:18443", URL).replace("{accountId}", a.id).replace("{blobId}", made["blobId"]).replace("{name}", "x").replace("{type}", "message/rfc822"))
    print(what, len(raw), "->", made["size"], len(got), "same" if raw == got else [(t, raw[p:q], got[x:y]) for t, p, q, x, y in difflib.SequenceMatcher(None, raw, got, False).get_opcodes() if t != "equal"])
