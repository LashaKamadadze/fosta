// uses: base/base.c crypto/hash.c crypto/base64.c
// The arithmetic under the curves, RSA, Poly1305 and Diffie-Hellman at the edges of its words: all ones, just under and
// over the prime, sums that carry through every word. 100,000 cases from fixed seeds against Python's integers: of those
// only digests are kept, one for a thousand cases (tests/crypto/make_carries.py, which draws the same numbers)
#include "../src/crypto/aead.c"
#include "../src/crypto/curve.c"
#include "../src/sys/dh.c"

static const char kept[] = {
#embed "crypto/carries.txt" suffix(, 0)
};
static u64 seed;
static u64 draw(void) { // splitmix64
    u64 z = seed += 0x9E3779B97F4A7C15;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9;
    z = (z ^ z >> 27) * 0x94D049BB133111EB;
    return z ^ z >> 31;
}
static u64 word(void) {
    const u64 k = draw() % 9;
    return k < 7 ? (const u64[]){0, 1, 2, ~0ull, ~0ull - 1, 1ull << 63, (1ull << 63) - 1}[k] : draw();
}
static u64 limb(u64 top) {
    const u64 k = draw() % 10;
    return k < 8 ? (const u64[]){0, 1, top - 1, top - 2, top >> 1, M51 - 18, M51 - 19, M51}[k] : draw() % top;
}
static Fe element(u64 top) {
    const u64 k = draw() % 16;
    static const Fe near[] = {{{M51 - 19, M51, M51, M51, M51}}, {{M51 - 18, M51, M51, M51, M51}}, {{M51 - 17, M51, M51, M51, M51}}, {{M51, M51, M51, M51, M51}}, {{M51 - 37, M51, M51, M51, M51}}};
    if (k < 5) return near[k]; // p - 1, p, p + 1, p + 18, p - 19
    if (k == 5) return top > M51 * 2 + 2 ? (Fe){{2 * (M51 - 18), 2 * M51, 2 * M51, 2 * M51, 2 * M51}} : near[3];
    if (k == 6) return (Fe){{top - 1, top - 1, top - 1, top - 1, top - 1}};
    Fe r;
    for (int i = 0; i < 5; i++) r.v[i] = limb(top);
    return r;
}
static Hash sum;
static void say_fe(Fe a) { u8 b[32]; fe_store(b, a); hash_add(&sum, b, 32); }
static void say(const u64 *a, int n) { hash_add(&sum, a, (size_t)n * 8); } // little endian, as these machines are

static void one_fe(int i) {
    const u64 top = (const u64[]){1ull << 51, 1ull << 52, 1ull << 53, (1ull << 54) - 152}[draw() % 4];
    const Fe a = element(top), b = element(top);
    say_fe(fe_mul(a, b)); say_fe(fe_square(a)); say_fe(fe_sub(a, b)); say_fe(fe_add(a, b));
    if (top <= 1ull << 52) { say_fe(fe_mul(fe_sub(a, b), fe_add(a, b))); say_fe(fe_sub(fe_square(fe_add(a, b)), fe_square(a))); } // sums go in without a carry
    if (i % 40 == 0) say_fe(fe_invert(a));
}
static void below(u64 *r, const u64 *m, int n) {
    const u64 k = draw() % 8;
    if (k < 4) { u64 t[BIG_MAX] = {k + 1}; big_sub(r, m, t, n); return; }
    if (k == 4) { memset(r, 0, (size_t)n * 8); r[0] = draw() % 3; return; }
    for (int i = 0; i < n; i++) r[i] = word();
    while (!big_less(r, m, n)) r[n - 1] >>= 1;
}
static void any(u64 *r, const u64 *m, int n) {
    const u64 k = draw() % 8;
    for (int i = 0; i < n; i++) r[i] = !k ? ~0ull : k < 4 ? m[i] : word();
    if (k == 2) r[0]--; // m is odd
    if (k == 3) for (int i = 0; i < n && !++r[i]; i++) {}
}
static void answers(const Mod *m, bool fixed) {
    u64 a[BIG_MAX], b[BIG_MAX], c[BIG_MAX], r[BIG_MAX], again[BIG_MAX];
    const int n = m->n;
    any(a, m->m, n); below(b, m->m, n); below(c, m->m, n);
    if (fixed) mul_n(r, a, b, m); else mont_mul(r, a, b, m->m, m->inv, n);
    if (fixed) { mont_mul(again, a, b, m->m, m->inv, n); if (memcmp(r, again, (size_t)n * 8)) die("two ways, two answers"); } // unrolled for its size, and not
    say(r, n);
    if (fixed) add_n(r, b, c, m); else mod_add(r, b, c, m->m, n);
    say(r, n);
    if (fixed) sub_n(r, b, c, m); else mod_sub(r, b, c, m->m, n);
    say(r, n);
}
static Mod moduli[5], big;
static void one_mod(int i) { (void)i; answers(&moduli[draw() % 5], true); }
static void one_rsa(int i) {
    if (i % 10 == 0) {
        const int n = (const int[]){16, 17, 24, 32, 33, 48, 64, 96, 128}[draw() % 9];
        u64 m[BIG_MAX];
        for (int k = 0; k < n; k++) m[k] = word();
        m[0] |= 1;
        if (!m[n - 1]) m[n - 1] = 1;
        mod_init(&big, m, n);
        say(big.rr, n);
    }
    answers(&big, false);
}
static void one_poly(int i) {
    (void)i;
    u64 k[4], t[12];
    u8 tag[16];
    Poly p;
    for (int j = 0; j < 4; j++) k[j] = word();
    const size_t n = 2 * (1 + draw() % 6);
    for (size_t j = 0; j < n; j++) t[j] = word();
    poly_init(&p, (u8 *)k);
    poly_add(&p, (u8 *)t, n * 8);
    poly_end(&p, tag);
    hash_add(&sum, tag, 16);
}
static void one_dh(int i) {
    (void)i;
    Num a, b, r;
    below(a.v, prime.v, L); below(b.v, prime.v, L);
    mul(&r, &a, &b);
    say(r.v, L);
}
int main(void) {
    Group g;
    group_init(&g, EC_P256); moduli[0] = g.p; moduli[1] = g.q;
    ed_order(&moduli[2]);
    group_init(&g, EC_P384); moduli[3] = g.p; moduli[4] = g.q;
    static const struct { const char *kind; int count; void (*one)(int); } T[] = {{"fe", 40000, one_fe}, {"mod", 40000, one_mod}, {"rsa", 6000, one_rsa}, {"poly", 10000, one_poly}, {"dh", 4000, one_dh}};
    int cases = 0, bad = 0;
    for (int k = 0; k < COUNT(T); k++) {
        seed = (u64)k + 1;
        hash_init(&sum, 256);
        for (int i = 0; i < T[k].count; i++) {
            T[k].one(i);
            cases++;
            if (i % 1000 != 999) continue;
            u8 h[32];
            char line[64];
            hash_end(&sum, h);
            hash_init(&sum, 256);
            int n = snprintf(line, sizeof line, "%s %d ", T[k].kind, i / 1000);
            for (int j = 0; j < 8; j++) n += snprintf(line + n, sizeof line - (size_t)n, "%02x", h[j]);
            snprintf(line + n, sizeof line - (size_t)n, "\n");
            if (strstr(kept, line)) continue;
            bad++;
            printf("%s: one of the cases %d to %d is wrong\n", T[k].kind, i - 999, i);
        }
    }
    printf("%d cases, %d thousands wrong\n", cases, bad);
    return bad != 0;
}
