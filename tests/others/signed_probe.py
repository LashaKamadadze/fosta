"""Does the signed part of a letter come over byte for byte, when it is imported, sent, and there? Nothing of Fosta. signed_probe.py"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a, b = Server("ana"), Server("beka"); box = a.box(role="drafts")["id"]
def get(s, blob): return s.http(s.session["downloadUrl"].replace("https://localhost:18443", URL).replace("{accountId}", s.id).replace("{blobId}", blob).replace("{name}", "x").replace("{type}", "message/rfc822"))
H = "From: Ana <ana@example.org>\r\nTo: beka@example.org\r\nSubject: S{}\r\nMessage-ID: <s{}@example.org>\r\nDate: Tue, 01 Dec 2026 10:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/signed; protocol=\"application/pgp-signature\"; micalg=pgp-sha512; boundary=out\r\n\r\n--out\r\n"
T = "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\nWords =E1=83=A4\r\n"
A = "Content-Type: application/octet-stream; name=n.bin\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=n.bin\r\n\r\nAAAA\r\n"
R = "Content-Type: multipart/alternative; boundary=alt\r\n\r\n--alt\r\n" + T + "\r\n--alt\r\nContent-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n<p>Words</p>\r\n\r\n--alt--\r\n"
S = "\r\n--out\r\nContent-Type: application/pgp-signature; name=signature.asc\r\n\r\n-----BEGIN PGP SIGNATURE-----\r\n\r\nxx\r\n-----END PGP SIGNATURE-----\r\n\r\n--out--\r\n"
mixed = lambda first: "Content-Type: multipart/mixed; boundary=in\r\n\r\n--in\r\n" + first + "\r\n--in\r\n" + A + "\r\n--in--\r\n"
def inner(raw): i = raw.index(b"--out\r\n") + 7; return raw[i:raw.index(b"\r\n--out\r\n", i)]
for i, (what, part) in enumerate({"text": T, "alternative": R, "mixed, text": mixed(T), "mixed, alternative": mixed(R)}.items()):
    raw = (H.format(i, i) + part + S).encode()
    up = json.loads(a.http(a.session["uploadUrl"].replace("{accountId}", a.id).replace("https://localhost:18443", URL), raw, "message/rfc822"))
    r = a.ask("Email/import", emails={"m": {"blobId": up["blobId"], "mailboxIds": {box: True}, "keywords": {"$draft": True}}}); made = (r.get("created") or {}).get("m")
    if not made: print(what, r); continue
    got = get(a, made["blobId"])
    print(what, "imported:", "the signed part is the same" if inner(got) == inner(raw) else (inner(raw), inner(got)))
    me = a.ask("Identity/get", ids=None)["list"][0]["id"]
    r = a.ask("EmailSubmission/set", create={"s": {"emailId": made["id"], "identityId": me, "envelope": {"mailFrom": {"email": "ana@example.org"}, "rcptTo": [{"email": "beka@example.org"}]}}})
    if not r.get("created"): print("   not sent:", json.dumps(r)[:300]); continue
    e = until(lambda: b.email(f"S{i}", full=True), 20)
    if not e: print("   it did not arrive"); continue
    there = get(b, b.ask("Email/get", ids=[e["id"]], properties=["blobId"])["list"][0]["blobId"])
    print("   at beka:", "the signed part is the same" if inner(there) == inner(raw) else (inner(raw), inner(there)))
