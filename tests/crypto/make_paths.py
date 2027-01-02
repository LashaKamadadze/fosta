"""Turns x509-limbo's limbo.json (github.com/C2SP/x509-limbo, Apache 2.0; with BetterTLS inside, Apache 2.0) and
the signed letters of NIST's PKITS (public domain) into what tests/test_paths.c reads: "cert BASE64" lines, numbered from 0, and then

  case ID GOOD TIME HOST LEAF ROOTS OTHERS      1 or 0; seconds since 1970 or 0 for now; "-" for no name, "@" for a
                                                certificate that signs letters; numbers, or "-"

  make_paths.py all limbo.json     every case that can be asked: a server's certificate, no lists of revoked ones
  make_paths.py pick limbo.json PKITS    the selection kept in tests/crypto/paths.txt. PKITS: the unpacked PKITS_data.zip
Run it with python3 -I: the file is data that others wrote.
"""
import base64, json, os, re, sys
from datetime import datetime


def der(pem):
    return "".join(pem.split("-----")[2].split())


# What PKITS asks without lists of revoked certificates, without policies and without DSA
ASKED = re.compile(r"CASignature|EESignature|notBefore|notAfter|NameChaining|Whitespace|Capitalization|UIDs|UTF8String|Rollover|MissingbasicConstraints|cAFalse|pathLen"
                   r"|keyCertSign|keyUsageNotCritical|nameConstraints|UnknownCriticalCertificateExtension|UnknownNotCriticalCertificateExtension|ValidCertificatePath")


def der_items(b):  # the elements in b, one after the other: tag, body, whole
    at = 0
    while at < len(b):
        n, head = b[at + 1], 2
        if n & 128:
            head += n & 127
            n = int.from_bytes(b[at + 2:at + head], "big")
        yield b[at], b[at + head:at + head + n], b[at:at + head + n]
        at += head + n


def pkits(folder):  # yields name, good, the certificate, the root, the others
    folder = next(d for d, s, f in os.walk(folder) if "smime" in s)
    with open(os.path.join(folder, "certs", "TrustAnchorRootCertificate.crt"), "rb") as f:
        root = f.read()
    for file in sorted(os.listdir(os.path.join(folder, "smime"))):
        name = file[len("Signed"):-len(".eml")]
        if not ASKED.search(name) or re.search("SelfIssued.*(CRL|With)|DSA|cRLSign", name):
            continue
        with open(os.path.join(folder, "smime", file)) as f:
            text = f.read()
        p7 = base64.b64decode(text.split("smime.p7s\"\n\n" if "smime.p7s\"\n\n" in text else "filename=\"smime.p7s\"")[1].split("--")[0])
        content = list(der_items(next(der_items(p7))[1]))[1][1]
        signed = list(der_items(next(der_items(content))[1]))
        certs = [w for t, b, w in der_items(next(b for t, b, w in signed if t == 0xA0))]
        who = list(der_items(next(der_items(signed[-1][1]))[1]))[1][1]  # issuer and number of the signer
        issuer, serial = (w for t, b, w in der_items(who))
        fields = lambda c: [x for x in der_items(next(der_items(next(der_items(c))[1]))[1]) if x[0] != 0xA0]
        leaf = next(c for c in certs if fields(c)[0][2] == serial and fields(c)[2][2] == issuer)
        yield name, name.startswith("Valid"), leaf, root, [c for c in certs if c != leaf]


def main():
    cases, certs, order = [], {}, []
    with open(sys.argv[2]) as f:
        tests = json.load(f)["testcases"]
    seen = {}
    left = 0

    def index(pem):
        d = der(pem)
        if d not in certs:
            certs[d] = len(certs)
            order.append(d)
        return str(certs[d])
    for t in tests:
        if t["validation_kind"] != "SERVER" or t["crls"] or t["max_chain_depth"] is not None:
            left += 1
            continue
        group, name = t["id"].split("::")[0], t["id"]
        good = t["expected_result"] == "SUCCESS"
        if sys.argv[1] == "pick":
            if group in ("online", "pathological", "rfc9881"):
                continue  # large: real certificates, very long chains, ML-DSA
            if group == "bettertls":  # some of each sort of their thousands
                sort = (re.sub(r"\d+", "", name), good)
                seen[sort] = seen.get(sort, 0) + 1
                if seen[sort] % (331 if "nameconstraints" in name else 23) != 1:
                    continue
        when = t["validation_time"]
        when = int(datetime.fromisoformat(when.replace("Z", "+00:00")).timestamp()) if when else 0
        peer = t["expected_peer_name"]

        many = lambda l: ",".join(index(p) for p in l) or "-"
        cases.append(" ".join(["case", name, str(int(good)), str(when), peer["value"] if peer else "-", index(t["peer_certificate"]),
                               many(t["trusted_certs"]), many(t["untrusted_intermediates"])]))
    print("# From x509-limbo (Apache 2.0) and, inside it, BetterTLS (Apache 2.0, Netflix); and from NIST's PKITS (public domain)")
    if len(sys.argv) > 3:
        pem = lambda c: "-----x-----" + base64.b64encode(c).decode() + "-----"
        for name, good, leaf, root, others in pkits(sys.argv[3]):  # they end in 2030, so not now but on the first of January 2025
            cases.append(" ".join(["case", "pkits::" + name, str(int(good)), "1735689600", "@", index(pem(leaf)), index(pem(root)), ",".join(index(pem(c)) for c in others) or "-"]))
    for d in order:
        print("cert", d)
    for c in cases:
        print(c)
    print(len(cases), "cases,", len(order), "certificates,", left, "left out", file=sys.stderr)


main()
