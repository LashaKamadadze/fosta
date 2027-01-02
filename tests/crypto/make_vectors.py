"""Writes test vectors for tests/crypto/run_vectors.h to standard output.

  make_vectors.py wycheproof DIR   every fitting vector of Project Wycheproof
  make_vectors.py random SEED N    N random cases of everything, answers by python's cryptography (OpenSSL)
  make_vectors.py pick DIR         the selection kept in tests/crypto/vectors.txt, behind rfc.txt
"""
import base64, hashlib, hmac, json, os, random, sys
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, ed25519, padding, rsa, utils, x25519
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

KINDS = {160: hashes.SHA1(), 256: hashes.SHA256(), 384: hashes.SHA384(), 512: hashes.SHA512()}
NAMES = {"SHA-1": 160, "SHA-256": 256, "SHA-384": 384, "SHA-512": 512}
LIB = {160: "sha1", 256: "sha256", 384: "sha384", 512: "sha512"}
CURVES = {256: ec.SECP256R1(), 384: ec.SECP384R1()}
ORDER = {256: 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551,
         384: 0xffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973}
FIELD = {256: 2**256 - 2**224 + 2**192 + 2**96 - 1, 384: 2**384 - 2**128 - 2**96 + 2**32 - 1}


def line(op, *fields):
    out = [op]
    for f in fields:
        if isinstance(f, (bytes, bytearray)):
            out.append(bytes(f).hex() or "-")
        else:
            out.append(str(int(f)))
    return " ".join(out)


def digest(kind, m):
    return hashlib.new(LIB[kind], m).digest()


def number(x, n=None):
    return x.to_bytes(n if n is not None else max(1, (x.bit_length() + 7) // 8), "big")


# ── Wycheproof ──
def wycheproof(folder):
    """Yields (file, flags, result, line)."""
    def tests(name):
        with open(os.path.join(folder, name + "_test.json")) as f:
            for g in json.load(f)["testGroups"]:
                for t in g["tests"]:
                    yield g, t, t["result"]
    H = bytes.fromhex
    for kind, n in ((160, "sha1"), (256, "sha256"), (384, "sha384"), (512, "sha512")):
        for g, t, r in tests("hmac_" + n):
            if r == "valid":
                yield n, t, r, line("hmac", kind, H(t["key"]), H(t["msg"]), H(t["tag"]))
        for g, t, r in tests("hkdf_" + n):
            if r == "valid":
                yield n, t, r, line("hkdf", kind, H(t["salt"]), H(t["ikm"]), H(t["info"]), H(t["okm"]))
    for g, t, r in tests("pbkdf2_hmacsha256"):
        if r == "valid" and b"\0" not in H(t["password"]) and t["iterationCount"] <= 100000 and len(t["dk"]) <= 2000:
            yield "pbkdf2", t, r, line("pbkdf2", H(t["password"]), H(t["salt"]), t["iterationCount"], H(t["dk"]))
    for op, n in (("chapoly", "chacha20_poly1305"), ("gcm", "aes_gcm")):
        for g, t, r in tests(n):
            if g["ivSize"] == 96 and g["tagSize"] == 128:
                yield n, t, r, line(op, H(t["key"]), H(t["iv"]), H(t["aad"]), H(t["msg"]), H(t["ct"]), H(t["tag"]), r == "valid")
    for g, t, r in tests("x25519"):
        yield "x25519", t, r, line("x25519", H(t["private"]), H(t["public"]), H(t["shared"]))
    for g, t, r in tests("ed25519"):
        # "acceptable": keys of small or mixed order. RFC 8032 leaves it open; our formula, without the cofactor, takes these
        yield "ed25519", t, r, line("ed25519verify", H(g["publicKey"]["pk"]), H(t["msg"]), H(t["sig"]), r != "invalid")
    for c in (256, 384):
        for g, t, r in tests("ecdh_secp%dr1_ecpoint" % c):
            pub = H(t["public"])
            ok = r == "valid" and pub[:1] == b"\4"  # compressed points are not taken
            d = number(int(t["private"], 16), c // 8)
            yield "ecdh", t, r, line("ecdh", c, d, pub, H(t["shared"]) if ok else b"", ok)
        for n in ("sha256", "sha384", "sha512"):
            if not os.path.exists(os.path.join(folder, "ecdsa_secp%dr1_%s_test.json" % (c, n))):
                continue
            for g, t, r in tests("ecdsa_secp%dr1_%s" % (c, n)):
                yield "ecdsa", t, r, line("ecverify", c, digest(int(n[3:]), H(t["msg"])), H(g["publicKey"]["uncompressed"]), H(t["sig"]), r == "valid")
    for name in sorted(os.listdir(folder)):
        if not name.endswith("_test.json"):
            continue
        n = name[:-10]
        if n.startswith("rsa_signature_") or n in ("rsa_pkcs1_2048", "rsa_pkcs1_3072", "rsa_pkcs1_4096"):
            for g, t, r in tests(n):
                if g.get("sha") not in NAMES or "sig" not in t or "publicKey" not in g:
                    continue
                k = NAMES[g["sha"]]
                # "acceptable" is a DigestInfo without its NULL: not for us
                yield "pkcs1", t, r, line("pkcs1", H(g["publicKey"]["modulus"]), H(g["publicKey"]["publicExponent"]), k, digest(k, H(t["msg"])), H(t["sig"]), r == "valid")
        if n.startswith("rsa_pss_") and "params" not in n and "shake" not in n:
            for g, t, r in tests(n):
                if g["sha"] not in NAMES or g["mgfSha"] != g["sha"]:
                    continue
                k = NAMES[g["sha"]]
                yield "pss", t, r, line("pss", H(g["publicKey"]["modulus"]), H(g["publicKey"]["publicExponent"]), k, digest(k, H(t["msg"])), H(t["sig"]), g["sLen"], r == "valid")


# ── Random cases ──
def rsa_key(bits, e=65537):
    if e == 65537:
        k = rsa.generate_private_key(65537, bits).private_numbers()
        return k.public_numbers.n, e, k.d, k.p, k.q
    return rsa_small_e(bits, e)


def rsa_small_e(bits, e):
    from math import gcd
    while True:
        k = rsa.generate_private_key(3 if e == 3 else 65537, bits).private_numbers()
        phi = (k.p - 1) * (k.q - 1)
        if gcd(e, phi) == 1:
            return k.p * k.q, e, pow(e, -1, phi), k.p, k.q


def odd_prime(bits, R):
    while True:
        p = R.getrandbits(bits) | 1 | 3 << (bits - 2)
        if all(pow(a, p - 1, p) == 1 for a in (2, 3, 5, 7, 11)):
            return p


def rsa_cases(R, n, e, d, p, q):
    k = (n.bit_length() + 7) // 8
    nb, eb = number(n), number(e)
    for x in (0, 1, n - 1, R.randrange(n), R.randrange(n), p, q):
        c = pow(x, e, n)
        yield line("rsapublic", nb, eb, number(x, k), number(c, k), 1)
        yield line("rsaprivate", b"\0" * R.randrange(3) + nb, number(d, R.choice([k, k + 1, max(1, (d.bit_length() + 7) // 8)])), number(c), number(x, k), 1)
    for x in (n, n + 1, 2 ** (8 * k) - 1):
        if x >= n and x.bit_length() <= 8 * k:
            yield line("rsapublic", nb, eb, number(x, k), b"", 0)
            yield line("rsaprivate", nb, number(d, k), number(x, k), b"", 0)
    priv = rsa.RSAPrivateNumbers(p, q, d, d % (p - 1), d % (q - 1), pow(q, -1, p), rsa.RSAPublicNumbers(e, n)).private_key(unsafe_skip_rsa_key_validation=True)
    for kind, h in KINDS.items():
        dig = digest(kind, R.randbytes(20))
        s = priv.sign(dig, padding.PKCS1v15(), utils.Prehashed(h))
        yield line("pkcs1", b"\0" + nb, eb, kind, dig, s, 1)
        yield line("pkcs1", nb, eb, kind, digest(kind, b"other"), s, 0)
        yield line("pkcs1", nb, eb, kind, dig, s[:-1], 0)
        yield line("pkcs1", nb, eb, kind, dig, b"\0" + s, 0)
        bad = bytearray(s)
        bad[R.randrange(len(s))] ^= 1 << R.randrange(8)
        yield line("pkcs1", nb, eb, kind, dig, bad, 0)
        most = (n.bit_length() - 1 + 7) // 8 - kind // 8 - 2
        for salt in {0, 20, kind // 8, most}:
            if 0 <= salt <= most:
                s = priv.sign(dig, padding.PSS(padding.MGF1(h), salt), utils.Prehashed(h))
                yield line("pss", nb, eb, kind, dig, s, salt, 1)
                bad = bytearray(s)
                bad[R.randrange(len(s))] ^= 1 << R.randrange(8)
                yield line("pss", nb, eb, kind, dig, bad, -1, 0)


def forged_pkcs1(R):
    """Blocks that sloppy checkers take: signed with a real key, so only the encoding is wrong."""
    n, e, d, p, q = rsa_key(2048)
    k = 256
    dig = digest(256, b"hello")
    info = bytes.fromhex("3031300d060960864801650304020105000420") + dig
    no_null = bytes.fromhex("302f300b0609608648016503040201 0420".replace(" ", "")) + dig
    fill = lambda t, lead=b"\0\1", ch=b"\xff": lead + ch * (k - 3 - len(t)) + b"\0" + t
    good = fill(info)
    blocks = [
        (good, 1),
        (b"\0\1" + b"\xff" * 8 + b"\0" + info + R.randbytes(k - 11 - len(info)), 0),  # garbage behind the hash
        (b"\0\1" + b"\xff" * (k - 4 - len(info)) + b"\0" + info + b"\0", 0),
        (fill(no_null), 0),
        (fill(info, b"\0\2"), 0),
        (fill(info, b"\0\0", b"\0"), 0),
        (fill(info, b"\1\1") if n >> 2040 > 1 else good[:-1] + b"\0", 0),
        (fill(info, ch=b"\xfe"), 0),
        (fill(dig), 0),
        (fill(bytes.fromhex("30820031") + info[2:]), 0),
        (fill(info[:-33] + b"\x04\x81\x20" + dig), 0),
        (good.replace(b"\xff\0", b"\xff\1", 1), 0),
    ]
    for b, ok in blocks:
        yield line("pkcs1", number(n), b"\1\0\1", 256, dig, number(pow(int.from_bytes(b, "big"), d, n), k), ok)


def ec_cases(R, c):
    size, n, p = c // 8, ORDER[c], FIELD[c]
    curve = CURVES[c]
    point = lambda key: key.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    d = R.choice([R.randrange(1, n), R.randrange(1, n), R.randrange(1, 40), n - R.randrange(1, 40), 1 << R.randrange(c - 1), R.getrandbits(c - 1) >> 8 * R.randrange(size - 1) or 1])
    key = ec.derive_private_key(d, curve)
    pub = point(key)
    yield line("ecpub", c, number(d, size), pub, 1)
    peer = ec.derive_private_key(R.randrange(1, n), curve)
    pp = point(peer)
    yield line("ecdh", c, number(d, size), pp, key.exchange(ec.ECDH(), peer.public_key()), 1)
    x, y = pp[1:1 + size], pp[1 + size:]
    for bad in (pp[:-1], pp + b"\0", b"\0", b"", b"\2" + x, b"\6" + x + y, b"\4" + y + x, b"\4" + b"\0" * 2 * size,
                b"\4" + x + bytes(y[:-1]) + bytes([y[-1] ^ 1]), b"\4" + b"\xff" * 2 * size, b"\4" + number(p, size) + y):
        yield line("ecdh", c, number(d, size), bad, b"", 0)
    for bad in (0, n, n + 1, 2 ** c - 1):
        yield line("ecpub", c, number(bad, size), b"", 0)
        yield line("ecsign", c, b"\1" * 32, number(bad, size), b"")
        yield line("ecdh", c, number(bad, size), pp, b"", 0)
    kind = R.choice(list(KINDS))
    h = KINDS[kind]
    dig = R.choice([R.randbytes(kind // 8), b"\xff" * (kind // 8), b"\0" * (kind // 8)])
    if kind != 160:
        s = key.sign(dig, ec.ECDSA(utils.Prehashed(h), deterministic_signing=True))
        yield line("ecsign", c, dig, number(d, size), s)
    s = key.sign(dig, ec.ECDSA(utils.Prehashed(h)))
    r, v = utils.decode_dss_signature(s)
    enc = utils.encode_dss_signature
    yield line("ecverify", c, dig, pub, s, 1)
    yield line("ecverify", c, dig, pub, enc(r, n - v), 1)  # the mirrored one is as good, by the standard
    integer = lambda b: b"\2" + bytes([len(b)]) + b
    seq = lambda b: b"\x30" + bytes([len(b)]) + b
    minimal = lambda a: number(a, a.bit_length() // 8 + 1)
    rb, vb = integer(minimal(r)), integer(minimal(v))
    for bad in (enc(r, v ^ 1), enc(r ^ 1, v), enc(v, r), enc(0, v), enc(r, 0), enc(0, 0), enc(n, v), enc(r, n), enc(r + n, v), enc(r, v + n),
                enc(n, n), enc(1, 1), b"", b"\x30", b"\x30\0", s[:-1], s + b"\0", seq(rb + vb + b"\0"), seq(rb), seq(rb + vb + vb),
                seq(integer(b"\0" + minimal(r)) + vb), seq(rb + integer(b"\0" + minimal(v))), b"\x30\x81" + s[1:], b"\x31" + s[1:],
                seq(b"\2\0" + vb), seq(rb + b"\2\0"), seq(integer(minimal(-r % 2 ** c)) + vb) if r != 2 ** (c - 1) else b"", b"\x30\x80" + rb + vb + b"\0\0"):
        yield line("ecverify", c, dig, pub, bad, 0)
    yield line("ecverify", c, dig, b"\0", s, 0)
    yield line("ecverify", c, dig, b"\4" + pub[1:-1] + bytes([pub[-1] ^ 1]), s, 0)
    # u1 G + u2 Q falls on equal points or on infinity
    z = int.from_bytes(dig, "big") >> max(0, 8 * len(dig) - c)
    if z % n:
        q = ec.derive_private_key(z % n, curve)  # Q = z G, r = s: both products are the same point
        xr = q.public_key().public_numbers()
        yield line("ecverify", c, dig, point(q), enc(R.randrange(1, n), R.randrange(1, n)), 0)
        rr = R.randrange(1, n)
        inf = ec.derive_private_key(-z * pow(rr, -1, n) % n, curve)  # z + r d = 0
        yield line("ecverify", c, dig, point(inf), enc(rr, R.randrange(1, n)), 0)
        k = R.randrange(1, n)  # u1 G = u2 Q with a good signature: z = r d
        rk = ec.derive_private_key(k, curve).public_key().public_numbers().x % n
        same = ec.derive_private_key(z * pow(rk, -1, n) % n, curve)
        yield line("ecverify", c, dig, point(same), enc(rk, 2 * z * pow(k, -1, n) % n), 1)


def mont_u(R):
    p = 2 ** 255 - 19
    small = [0, 1, p - 1, p, p + 1, 2 ** 255 - 1, 2 ** 256 - 1, p + 2 ** 255, 9, 2, p - 2, p + 9,
             325606250916557431795983626356110631294008115727848805560023387167927233504,
             39382357235489614581723060781553021112529911719440698176882885853963445705823]
    return R.choice(small + [R.getrandbits(256)] * 20).to_bytes(32, "little")


def ladder(k, u):
    """RFC 7748 in plain numbers: cryptography refuses the results that are zero."""
    p = 2 ** 255 - 19
    k = int.from_bytes(k, "little") & ~7 & (2 ** 255 - 1) | 2 ** 254
    x1 = (int.from_bytes(u, "little") & (2 ** 255 - 1)) % p
    x2, z2, x3, z3 = 1, 0, x1, 1
    for t in reversed(range(255)):
        if k >> t & 1:
            x2, x3, z2, z3 = x3, x2, z3, z2
        a, b, c, d = x2 + z2, x2 - z2, x3 + z3, x3 - z3
        aa, bb, da, cb = a * a % p, b * b % p, d * a % p, c * b % p
        e = aa - bb
        ax, az = aa * bb % p, e * (aa + 121665 * e) % p
        x3, z3 = (da + cb) ** 2 % p, x1 * (da - cb) ** 2 % p
        x2, z2 = ax, az
        if k >> t & 1:
            x2, x3, z2, z3 = x3, x2, z3, z2
    return (x2 * pow(z2, p - 2, p) % p).to_bytes(32, "little")


def words(R, n, top=2 ** 64):
    """Numbers whose words lie at the edges, where carries go wrong."""
    return [R.choice([0, 1, 2, top - 1, top - 2, top >> 1, (top >> 1) - 1, R.randrange(top), R.randrange(top)]) for _ in range(n)]


def arithmetic(R, count):
    join = lambda w, bits: sum(x << bits * i for i, x in enumerate(w))
    p = 2 ** 255 - 19
    for i in range(count):
        n = R.choice([1, 2, 4, 4, 4, 6, 6, 6, 16, 17, 32, 33, 128 if i % 40 == 0 else 5])
        m = R.choice([FIELD[256], ORDER[256], 2 ** 252 + 27742317777372353535851937790883648493]) if n == 4 else R.choice([FIELD[384], ORDER[384]]) if n == 6 else 0
        if not m or R.random() < .3:
            m = join(words(R, n), 64) | 1
            m |= R.choice([1, 1 << 63, 2 ** 64 - 1]) << 64 * (n - 1)
            m += 2 * (m == 1)
        a = R.choice([join(words(R, n), 64), m - 1, m - 2, m, 0, 1, 2 ** (64 * n) - 1, 2 ** (64 * n) % m])
        b = R.choice([join(words(R, n), 64) % m, m - 1, 0, 1, a % m, -a % m])
        yield line("mod", *(number(x, 8 * n) for x in (m, a, b, a * b % m, (a + b) % m, (a - b) % m)))
        limbs = R.choice([2 ** 51, 2 ** 52, 2 ** 53, 2 ** 54 - 256])
        u, v = words(R, 5, limbs), words(R, 5, limbs)
        if R.random() < .1:
            u = R.choice([[2 ** 51 - 19] + [2 ** 51 - 1] * 4, [2 ** 51 - 20] + [2 ** 51 - 1] * 4, [2 ** 51 - 1] * 5, [2 ** 52 - 38] + [2 ** 52 - 2] * 4])
        x, y = join(u, 51), join(v, 51)
        raw = lambda w: b"".join(z.to_bytes(8, "little") for z in w)
        yield line("fe", raw(u), raw(v), *((z % p).to_bytes(32, "little") for z in (x * y, x * x, x - y, x + y, pow(x, p - 2, p))))


LENGTHS = [0, 1, 15, 16, 17, 31, 32, 33, 47, 48, 55, 56, 57, 63, 64, 65, 111, 112, 113, 119, 120, 127, 128, 129, 143, 144, 239, 240, 241, 255, 256, 257,
           511, 512, 513, 1023, 1024, 1025, 4096, 5000]


def random_cases(R, count):
    for i in range(count):
        msg = lambda: R.randbytes(LENGTHS[i % len(LENGTHS)] if R.random() < .7 else R.randrange(700))
        for kind, h in KINDS.items():
            m = msg()
            yield line("hash", kind, m, digest(kind, m))
            k = R.randbytes(R.choice(LENGTHS[:32]))
            yield line("hmac", kind, k, m, hmac.new(k, m, LIB[kind]).digest())
            salt, info, ikm = R.randbytes(R.randrange(90)), R.randbytes(R.randrange(200)), R.randbytes(R.randrange(1, 90))
            n = R.choice([1, kind // 8, kind // 8 + 1, R.randrange(1, 300), 255 * kind // 8 if i % 50 == 0 else 42])
            yield line("hkdf", kind, salt, ikm, info, HKDF(h, n, salt, info).derive(ikm))
        pw = bytes(R.randrange(1, 256) for _ in range(R.randrange(100)))
        salt, rounds, n = R.randbytes(R.randrange(80)), R.randrange(1, 50), R.randrange(1, 100)
        yield line("pbkdf2", pw, salt, rounds, hashlib.pbkdf2_hmac("sha256", pw, salt, rounds, n))
        key, nonce, aad, pt = R.randbytes(32), R.randbytes(12), R.randbytes(R.choice(LENGTHS[:20])), msg()
        ctr = R.choice([0, 1, R.getrandbits(31), 2 ** 32 - 1 - len(pt) // 64])
        c = Cipher(algorithms.ChaCha20(key, ctr.to_bytes(4, "little") + nonce), None).encryptor()
        yield line("chacha20", key, ctr, nonce, pt, c.update(pt))
        ct = ChaCha20Poly1305(key).encrypt(nonce, pt, aad)
        yield line("chapoly", key, nonce, aad, pt, ct[:-16], ct[-16:], 1)
        key = R.randbytes(R.choice([16, 24, 32]))
        block = R.randbytes(16)
        c = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
        yield line("aes", key, block, c.update(block))
        ct = AESGCM(key).encrypt(nonce, pt, aad)
        yield line("gcm", key, nonce, aad, pt, ct[:-16], ct[-16:], 1)
        k, u = R.choice([R.randbytes(32), b"\0" * 32, b"\xff" * 32] + [R.randbytes(32)] * 9), mont_u(R)
        want = ladder(k, u)
        try:
            assert x25519.X25519PrivateKey.from_private_bytes(k).exchange(x25519.X25519PublicKey.from_public_bytes(u)) == want
        except ValueError:
            assert want == b"\0" * 32
        yield line("x25519", k, u, want)
        yield line("x25519pub", k, x25519.X25519PrivateKey.from_private_bytes(k).public_key().public_bytes_raw())
        seed, m = R.randbytes(32), msg()
        k = ed25519.Ed25519PrivateKey.from_private_bytes(seed)
        yield line("ed25519", seed, k.public_key().public_bytes_raw(), m, k.sign(m))
        for u in (False, True):
            m = R.randbytes(R.randrange(60) if i % 20 else R.randrange(5000))
            t = base64.urlsafe_b64encode(m).rstrip(b"=") if u else base64.b64encode(m)
            yield line("base64", u, m, t)
        for c in (256, 384):
            yield from ec_cases(R, c)


def rsa_random(R):
    for bits in (1024, 1536, 2048, 3072, 4096):
        yield from rsa_cases(R, *rsa_key(bits))
    yield from rsa_cases(R, *rsa_key(2048, 3))
    for bits in (1025, 1031, 1032, 1033, 2047, 2041, 2049, 2050, 1088, 1090):  # lengths around bytes and words
        while True:
            p, q = odd_prime((bits + 1) // 2, R), odd_prime(bits // 2, R)
            if (p * q).bit_length() == bits and p != q and (p - 1) * (q - 1) % 65537:
                break
        yield from rsa_cases(R, p * q, 65537, pow(65537, -1, (p - 1) * (q - 1)), p, q)
    n, e, d, p, q = rsa_key(2048, 17)
    for x in (0, 1, n - 1, R.randrange(n)):  # an exponent other than 65537: the slower blinding
        yield line("rsaprivate", number(n), number(d, 256), number(pow(x, 17, n)), number(x, 256), 1)
    yield line("rsaprivate", number(n), number(1 << 2048), b"\2", b"", 0)
    yield line("rsapublic", number(n + 1), b"\3", b"\2", b"", 0)
    yield line("rsapublic", b"", b"\3", b"\2", b"", 0)
    yield line("rsapublic", number(n >> 1100 | 1), b"\3", b"\2", b"", 0)
    for e in (b"", b"\0", b"\1", b"\2", b"\1\0\0", b"\1" * 9):
        yield line("rsapublic", number(n), e, b"\2", b"", 0)
    yield line("rsapublic", number(n), b"\xff" * 8, b"\2", number(pow(2, 2 ** 64 - 1, n), 256), 1)
    yield from forged_pkcs1(R)


def main():
    what = sys.argv[1]
    if what == "wycheproof":
        for f, t, r, l in wycheproof(sys.argv[2]):
            print(l)
    elif what == "random":
        R = random.Random(int(sys.argv[2]))
        for l in random_cases(R, int(sys.argv[3])):
            print(l)
        for l in arithmetic(R, 20 * int(sys.argv[3])):
            print(l)
        for l in rsa_random(R):
            print(l)
    elif what == "pick":
        # From Wycheproof: up to three short cases for every combination of file, flags and verdict
        print("# From Project Wycheproof (Apache 2.0): the shortest cases of each kind")
        groups = {}
        for f, t, r, l in wycheproof(sys.argv[2]):
            op = l.split()[0]
            curve = l.split()[1] if op.startswith("ec") else ""
            groups.setdefault((op, curve, tuple(t.get("flags", [])), r), []).append(l)
        for k, v in groups.items():
            for l in sorted(v, key=len)[:1 if k[0] in ("pkcs1", "pss") else 3]:
                print(l)
        R = random.Random(1)
        print("# Random cases, answers by OpenSSL through python's cryptography")
        for l in random_cases(R, 40):
            if len(l) < 1500 and (not l.startswith("ec") or R.random() < .25):
                print(l)
        print("# Arithmetic at the edges of the words")
        for l in arithmetic(R, 200):
            if len(l) < 1500:
                print(l)
        print("# RSA: every rule of the encoding broken once, odd key lengths")
        for l in forged_pkcs1(R):
            print(l)
        seen = {}
        for l in rsa_random(R):
            k = l.split()[0] + l[-1]
            seen[k] = seen.get(k, 0) + 1
            if seen[k] % 23 == 1:
                print(l)


main()
