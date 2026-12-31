#!/usr/bin/env python3
"""The settings of a Stalwart 1.x for the tests, over its own JMAP for administrators. Called by server.sh, once for each new
server: one.py DIR URL HTTP HTTPS SMTP in recovery mode, and after the next start one.py accounts URL NAME ..."""
import json, os, subprocess, sys
D, BASE = sys.argv[1:3]
DEFAULTS = "SERVER_DEFAULTS" in os.environ # keep the limits and bans that every new server has
def call(*calls):
    body = json.dumps({"using": ["urn:ietf:params:jmap:core", "urn:stalwart:jmap"], "methodCalls": [[f"x:{m}", a, str(i)] for i, (m, a) in enumerate(calls)]})
    out = subprocess.run(["curl", "-sS", "-m", "30", "-u", "admin:admin-secret", "-H", "Content-Type: application/json", "--data-binary", "@-", BASE + "/jmap/"], input=body, capture_output=True, text=True)
    r = json.loads(out.stdout)["methodResponses"]
    for m, a, _ in r:
        if m == "error" or any(a.get(k) for k in ("notCreated", "notUpdated", "notDestroyed")): sys.exit(f"one.py: {m}: {json.dumps(a)[:900]}")
    return [a for _, a, _ in r]
def set_one(kind, **values): call((kind + "/set", {"update": {"singleton": values}}))
def make(kind, *what): return [v["id"] for v in call((kind + "/set", {"create": {f"c{i}": w for i, w in enumerate(what)}}))[0]["created"].values()]
def none_of(kind):
    ids = [x["id"] for x in call((kind + "/get", {"ids": None}))[0]["list"]]
    if ids: call((kind + "/set", {"destroy": ids}))
def off(kind):
    ids = [x["id"] for x in call((kind + "/get", {"ids": None}))[0]["list"]]
    call((kind + "/set", {"update": {i: {"enable": False} for i in ids}}))
def text(name): return open(f"{D}/{name}").read()

if D == "accounts": # after the start that follows: only then the rule for passwords is the one from below
    # What it makes for itself at its first real start: not deleted, or it makes them again
    off("Application")          # a web page that it would fetch
    if not DEFAULTS: off("MtaInboundThrottle")   # 25 letters an hour from one to another, 5 a second from one address
    set_one("Asn", **{"@type": "Disabled"}) # lists of networks that it would fetch
    call(("Action/set", {"create": {"r": {"@type": "ReloadSettings"}}}))
    domain = call(("Domain/get", {"ids": None}))[0]["list"][0]["id"]
    make("Account", *[{"@type": "User", "name": u, "domainId": domain, "description": f"{u.capitalize()} Test", "quotas": {"maxDiskQuota": 2000000000}, "credentials": {"0": {"@type": "Password", "secret": f"{u}-secret"}}} for u in sys.argv[3:]])
    print("accounts made")
    sys.exit(0)
if D == "uploads": # one.py uploads URL COUNT BYTES: what one account may upload in an hour
    set_one("Jmap", maxUploadCount=int(sys.argv[3]), uploadQuota=int(sys.argv[4]))
    call(("Action/set", {"create": {"r": {"@type": "ReloadSettings"}}}))
    sys.exit(0)
if D == "limit": # one.py limit URL COUNT SECONDS: so many letters from one domain to one address; COUNT 0: as many as one likes
    count, seconds = int(sys.argv[3]), int(sys.argv[4])
    for x in call(("MtaInboundThrottle/get", {"ids": None}))[0]["list"]:
        if x["description"] == "test": call(("MtaInboundThrottle/set", {"destroy": [x["id"]]}))
    if count: make("MtaInboundThrottle", {"enable": True, "description": "test", "key": {"senderDomain": True, "rcpt": True}, "match": {"match": {}, "else": "true"}, "rate": {"count": count, "period": seconds * 1000}})
    call(("Action/set", {"create": {"r": {"@type": "ReloadSettings"}}}))
    sys.exit(0)
HTTP, HTTPS, SMTP = sys.argv[3:6]
none_of("NetworkListener")
listener = lambda name, port, protocol, tls: {"name": name, "bind": {f"127.0.0.1:{port}": True}, "protocol": protocol, "implicitTls": tls, "useTls": tls}
make("NetworkListener", listener("http", HTTP, "http", False), listener("https", HTTPS, "http", True), listener("smtp", SMTP, "smtp", False))
cert = make("Certificate", {"certificate": {"@type": "Text", "value": text("cert.pem")}, "privateKey": {"@type": "Text", "secret": text("key.pem")}})[0]
manual = {"@type": "Manual"}
domain = make("Domain", {"name": "example.org", "description": "test", "dkimManagement": manual, "dnsManagement": manual, "certificateManagement": manual})[0]
set_one("SystemSettings", defaultHostname="mail.example.org", defaultCertificateId=cert, defaultDomainId=domain)
none_of("Tracer")
make("Tracer", {"@type": "Log", "path": D, "prefix": "stalwart", "rotate": "never", "ansi": False, "level": os.environ.get("STALWART_LOG", "info")})
if not DEFAULTS: set_one("Http", rateLimitAuthenticated=None, rateLimitAnonymous=None)
if not DEFAULTS: set_one("Security", abuseBanRate=None, authBanRate=None, loiterBanRate=None, scanBanRate=None)
set_one("Authentication", minPasswordStrength="zero")
set_one("Sharing", allowDirectoryQueries=True)   # others may be looked up: free and busy, and to share with
set_one("Jmap", eventSourceThrottle=50, pushThrottle=50)
set_one("SpamSettings", enable=False)
set_one("OidcProvider", accessTokenExpiry=600000)   # ten minutes: the shortest it takes
print("settings taken")
