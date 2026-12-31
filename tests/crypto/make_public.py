"""Turns published test vectors into the lines that tests/test_crypto.c and tests/test_published.c read.

  make_public.py wycheproof DIR    DIR: testvectors_v1 of github.com/C2SP/wycheproof (Apache 2.0)
  make_public.py cavp DIR          DIR: the unpacked zip files of NIST's CAVP (public domain), one directory each
  make_public.py pick W C          the selection kept in tests/crypto/published.txt
Needs nothing but Python itself. Run it with python3 -I: the files are data that others wrote.
"""
import glob, hashlib, json, os, re, sys

H = bytes.fromhex
NAMES = {"SHA-1": 160, "SHA-256": 256, "SHA-384": 384, "SHA-512": 512}
LIB = {160: "sha1", 256: "sha256", 384: "sha384", 512: "sha512"}


def line(op, *fields):
    return " ".join([op] + [(bytes(f).hex() or "-") if isinstance(f, (bytes, bytearray)) else str(int(f)) for f in fields])


def digest(kind, m):
    return hashlib.new(LIB[kind], m).digest()


def number(x, n=None):
    return x.to_bytes(n if n is not None else max(1, (x.bit_length() + 7) // 8), "big")


def der_sig(r, s):  # r and s as numbers
    i = lambda a: b"\2" + bytes([a.bit_length() // 8 + 1]) + number(a, a.bit_length() // 8 + 1)
    b = i(r) + i(s)
    return b"\x30" + bytes([len(b)]) + b


# ── Wycheproof: yields (group of cases, line) ──
def wycheproof(folder):
    def tests(name):
        with open(os.path.join(folder, name + "_test.json")) as f:
            for g in json.load(f)["testGroups"]:
                for t in g["tests"]:
                    yield g, t, t["result"], (name, (*t["flags"], t["comment"] if t["result"] != "valid" and name in ("aes_cbc_pkcs5", "rsa_pkcs1_2048") else ""), t["result"])
    names = sorted(n[:-10] for n in os.listdir(folder) if n.endswith("_test.json"))
    for kind, n in ((160, "sha1"), (256, "sha256"), (384, "sha384"), (512, "sha512")):
        for g, t, r, k in tests("hmac_" + n):
            yield k, line("hmacis", kind, H(t["key"]), H(t["msg"]), H(t["tag"]), r == "valid")
        for g, t, r, k in tests("hkdf_" + n):
            if r == "valid":  # the others ask for more than there is: the program stops
                yield k, line("hkdf", kind, H(t["salt"]), H(t["ikm"]), H(t["info"]), H(t["okm"]))
        for g, t, r, k in tests("pbkdf2_hmac" + n):
            yield k, line("pbkdf2k", kind, H(t["password"]), H(t["salt"]), t["iterationCount"], H(t["dk"]))
        for bits in (128, 192, 256):
            for g, t, r, k in tests("pbes2_hmac%s_aes_%d" % (n, bits)):
                yield k, line("pbes2", kind, bits, H(t["password"]), H(t["salt"]), t["iterationCount"], H(t["iv"]), H(t["msg"]), H(t["ct"]), r == "valid")
    for op, n in (("chapoly", "chacha20_poly1305"), ("gcm", "aes_gcm"), ("eax", "aes_eax")):
        for g, t, r, k in tests(n):
            if g["ivSize"] == (128 if op == "eax" else 96) and g["tagSize"] == 128:
                yield k, line(op, H(t["key"]), H(t["iv"]), H(t["aad"]), H(t["msg"]), H(t["ct"]), H(t["tag"]), r == "valid")
    for g, t, r, k in tests("aes_cbc_pkcs5"):
        yield k, line("cbc", H(t["key"]), H(t["iv"]), H(t["msg"]), H(t["ct"]), r == "valid")
    for g, t, r, k in tests("aes_wrap"):
        yield k, line("wrap", H(t["key"]), H(t["msg"]), H(t["ct"]), r == "valid")
    for g, t, r, k in tests("x25519"):
        yield k, line("x25519", H(t["private"]), H(t["public"]), H(t["shared"]))
    for g, t, r, k in tests("ed25519"):
        yield k, line("ed25519verify", H(g["publicKey"]["pk"]), H(t["msg"]), H(t["sig"]), r != "invalid")  # "acceptable": keys of small or mixed order, which RFC 8032 leaves open
    for c in (256, 384):
        for g, t, r, k in tests("ecdh_secp%dr1_ecpoint" % c):
            pub = H(t["public"])
            ok = r == "valid" and pub[:1] == b"\4"  # compressed points are not taken
            yield k, line("ecdh", c, number(int(t["private"], 16), c // 8), pub, H(t["shared"]) if ok else b"", ok)
        for n in ("sha256", "sha384", "sha512"):
            if "ecdsa_secp%dr1_%s" % (c, n) in names:
                for g, t, r, k in tests("ecdsa_secp%dr1_%s" % (c, n)):
                    yield k, line("ecverify", c, digest(int(n[3:]), H(t["msg"])), H(g["publicKey"]["uncompressed"]), H(t["sig"]), r == "valid")
            if "ecdsa_secp%dr1_%s_p1363" % (c, n) in names:
                for g, t, r, k in tests("ecdsa_secp%dr1_%s_p1363" % (c, n)):
                    s = H(t["sig"])
                    if len(s) == c // 4:  # two numbers of fixed size, as OpenPGP's come out of their packet
                        yield k, line("ecverify", c, digest(int(n[3:]), H(t["msg"])), H(g["publicKey"]["uncompressed"]),
                                      der_sig(int.from_bytes(s[:c // 8], "big"), int.from_bytes(s[c // 8:], "big")), r == "valid")
    for n in names:
        if re.fullmatch(r"rsa_signature_\d+_sha\d+", n):
            for g, t, r, k in tests(n):
                if g["sha"] in NAMES:
                    kind = NAMES[g["sha"]]
                    # "acceptable" is a DigestInfo without its NULL: not for us
                    yield k, line("pkcs1", H(g["publicKey"]["modulus"]), H(g["publicKey"]["publicExponent"]), kind, digest(kind, H(t["msg"])), H(t["sig"]), r == "valid")
        if n.startswith("rsa_pss_") and "shake" not in n:
            for g, t, r, k in tests(n):
                if g["sha"] in NAMES and g["mgfSha"] == g["sha"]:
                    kind = NAMES[g["sha"]]
                    # "acceptable" here: SHA-1. The arithmetic is asked, not the policy
                    yield k, line("pss", H(g["publicKey"]["modulus"]), H(g["publicKey"]["publicExponent"]), kind, digest(kind, H(t["msg"])), H(t["sig"]), g["sLen"], r != "invalid")
        if re.fullmatch(r"rsa_pkcs1_\d+_sig_gen", n):
            for g, t, r, k in tests(n):
                if g["sha"] in NAMES and g["sha"] != "SHA-1":
                    kind = NAMES[g["sha"]]
                    p = g["privateKey"]
                    yield k, line("rsasign", H(p["modulus"]), H(p["privateExponent"]), kind, digest(kind, H(t["msg"])), H(t["sig"]))
        if re.fullmatch(r"rsa_pkcs1_\d+", n):
            for g, t, r, k in tests(n):
                p = g["privateKey"]
                yield k, line("rsaes", H(p["modulus"]), H(p["privateExponent"]), H(t["ct"]), H(t["msg"]), r == "valid")
        if n.startswith("rsa_oaep_") or n.startswith("rsa_three_primes_oaep_"):
            for g, t, r, k in tests(n):
                if g["sha"] in NAMES and g["mgfSha"] in NAMES:
                    p = g["privateKey"]
                    ok = r != "invalid" and not t["label"]  # labels are not supported
                    yield k, line("oaep", H(p["modulus"]), H(p["privateExponent"]), NAMES[g["sha"]], NAMES[g["mgfSha"]], H(t["ct"]), H(t["msg"]), ok)


# ── CAVP: yields the same ──
def records(path):  # "[a = b]" lines set what holds from there on; an empty line ends a record
    section, rec = {}, {}
    fresh = False
    with open(path, encoding="latin-1") as f:
        for l in list(f) + ["\n"]:
            l = l.strip()
            if l.startswith("#"):
                continue
            if l.startswith("["):
                if not fresh:
                    section = {"": []}
                fresh = True
                for part in l.strip("[]").split(","):
                    k, _, v = part.partition("=")
                    section[k.strip()] = v.strip()
                    section[""].append(part.strip())
            elif not l:
                if rec:
                    yield section, rec
                rec = {}
            else:
                fresh = False
                k, _, v = l.partition("=")
                k = k.strip()
                if k in rec and k in ("COUNT", "Msg"):
                    yield section, rec
                    rec = {}
                rec[k] = v.strip()


def cavp(folder):
    at = lambda d, pattern: sorted(glob.glob(os.path.join(folder, d, "**", pattern), recursive=True))
    kinds = {"SHA1": 160, "SHA256": 256, "SHA384": 384, "SHA512": 512}
    for n, kind in kinds.items():
        for size in ("Short", "Long"):
            for p in at("shabytetestvectors", n + size + "Msg.rsp"):
                for s, r in records(p):
                    if "Msg" in r:
                        yield (n, size), line("hash", kind, H(r["Msg"])[:int(r["Len"]) // 8], H(r["MD"]))
        for p in at("shabytetestvectors", n + "Monte.rsp"):
            seed, sums = None, []
            for l in open(p, encoding="latin-1"):
                if l.startswith("Seed"):
                    seed = H(l.split("=")[1].strip())
                if l.startswith("MD"):
                    sums.append(H(l.split("=")[1].strip()))
            yield (n, "monte"), line("monte", kind, seed, len(sums), sums[0], sums[-1])
    for s, r in records(at("hmactestvectors", "HMAC.rsp")[0]):
        kind = {"20": 160, "32": 256, "48": 384, "64": 512}.get(s["L"])
        if kind and "Mac" in r:
            yield ("hmac", kind), line("hmac", kind, H(r["Key"]), H(r["Msg"]), H(r["Mac"]))
    for p in at("gcmtestvectors", "gcm*.rsp"):
        for s, r in records(p):
            if s["IVlen"] == "96" and s["Taglen"] == "128" and "Key" in r:
                yield (os.path.basename(p), "FAIL" in r, s["PTlen"]), line("gcm", H(r["Key"]), H(r["IV"]), H(r["AAD"]), H(r.get("PT", "")), H(r["CT"]), H(r["Tag"]), "FAIL" not in r)
    for d in ("KAT_AES", "aesmmt"):
        for op, pattern in (("ecb", "ECB*.rsp"), ("cfb", "CFB128*.rsp"), ("cbcraw", "CBC*.rsp")):
            for p in at(d, pattern):
                for s, r in records(p):
                    yield (os.path.basename(p),), line(op, H(r["KEY"]), H(r.get("IV", "")), H(r["PLAINTEXT"]), H(r["CIPHERTEXT"]))
    for op, pattern in (("des3", "TECBMMT*.rsp"), ("des3", "TCBCMMT*.rsp")):
        for p in at("tdesmmt", pattern):
            for s, r in records(p):
                if "CIPHERTEXT" in r:
                    k = b"".join(H(r[x]) for x in ("KEY1", "KEY2", "KEY3")) if "KEY1" in r else H(r["KEYs"]) * 3
                    yield (os.path.basename(p),), line(op, k, H(r.get("IV", "")), H(r["PLAINTEXT"]), H(r["CIPHERTEXT"]))
    for p in at("kwtestvectors", "KW_A[DE]_???.txt"):
        for s, r in records(p):
            if "K" in r and int(s["PLAINTEXT LENGTH"]) % 64 == 0:
                yield (os.path.basename(p), "FAIL" in r), line("wrap", H(r["K"]), H(r.get("P", "")), H(r["C"]), "FAIL" not in r)
    size = {"P-256": 256, "P-384": 384}
    num = lambda x, c: number(int(x, 16), c // 8)
    for s, r in records(at("ecccdhtestvectors", "KAS_ECC_CDH_PrimitiveTest.txt")[0]):
        c = size.get(s[""][0])
        if c and "dIUT" in r:
            yield ("cdh", c), line("ecdh", c, num(r["dIUT"], c), b"\4" + num(r["QCAVSx"], c) + num(r["QCAVSy"], c), num(r["ZIUT"], c), 1)
            yield ("cdhpub", c), line("ecpub", c, num(r["dIUT"], c), b"\4" + num(r["QIUTx"], c) + num(r["QIUTy"], c), 1)
    for s, r in records(at("186-4ecdsatestvectors", "KeyPair.rsp")[0]):
        c = size.get(s[""][0])
        if c and "d" in r and "Qx" in r:
            yield ("pair", c), line("ecpub", c, num(r["d"], c), b"\4" + num(r["Qx"], c) + num(r["Qy"], c), 1)
    for s, r in records(at("186-4ecdsatestvectors", "PKV.rsp")[0]):
        c = size.get(s[""][0])
        if c and "Qx" in r:
            ok = r["Result"].startswith("P")
            x, y = int(r["Qx"], 16), int(r["Qy"], 16)
            if max(x, y).bit_length() <= c:  # the others do not fit into a point at all
                yield ("pkv", c, r["Result"]), line("ecdh", c, number(1, c // 8), b"\4" + number(x, c // 8) + number(y, c // 8), number(x, c // 8) if ok else b"", ok)
    for file in ("SigVer.rsp", "SigGen.txt"):
        for s, r in records(at("186-4ecdsatestvectors", file)[0]):
            c, kind = size.get(s[""][0]), NAMES.get(s[""][1])
            if c and kind and "R" in r:
                r_, s_ = int(r["R"], 16), int(r["S"], 16)
                ok = r.get("Result", "P").startswith("P")
                yield (file, c, kind, r.get("Result")), line("ecverify", c, digest(kind, H(r["Msg"])), b"\4" + num(r["Qx"], c) + num(r["Qy"], c), der_sig(r_, s_), ok)
    for pad, op in (("15", "pkcs1"), ("PSS", "pss")):
        key = {}
        for s, r in records(at("186-3rsatestvectors", "SigVer%s_186-3.rsp" % pad)[0]):
            if "n" in r:
                key = {"n": H(r["n"])}
            if "S" not in r:
                continue
            kind = NAMES.get(r["SHAAlg"].replace("SHA", "SHA-"))
            if not kind:
                continue
            e, ok = number(int(r["e"], 16)), r["Result"].startswith("P")
            rest = () if op == "pkcs1" else (int(r["SaltVal"] != "00") * len(H(r["SaltVal"])),)
            yield ("SigVer" + pad, len(key["n"]), kind, r["Result"]), line(op, key["n"], e, kind, digest(kind, number(int(r["Msg"], 16), 128)), number(int(r["S"], 16), len(key["n"])), *rest, ok)  # zeros in front are missing there
        for s, r in records(at("186-3rsatestvectors", "SigGen%s_186-3.txt" % pad)[0]):
            for x in "ned":
                if x in r:
                    key[x] = number(int(r[x], 16))
            if "S" not in r:
                continue
            kind = NAMES.get(r["SHAAlg"].replace("SHA", "SHA-"))
            if kind and op == "pkcs1":
                yield ("SigGen15", len(key["n"]), kind), line("rsasign", key["n"], key["d"], kind, digest(kind, H(r["Msg"])), H(r["S"]))
            elif kind:
                yield ("SigGenPSS", len(key["n"]), kind), line("pss", key["n"], key["e"], kind, digest(kind, H(r["Msg"])), H(r["S"]), int(r["SaltVal"] != "00") * len(H(r["SaltVal"])), 1)


def pick(cases, longest):  # the shortest line of each group
    groups = {}
    for k, l in cases:
        k = (l.split()[0], k)
        if len(l) <= longest and len(l) < len(groups.get(k, "x" * longest + "y")):
            groups[k] = l
    return groups.values()


def main():
    what = sys.argv[1]
    if what in ("wycheproof", "cavp"):
        for k, l in globals()[what](sys.argv[2]):
            print(l)
    elif what == "pick":
        # What vectors.txt has from Wycheproof already is left out here
        new = {"hmacis", "pbkdf2k", "pbes2", "eax", "cbc", "wrap", "rsaes", "oaep", "rsasign", "ed25519verify"}
        def few():
            for (name, flags, r), l in wycheproof(sys.argv[2]):
                op = l.split()[0]
                if op not in new or (op == "pbkdf2k" and int(l.split()[4]) > 5000) or (op == "ed25519verify" and r != "acceptable"):
                    continue
                if op == "oaep":  # not for every size of key
                    name = re.sub(r"_\d{4}_", "_", name)
                yield (re.sub(r"_aes_\d+", "", name), flags, r), l
        print("# From Project Wycheproof (Apache 2.0): the shortest case of each kind")
        for l in pick(few(), 2600):
            print(l)
        print("# From NIST's Cryptographic Algorithm Validation Program (public domain): likewise")
        for l in pick(cavp(sys.argv[3]), 2600):
            print(l)


main()
