"""Writes tests/crypto/carries.txt: what Python's integers say about the 100,000 cases of tests/test_carries.c.

  python3 -I tests/crypto/make_carries.py > tests/crypto/carries.txt     (a few seconds)
  python3 -I tests/crypto/make_carries.py show KIND CASE                 the numbers of one case, when a digest differs

Both sides draw the same numbers from the same seed. One digest stands for a thousand cases.
Before that it proves on paper what no example can: that no intermediate sum outgrows its word (bounds()).
"""
import hashlib, sys

M64 = 2**64 - 1
P25519 = 2**255 - 19
MODULI = [2**256 - 2**224 + 2**192 + 2**96 - 1,
          0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551,
          2**252 + 27742317777372353535851937790883648493,
          2**384 - 2**128 - 2**96 + 2**32 - 1,
          0xffffffffffffffffffffffffffffffffffffffffffffffffc7634d81f4372ddf581a0db248b0a77aecec196accc52973]
OAKLEY2 = int("FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F1437"
              "4FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE649286651ECE65381FFFFFFFFFFFFFFFF", 16)
KINDS = [("fe", 40000), ("mod", 40000), ("rsa", 6000), ("poly", 10000), ("dh", 4000)]


class Draw:  # splitmix64
    def __init__(self, seed):
        self.s = seed

    def __call__(self):
        self.s = self.s + 0x9E3779B97F4A7C15 & M64
        z = self.s
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9 & M64
        z = (z ^ z >> 27) * 0x94D049BB133111EB & M64
        return z ^ z >> 31

    def word(self):
        k = self() % 9
        return [0, 1, 2, M64, M64 - 1, 1 << 63, (1 << 63) - 1][k] if k < 7 else self()

    def limb(self, top):
        k = self() % 10
        edge = [0, 1, top - 1, top - 2, top >> 1, 2**51 - 19, 2**51 - 20, 2**51 - 1]
        return edge[k] if k < 8 else self() % top


join = lambda w, bits: sum(x << bits * i for i, x in enumerate(w))
le = lambda x, n: x.to_bytes(n, "little")


def element(d, top):  # of the field of 2^255 - 19, as five limbs
    k = d() % 16
    if k < 5:
        x = P25519 + [-1, 0, 1, 18, -19][k]
        return [x >> 51 * i & 2**51 - 1 for i in range(4)] + [x >> 204]
    if k == 5:
        return [2 * (2**51 - 19)] + [2 * (2**51 - 1)] * 4 if top > 2**52 else [2**51 - 1] * 5
    if k == 6:
        return [top - 1] * 5
    return [d.limb(top) for _ in range(5)]


def fe(d, i):
    top = [2**51, 2**52, 2**53, 2**54 - 152][d() % 4]
    a, b = element(d, top), element(d, top)
    x, y = join(a, 51), join(b, 51)
    out = [x * y, x * x, x - y, x + y]
    if top <= 2**52:
        out += [(x - y) * (x + y), (x + y) ** 2 - x * x]
    if i % 40 == 0:
        out.append(pow(x, P25519 - 2, P25519))
    return (a, b), b"".join(le(v % P25519, 32) for v in out)


def below(d, m, n):  # a number below m
    k = d() % 8
    if k < 4:
        return m - 1 - k
    if k == 4:
        return d() % 3
    w = [d.word() for _ in range(n)]
    while join(w, 64) >= m:
        w[-1] >>= 1
    return join(w, 64)


def any_(d, m, n):  # a number below R
    k = d() % 8
    if k < 4:
        return [2**(64 * n) - 1, m, m - 1, m + 1][k]
    return join([d.word() for _ in range(n)], 64)


def answers(d, m, n):
    a, b, c = any_(d, m, n), below(d, m, n), below(d, m, n)
    out = [a * b * pow(2**(64 * n), -1, m), b + c, b - c]
    return (m, a, b, c), b"".join(le(v % m, 8 * n) for v in out)


def mod(d, i):
    m = MODULI[d() % 5]
    return answers(d, m, 6 if m >> 256 else 4)


def rsa_modulus(d):
    n = [16, 17, 24, 32, 33, 48, 64, 96, 128][d() % 9]
    w = [d.word() for _ in range(n)]
    w[0] |= 1
    w[-1] = w[-1] or 1
    return join(w, 64), n


held = [None]
def rsa(d, i):
    if i % 10 == 0:
        held[0] = rsa_modulus(d)
    m, n = held[0]
    nums, out = answers(d, m, n)
    return nums, (le(2**(128 * n) % m, 8 * n) if i % 10 == 0 else b"") + out


def poly(d, i):
    key = b"".join(le(d.word(), 8) for _ in range(4))
    text = b"".join(le(d.word(), 8) for _ in range(2 * (1 + d() % 6)))
    r = int.from_bytes(key[:16], "little") & 0x0ffffffc0ffffffc0ffffffc0fffffff
    h = 0
    for k in range(0, len(text), 16):
        h = (h + int.from_bytes(text[k:k + 16], "little") + 2**128) * r % (2**130 - 5)
    return (key.hex(), text.hex()), le(h + int.from_bytes(key[16:], "little") & 2**128 - 1, 16)


def dh(d, i):
    a, b = below(d, OAKLEY2, 16), below(d, OAKLEY2, 16)
    return (a, b), le(a * b * pow(2**1024, -1, OAKLEY2) % OAKLEY2, 128)


# ── On paper ──
def bounds():
    """Every step below only adds and multiplies numbers that are not negative, so the largest inputs give the largest sums."""
    fits = lambda x, bits: x < 2**bits or sys.exit("an intermediate number is too large")
    m51 = 2**51 - 1

    def wide(r):  # fe_wide; returns the largest limbs it can give
        c = 0
        for x in r:
            fits(x + c, 128)
            c = x + c >> 51
            fits(c, 64)  # the code keeps only 64 bits of it
        fits(m51 + 19 * c, 64)
        return [m51, m51 + (m51 + 19 * c >> 51), m51, m51, m51]

    def mul(a, b):
        for x in b[1:]:
            fits(19 * x, 64)
        return wide([sum(a[j] * (b[k - j] if j <= k else 19 * b[5 + k - j]) for j in range(5)) for k in range(5)])

    def square(a):
        for x in a:
            fits(2 * x, 64)
            fits(19 * x, 64)
        return mul(a, a)

    def add(a, b):
        return [x + y for x, y in zip(a, b)]

    def sub(a, b):
        eight = [8 * (m51 - 18)] + [8 * m51] * 4
        all(y <= e for y, e in zip(b, eight)) or sys.exit("fe_sub would go below zero")
        c = 0
        for x, e in zip(a, eight):
            fits(x + e + c, 64)
            c = x + e + c >> 51
        return [m51 + 19 * c] + [m51] * 4
    for top in (2**54,):  # what the comment at the head of curve.c promises
        mul([top] * 5, [top] * 5)
        square([top] * 5)
    out = [max(x) for x in zip(mul([2**54] * 5, [2**54] * 5), sub([2**54] * 5, [0] * 5))]  # of any of them
    max(out) < 2**51 + 2**13 or sys.exit("the promise about results does not hold")
    # The ladder, the additions of Edwards points and reading one, line by line as they stand in curve.c
    x2 = z2 = x3 = z3 = x1 = out
    a, b = add(x2, z2), sub(x2, z2)
    aa, bb = square(a), square(b)
    e = sub(aa, bb)
    da, cb = mul(sub(x3, z3), a), mul(add(x3, z3), b)
    square(add(da, cb)), mul(x1, square(sub(da, cb))), mul(aa, bb)
    mul(e, add(aa, mul(e, [121665, 0, 0, 0, 0])))
    c, zz = mul(mul(out, out), out), mul(out, out)
    A, B = mul(sub(out, out), sub(out, out)), mul(add(out, out), add(out, out))
    D = add(zz, zz)
    E, F, G, H_ = sub(B, A), sub(D, c), add(D, c), add(B, A)
    mul(E, F), mul(G, H_), mul(F, G), mul(E, H_)
    s = add(aa, bb)
    e2, g = sub(square(add(out, out)), s), sub(bb, aa)
    f = sub(g, add(zz, zz))
    h = sub([0] * 5, s)
    mul(e2, f), mul(g, h), mul(f, g), mul(e2, h)
    yy = square(out)
    u, v = sub(yy, [1, 0, 0, 0, 0]), add(mul(yy, out), [1, 0, 0, 0, 0])
    v3 = mul(square(v), v)
    mul(mul(square(v3), v), u), mul(mul(u, v3), out), mul(v, square(out)), sub([0] * 5, u)
    # Poly1305: the largest r there is, and h as large as one round leaves it, until it grows no more
    r0, r1, r2 = 0xffc0fffffff, 0xfffffc0ffff, 0x00ffffffc0f
    h0 = h1 = h2 = 0
    for _ in range(4):
        x0, x1_, x2_ = h0 + 2**44 - 1, h1 + 2**44 - 1, h2 + 2**40 - 1 + 2**40
        d0 = x0 * r0 + x1_ * 20 * r2 + x2_ * 20 * r1
        d1 = x0 * r1 + x1_ * r0 + x2_ * 20 * r2
        d2 = x0 * r2 + x1_ * r1 + x2_ * r0
        for d in (d0, d1, d2):
            fits(d, 107)  # so that what is carried on, d >> 44, has less than 64 bits
        d1 += d0 >> 44
        d2 += d1 >> 44
        fits(d2, 128)
        t = 2**44 - 1 + (d2 >> 42) * 5
        fits(t, 64)
        h0, h1, h2 = 2**44 - 1, 2**44 - 1 + (t >> 44), 2**42 - 1
    # A row of a Montgomery product: a b + what stands there + what is carried
    M64 * M64 + 2 * M64 == 2**128 - 1 or sys.exit("a row does not fit")


def main():
    bounds()
    show = sys.argv[2:] if sys.argv[1:2] == ["show"] else None
    for number_, (kind, count) in enumerate(KINDS):
        d, h = Draw(number_ + 1), hashlib.sha256()
        for i in range(count):
            nums, out = globals()[kind](d, i)
            if show and kind == show[0] and i == int(show[1]):
                print(*(x if isinstance(x, (str, list)) else hex(x) for x in nums), out.hex(), sep="\n")
                return
            h.update(out)
            if i % 1000 == 999 and not show:
                print(kind, i // 1000, h.hexdigest()[:16])
                h = hashlib.sha256()


main()
