#!/usr/bin/env python3
"""The person in the browser of a Stalwart 1.x: signs in on the page and allows what is asked. The page does the same over /api/auth.
    allow.py NAME ADDRESS     ADDRESS: what the program has opened; what comes of it goes back to the program, on this computer
    allow.py NAME CODE        a code to type in, like ABCD-EFGH
Prints the names of the rights that were asked for."""
import json, os, subprocess, sys, urllib.parse as U
who, what = sys.argv[1:3]
def post(d):
    out = subprocess.run(["curl", "-sS", "-m", "10", "-H", "Content-Type: application/json", "--data", json.dumps(d), os.environ["URL"] + "/api/auth"], capture_output=True, text=True).stdout
    return json.loads(out)
me = {"accountName": f"{who}@example.org", "accountSecret": f"{who}-secret"}
if "://" not in what:
    r = post({"type": "authDevice", **me, "code": what, "consent": True})
    sys.exit(0 if r["type"] == "verified" else f"allow.py: {r}")
query = U.urlparse(what).query
r = post({"type": "authCode", **me, "query": query})
if r["type"] == "consentRequired": r = post({"type": "authConsent", "token": r["token"], "query": query, "consent": True})
if "location" not in r: sys.exit(f"allow.py: {r}")
to = U.urlparse(r["location"])
print(" ".join(U.parse_qs(query).get("scope", [])), "error" in U.parse_qs(to.query) and to.query or "")
if to.hostname != "127.0.0.1": sys.exit(f"allow.py: it leads to {to.hostname}")
subprocess.run(["curl", "-sS", "-m", "10", "-o", "/dev/null", r["location"]], check=True)
