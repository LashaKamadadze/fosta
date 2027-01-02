"""Turns what NIST's PKITS (public domain) and x509-limbo (github.com/C2SP/x509-limbo, Apache 2.0) ask about lists of withdrawn certificates into what
tests/test_crl.c reads:

  root BASE64                     the one that all letters of PKITS lead to
  letter NAME GOOD BYTES          1: it says "not withdrawn", signed well; 0: it must not. Then the letter, as it is, of so many bytes, and a line end
  case ID GOOD TIME LEAF ROOTS LISTS     of x509-limbo: seconds since 1970, then base64, several with a comma between
  all LETTERS CASES               how many there are

  make_lists.py PKITS limbo.json     PKITS: the unpacked PKITS_data.zip
Run it with python3 -I: the files are data that others wrote.
"""
import json, os, re, sys
from datetime import datetime

# The sections 4.4 (lists), 4.5 (self-issued certificates, with keys of their own for lists), 4.14 (places, reasons, lists that others keep), 4.15 (deltas)
ASKED = re.compile(r"MissingCRL|Revoked|BadCRL|WrongCRL|TwoCRLs|UnknownCRL|OldCRL|CRLnextUpdate|SerialNumber|SeparateCertificate|BasicSelfIssued|distributionPoint|DistributionPoint|onlyContains|onlySome"
                   r"|IDPwith|cRLIssuer|[dD]eltaCRL")


def der(pem):
    return "".join(pem.split("-----")[2].split())


def main():
    folder = next(d for d, s, f in os.walk(sys.argv[1]) if "smime" in s)
    import base64
    with open(os.path.join(folder, "certs", "TrustAnchorRootCertificate.crt"), "rb") as f:
        print("root", base64.b64encode(f.read()).decode())
    letters = 0
    for file in sorted(os.listdir(os.path.join(folder, "smime"))):
        name = file[len("Signed"):-len(".eml")]
        if not ASKED.search(name):
            continue
        with open(os.path.join(folder, "smime", file), encoding="ascii", newline="") as f:
            mail = f.read()
        print("letter", name, int(name.startswith("Valid")), len(mail))
        print(mail)
        letters += 1
    with open(sys.argv[2]) as f:
        cases = [c for c in json.load(f)["testcases"] if c["crls"]]
    for c in cases:
        assert not c["untrusted_intermediates"]
        at = int(datetime.fromisoformat(c["validation_time"].replace("Z", "+00:00")).timestamp())
        print("case", c["id"], int(c["expected_result"] == "SUCCESS"), at, der(c["peer_certificate"]), ",".join(map(der, c["trusted_certs"])), ",".join(map(der, c["crls"])))
    print("all", letters, len(cases))


main()
