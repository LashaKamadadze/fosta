// uses: base/base.c mail/parts.c crypto/*.c draw/inflate.c pim/pgp*.c pim/mime*.c pim/charset.c pim/smime*.c mail/plain.c
// A key that its owner has withdrawn is never used again, wherever the news came from, wherever else the key is, and in whatever order the two came.
// First the ways one by one; then by chance, against a slow judge of this file that keeps every signature it was ever shown.
#include "pgp_make.h"
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/resource.h>

static int stage; // which case, for the messages

// ── The ways of a key ───────────────────────────────────────────
typedef struct { Pair main, sub; const char *who; Buf cert; } Person; // cert: as it was before anything was withdrawn
static void whose(const char *who, char keep[80]) { snprintf(keep, 80, "Tea <%s>", who); UID = (Bytes){(u8 *)keep, strlen(keep)}; }
static Buf for_letters(void) { Buf f = {0}; pgp_subpacket(&f, 27, &(u8){CAN_ENCRYPT}, 1); return f; }
static Person person(const char *who, int ver) {
    static char name[80];
    Person p = {.main = pair_of(ver, ALG_ED25519, 0, 0, 0), .sub = pair_of(ver, ALG_X25519, 0, 0, 0), .who = who};
    Buf flags = for_letters();
    whose(who, name);
    begin(&p.cert, &p.main, NULL);
    add_key(&p.cert, PKT_PUBSUB, &p.sub);
    add(&p.cert, PKT_SIG, sig_of(&p.main, 0x18, &p.main, &p.sub, now - 200 * DAY, &flags));
    buf_free(&flags);
    return p;
}
static void person_free(Person *p) { buf_free(&p->main.pub); buf_free(&p->sub.pub); buf_free(&p->cert); }
static Buf withdrawal(const Person *p, bool only_sub) {
    Buf s = {0};
    add(&s, PKT_SIG, sig_of(&p->main, only_sub ? 0x28 : 0x20, &p->main, only_sub ? &p->sub : NULL, now - DAY, NULL));
    return s;
}
static Buf withdrawn_cert(const Person *p, bool only_sub) {
    Buf s = withdrawal(p, only_sub), all = with(&p->cert, &p->main, &s, !only_sub);
    buf_free(&s);
    return all;
}
static bool import(const Buf *b) { char err[CRYPT_ERR]; return pgp_import(b->p, b->n, err); }
static bool lone(const Buf *sig) { // as programs hand it out: a signature alone in a block for keys
    Buf a = {0};
    char err[CRYPT_ERR];
    pgp_armor_put("PUBLIC KEY BLOCK", sig->p, sig->n, &a);
    const bool ok = pgp_import(a.p, a.n, err);
    buf_free(&a);
    return ok;
}
static void field(Buf *out, const char *name, const char *who, const Buf *cert) {
    buf_fmt(out, "%s: addr=%s; keydata=", name, who);
    base64_encode(cert->p, cert->n, false, out);
    buf_str(out, "\r\n");
}
static void dated(Buf *out, i64 when) {
    char day[80];
    time_t t = when;
    struct tm tm;
    strftime(day, sizeof day, "%a, %d %b %Y %H:%M:%S +0000", gmtime_r(&t, &tm));
    buf_fmt(out, "Date: %s\r\n", day);
}
static void letter(const char *who, const Buf *cert, i64 when) { // from him, with his key
    Buf h = {0};
    buf_fmt(&h, "From: %s\r\n", who);
    dated(&h, when);
    field(&h, "Autocrypt", who, cert);
    pgp_autocrypt_seen(h.p);
    buf_free(&h);
}
static void passed_on(const char *who, const Buf *cert, i64 when) { // somebody else's letter to both of us, with his key in it
    Buf outer = {0}, inner = {0};
    buf_fmt(&outer, "From: other@x.ge\r\nTo: me@x.ge, %s\r\n", who);
    dated(&outer, when);
    field(&inner, "Autocrypt-Gossip", who, cert);
    pgp_gossip_seen(outer.p, inner.p);
    buf_free(&outer); buf_free(&inner);
}
static void agree(const char *who) { pgp_autocrypt_accept((const char *const[]){who, NULL}); }
static bool sealed_to(const char *who, u8 id[8]) { // whether a letter can be encrypted for him, and which key of his it was
    Buf out = {0}, raw = {0};
    char err[CRYPT_ERR], kind[40];
    if (!pgp_encrypt("x", 1, (const char *const[]){who, NULL}, NULL, NULL, &out, err)) return false;
    const char *at = out.p;
    Pkt k = {0};
    if (!pgp_armor_next(&at, out.p + out.n, kind, &raw) || !pgp_pkt_next(&(Rd){(u8 *)raw.p, (u8 *)raw.p + raw.n, false}, &k) || k.tag != PKT_PKESK) die("no letter came out");
    memcpy(id, k.body.p + (k.body.p[0] == 6 ? 3 : 1), 8); // version 6 writes the whole fingerprint, and its id is the beginning of that
    pgp_pkt_free(&k);
    buf_free(&out); buf_free(&raw);
    return true;
}
static bool can(const char *who) { // every way to ask must say the same
    u8 id[8];
    KeyInfo k;
    char missing[256];
    const bool yes = sealed_to(who, id);
    const bool found = pgp_find(who, &k) && k.encrypts, ready = pgp_crypt_ready(CRYPT_PGP, (const char *const[]){who, NULL}, missing);
    CHECK(found == yes && ready == yes, "%d: a letter can be sealed: %d, but found: %d, ready: %d", stage, yes, found, ready);
    // To pass on what is withdrawn would bring others to use it
    Buf in = {0};
    char outer[300];
    snprintf(outer, sizeof outer, "To: %s, nobody@x.ge\r\n", who);
    buf_str(&in, "\r\nx");
    pgp_gossip_put(outer, &in);
    CHECK(yes || !strstr(in.p, "Autocrypt-Gossip"), "%d: passed on", stage);
    buf_free(&in);
    return yes;
}

// ── One by one ──────────────────────────────────────────────────
enum { RING_AFTER_YES, LONE_AFTER_YES, OLDER_LETTER, BY_SOMEBODY, LETTER_THEN_RING, RING_THEN_LETTER, DELETED_AND_BACK, LATER_WITHOUT, OTHER_NAME, HUGE_LETTER, WAYS };
static void every_way(void) {
    static const char *const SAID[WAYS] = {"the ring hears it after the yes", "a lone withdrawal after the yes", "in an older letter", "passed on by somebody", "a letter says it, then the key is imported",
        "in the ring, and a letter says it", "deleted, and imported as it was", "his next letter is silent about it", "in a letter that is not from him", "in a letter with a key so large that it is not kept"};
    for (int way = 0; way < WAYS; way++) for (int subkey = 0; subkey < 2; subkey++) for (int ver = 4; ver <= 6; ver += 2) {
        if (way == LONE_AFTER_YES && subkey) continue; // of a subkey nobody hands out such a thing
        stage = way * 100 + subkey * 10 + ver;
        char who[40];
        snprintf(who, sizeof who, "eto%d@x.ge", stage);
        Person p = person(who, ver);
        Buf gone = withdrawn_cert(&p, subkey), sig = withdrawal(&p, subkey);
        forget();
        if (way == RING_THEN_LETTER || way == DELETED_AND_BACK) CHECK(import(&p.cert), "%d", stage);
        else if (way != LETTER_THEN_RING) { letter(who, &p.cert, now - 5000); agree(who); }
        CHECK(can(who) == (way != LETTER_THEN_RING), "%d: %s: before", stage, SAID[way]);
        switch (way) {
        case RING_AFTER_YES: import(&gone); break;
        case LONE_AFTER_YES: lone(&sig); break;
        case OLDER_LETTER: letter(who, &gone, now - 9000); break;
        case BY_SOMEBODY: passed_on(who, &gone, now - 3000); break;
        case LETTER_THEN_RING: letter(who, &gone, now - 5000); CHECK(!can(who), "%d", stage); import(&p.cert); break;
        case RING_THEN_LETTER: letter(who, &gone, now - 5000); break;
        case DELETED_AND_BACK: import(&gone); CHECK(!can(who), "%d", stage); forget(); import(&p.cert); break;
        case LATER_WITHOUT: letter(who, &gone, now - 4000); letter(who, &p.cert, now - 3000); agree(who); break;
        case HUGE_LETTER: {
            Buf huge = {0}, photo = {0};
            for (int i = 0; i < 160000; i++) buf_ch(&photo, 'x');
            buf_add(&huge, gone.p, gone.n); pgp_pkt_put(&huge, PKT_UATTR, photo.p, photo.n);
            letter(who, &huge, now - 3000);
            buf_free(&huge); buf_free(&photo);
            break;
        }
        case OTHER_NAME: letter("mallory@x.ge", &gone, now - 3000); break;
        }
        CHECK(!can(who), "%d: %s: used", stage, SAID[way]);
        writer = who;
        CHECK(subkey || signed_at(&p.main, now - DAY / 2) != SIG_GOOD, "%d: %s: believed", stage, SAID[way]);
        writer = "tea@x.ge";
        buf_free(&gone); buf_free(&sig); person_free(&p);
    }
    forget();
}
static void standing_twice(void) { // the binding on the first, the withdrawal on the second
    for (int way = 0; way < 6; way++) { // the subkey, or the key itself hung in once more by its name; new, joined with one that is here, or that one comes later
        const bool name = way & 1;
        const int order = way / 2;
        stage = way;
        Person p = person("two@x.ge", 4);
        Buf twice = {0}, sig = {0};
        buf_add(&twice, p.cert.p, p.cert.n);
        if (name) { pgp_pkt_put(&twice, PKT_UID, UID.p, UID.n); add(&twice, PKT_SIG, sig_of(&p.main, 0x30, &p.main, NULL, now - DAY, NULL)); }
        else { add_key(&twice, PKT_PUBSUB, &p.sub); sig = withdrawal(&p, true); buf_add(&twice, sig.p, sig.n); }
        forget();
        if (order == 1) CHECK(import(&p.cert) && can("two@x.ge"), "%d", way);
        CHECK(import(&twice) || (name && order != 1), "%d", way); // of a key of version 4 without a name nothing holds
        if (order == 2) import(&p.cert);
        CHECK(!can("two@x.ge"), "%d: %s withdrawn where it stands the second time", way, name ? "a name" : "a subkey");
        buf_free(&twice); buf_free(&sig); person_free(&p);
    }
    forget();
}
static void only_name(void) { // the one name of a key is withdrawn: with its old signature, or the withdrawal alone; in a file, or in a letter
    for (int way = 0; way < 8; way++) {
        const bool alone = way & 1, by_letter = way & 2;
        stage = way;
        Person p = person("name@x.ge", way & 4 ? 6 : 4);
        Buf news = {0};
        add_key(&news, PKT_PUBKEY, &p.main);
        pgp_pkt_put(&news, PKT_UID, UID.p, UID.n);
        if (!alone) add(&news, PKT_SIG, sig_of(&p.main, 0x13, &p.main, NULL, now - 300 * DAY, NULL));
        add(&news, PKT_SIG, sig_of(&p.main, 0x30, &p.main, NULL, now - DAY, NULL));
        forget();
        CHECK(import(&p.cert) && can("name@x.ge"), "%d", way);
        if (by_letter) letter("name@x.ge", &news, now - 5000); else CHECK(import(&news), "%d: it belongs to one that is here", way);
        CHECK(!can("name@x.ge"), "%d: a letter goes to the name that was withdrawn", way);
        import(&p.cert); // and once more without the news
        CHECK(!can("name@x.ge"), "%d: again", way);
        buf_free(&news); person_free(&p);
    }
    forget();
}
static void refused(void) { // what is too large or not understood is not taken, but what it withdraws is, and that is said
    for (int way = 0; way < 8; way++) { // too many names, or a packet that nobody knows; the key or its subkey; alone or behind a good one
        const bool strange = way & 1, subkey = way & 2, alone = way & 4;
        stage = way;
        Person p = person("big@x.ge", 4), q = person("good@x.ge", 4);
        Buf gone = withdrawn_cert(&p, subkey), all = {0}, junk = {0};
        char err[CRYPT_ERR] = "";
        for (int i = 0; i < 130 && !strange; i++) { char name[20]; snprintf(name, sizeof name, "junk %d", i); pgp_pkt_put(&junk, PKT_UID, name, strlen(name)); }
        if (strange) pgp_pkt_put(&junk, 22, "what is this", 12);
        if (!alone) buf_add(&all, q.cert.p, q.cert.n);
        Buf big = with(&gone, &p.main, &junk, false);
        buf_add(&all, big.p, big.n);
        forget();
        CHECK(import(&p.cert) && can("big@x.ge"), "%d", way);
        const bool ok = pgp_import(all.p, all.n, err);
        CHECK(!can("big@x.ge"), "%d: used", way);
        CHECK(err[0], "%d: nothing said of what was refused", way);
        CHECK(alone || (ok && can("good@x.ge")), "%d: the other one", way);
        buf_free(&gone); buf_free(&all); buf_free(&junk); buf_free(&big); person_free(&p); person_free(&q);
    }
    forget();
}
static void rival_signers(void) { // of two that a signature names, both here: what verifies counts, not what came last
    Pair p = pair_of(4, ALG_ED25519, 0, 0, 0), q = pair_of(4, ALG_ED25519, 0, 0, 0);
    Buf certs[2] = {0};
    char name[80];
    whose("tea@x.ge", name); begin(&certs[0], &p, NULL);
    whose("other@x.ge", name); begin(&certs[1], &q, NULL);
    for (int i = 0; i < 8; i++) { // the order of the two in the signature, that of coming, and which of them it was
        Buf loose = {0};
        const Pair *by = i & 4 ? &q : &p;
        writer = i & 4 ? "other@x.ge" : "tea@x.ge";
        const Pair *first = i & 1 ? &q : &p, *second = i & 1 ? &p : &q;
        forget();
        CHECK(import(&certs[i >> 1 & 1]) && import(&certs[!(i >> 1 & 1)]));
        pgp_subpacket(&loose, 16, first->k.id, 8); pgp_subpacket(&loose, 16, second->k.id, 8);
        Buf sig = plain_sig(by, now - DAY, &loose);
        const SigState is = checked(&sig);
        CHECK(is == SIG_GOOD, "%d: %d", i, is);
        sig.p[sig.n - 3] ^= 1;
        CHECK(checked(&sig) == SIG_BAD, "%d: damaged", i);
        buf_free(&loose); buf_free(&sig);
    }
    writer = "tea@x.ge";
    // One of them is only known from letters: it vouches for nothing, but it did sign
    forget();
    CHECK(import(&certs[1]));
    letter("tea@x.ge", &certs[0], now - 5000);
    Buf loose = {0};
    pgp_subpacket(&loose, 16, p.k.id, 8); pgp_subpacket(&loose, 16, q.k.id, 8);
    Buf sig = plain_sig(&p, now - DAY, &loose);
    CHECK(checked(&sig) == SIG_UNTRUSTED, "%d", checked(&sig));
    forget();
    buf_free(&loose); buf_free(&sig); buf_free(&certs[0]); buf_free(&certs[1]); buf_free(&p.pub); buf_free(&q.pub);
}

static void told(void) { // what became of each of them
    Person a = person("one@x.ge", 4), b = person("two@x.ge", 6), c = person("three@x.ge", 4);
    Buf file = {0}, big = {0}, sig = withdrawal(&c, false), gone = withdrawn_cert(&b, false);
    char err[CRYPT_ERR];
    for (int i = 0; i < 130; i++) { char name[20]; pgp_pkt_put(&big, PKT_UID, name, (size_t)snprintf(name, sizeof name, "junk %d", i)); }
    Buf large = with(&gone, &b.main, &big, false);
    forget();
    CHECK(import(&a.cert) && pgp_import(a.cert.p, a.cert.n, err) && !err[0], "%s", err);
    buf_add(&file, a.cert.p, a.cert.n); buf_add(&file, large.p, large.n);
    add_key(&file, PKT_PUBKEY, &c.main); // without a name, or a signature
    CHECK(pgp_import(file.p, file.n, err));
    CHECK(strstr(err, "Tea <two@x.ge>: This key has more parts than any honest one, so it was not taken. What it withdraws is not used any more."), "%s", err);
    CHECK(strstr(err, ": This key has no valid signature of its own, so it cannot be used.") && strstr(err, "Added: Tea <one@x.ge>."), "%s", err);
    CHECK(!strstr(err, "more were refused"), "%s", err);
    file.n = 0;
    for (int i = 0; i < 9; i++) buf_add(&file, large.p, large.n);
    CHECK(!pgp_import(file.p, file.n, err) && strstr(err, "\n3 more were refused.") && !strstr(err, "Added"), "%s", err);
    Buf alone = {0};
    pgp_armor_put("PUBLIC KEY BLOCK", sig.p, sig.n, &alone);
    CHECK(!pgp_import(alone.p, alone.n, err) && strstr(err, "cannot be checked. It is kept, and looked at when that key comes.") && !strstr(err, "will not be used"), "%s", err); // it may be a forged one: nothing is promised
    file.n = 0;
    buf_add(&file, a.cert.p, a.cert.n); buf_add(&file, c.cert.p, c.cert.n - 20); // cut off
    CHECK(pgp_import(file.p, file.n, err) && strstr(err, "The end of the file is damaged"), "%s", err);
    // One that comes alone, before there is anything it could be about: it says so, and it counts
    CHECK(!can("three@x.ge"));
    forget();
    CHECK(import(&c.cert) && !can("three@x.ge"));
    // A forged one alone does no harm
    sig.p[sig.n - 9] ^= 1;
    Person d = person("four@x.ge", 4);
    Buf false_one = withdrawal(&d, false);
    false_one.p[false_one.n - 9] ^= 1;
    lone(&false_one);
    CHECK(import(&d.cert) && can("four@x.ge"));
    alone.n = 0;
    pgp_armor_put("PUBLIC KEY BLOCK", false_one.p, false_one.n, &alone);
    CHECK(!pgp_import(alone.p, alone.n, err) && strstr(err, "is in your list, but the signature is not valid") && !strstr(err, "not in your list"), "%s", err); // now it can be checked
    CHECK(can("four@x.ge"));
    forget();
    // Without a signed word about who made it, anybody can put other ids before the right one. Eight are kept; with more it says that nothing is, and it works once the key is here
    for (int others = 6; others < 10; others++) {
        Person e = person("five@x.ge", 4);
        Buf loose = {0}, one = {0};
        for (int i = 0; i < others; i++) for (int twice = 0; twice < 2; twice++) pgp_subpacket(&loose, 16, (const u8[8]){1, 2, 3, 4, 5, 6, (u8)others, (u8)i}, 8);
        pgp_subpacket(&loose, 16, e.main.k.id, 8);
        add(&one, PKT_SIG, old_withdrawal(&e.main, now - DAY, &loose));
        alone.n = 0;
        pgp_armor_put("PUBLIC KEY BLOCK", one.p, one.n, &alone);
        CHECK(!pgp_import(alone.p, alone.n, err) && !strstr(err, "It is kept") == (others > 7) && !strstr(err, "too many keys to be kept") == (others < 8), "%d: %s", others, err);
        CHECK(import(&e.cert) && can("five@x.ge") == (others > 7), "%d", others);
        CHECK(others < 8 || (pgp_import(alone.p, alone.n, err) && !can("five@x.ge")), "%d: %s", others, err);
        forget();
        buf_free(&loose); buf_free(&one); person_free(&e);
    }
    // And when one that it names is here, and did not make it, it is still kept for the other
    Person f = person("six@x.ge", 4);
    Buf two = {0}, one = {0};
    pgp_subpacket(&two, 16, d.main.k.id, 8); pgp_subpacket(&two, 16, f.main.k.id, 8);
    add(&one, PKT_SIG, old_withdrawal(&f.main, now - DAY, &two));
    alone.n = 0;
    pgp_armor_put("PUBLIC KEY BLOCK", one.p, one.n, &alone);
    CHECK(import(&d.cert) && !pgp_import(alone.p, alone.n, err) && strstr(err, "It is kept"), "%s", err);
    CHECK(import(&f.cert) && !can("six@x.ge") && can("four@x.ge"));
    forget();
    buf_free(&two); buf_free(&one); person_free(&f);
    buf_free(&alone);
    buf_free(&file); buf_free(&big); buf_free(&sig); buf_free(&gone); buf_free(&large); buf_free(&false_one);
    person_free(&a); person_free(&b); person_free(&c); person_free(&d);
}
// A new start of the program is a process of its own: it has nothing but what lies on the disk
static char self[300];
static bool after_a_start(const char *who) { // whether a letter can be encrypted for him then
    char cmd[500];
    snprintf(cmd, sizeof cmd, "'%s' --can '%s'", self, who);
    const int is = system(cmd);
    if (is != 0 && is != 1 << 8) die("no new start: %d", is);
    return !is;
}
static void folder(bool there) { // something else stands where the record lies, so that it cannot be read
    char dir[200], away[210];
    snprintf(dir, sizeof dir, "%s/fosta/keys/withdrawn", home);
    snprintf(away, sizeof away, "%s.away", dir);
    if (there ? unlink(dir) || rename(away, dir) : rename(dir, away) || !write_file(dir, "x", 1, 0600)) die("the folder of the test");
}
static void disk_full(bool yes) { const struct rlimit l = {yes ? 0 : RLIM_INFINITY, RLIM_INFINITY}; setrlimit(RLIMIT_FSIZE, &l); } // nothing goes into any file any more
static void new_start(void) {
    Person p = person("start@x.ge", 4), q = person("room@x.ge", 6), other = person("any@x.ge", 4);
    Buf gone = withdrawn_cert(&p, true), late = withdrawn_cert(&q, false), sig = withdrawal(&q, false), junk = {0}, out = {0};
    char err[CRYPT_ERR];
    KeyInfo k;
    for (int i = 0; i < 130; i++) { char name[20]; pgp_pkt_put(&junk, PKT_UID, name, (size_t)snprintf(name, sizeof name, "junk %d", i)); }
    Buf large = with(&late, &q.main, &junk, false);
    forget();
    CHECK(import(&p.cert) && import(&q.cert) && import(&other.cert) && after_a_start("start@x.ge") && after_a_start("room@x.ge"));
    letter("start@x.ge", &gone, now - 5000); // only the record knows it: the ring has the key as it was
    CHECK(!can("start@x.ge") && !after_a_start("start@x.ge"));
    // The record cannot be read: nobody can tell of any key, so nothing is encrypted and nothing believed, and that is what is said
    folder(false);
    CHECK(!after_a_start("start@x.ge") && !after_a_start("any@x.ge") && !after_a_start("room@x.ge"));
    CHECK(import(&other.cert) && !can("any@x.ge") && !can("start@x.ge") && pgp_find("any@x.ge", &k) && k.unsure && !k.encrypts && !k.revoked);
    CHECK(!pgp_encrypt("x", 1, (const char *const[]){"any@x.ge", NULL}, NULL, NULL, &out, err) && strstr(err, "could not be read from the disk"), "%s", err);
    writer = "any@x.ge";
    CHECK(signed_at(&other.main, now - DAY) == SIG_UNTRUSTED);
    writer = "tea@x.ge";
    folder(true);
    CHECK(import(&other.cert) && after_a_start("any@x.ge") && !after_a_start("start@x.ge") && can("any@x.ge") && !can("start@x.ge"));
    // The disk is full, and the news stands in a key that is refused: nothing else could keep it. The person is told what that means, each time, until it is true no more
    signal(SIGXFSZ, SIG_IGN);
    for (int i = 0; i < 3; i++) {
        disk_full(true);
        const bool taken = i < 2 ? pgp_import(large.p, large.n, err) : lone(&sig);
        disk_full(false);
        CHECK(!taken && (i == 2 || strstr(err, "could not be written down. Until Fosta is closed it is not used.")), "%d: %s", i, err);
        if (i) continue;
        CHECK(after_a_start("room@x.ge")); // as it was said
        disk_full(true);
        CHECK(!can("room@x.ge"));
    }
    CHECK(!can("room@x.ge") && can("any@x.ge")); // any use of keys, and it is on the disk: seen from outside
    CHECK(!after_a_start("room@x.ge") && after_a_start("any@x.ge"));
    CHECK(!pgp_import(large.p, large.n, err) && strstr(err, "What it withdraws is not used any more."), "%s", err);
    // And when it came with a letter, where nobody waits for an answer: that it is not on the disk can be asked, until it is
    Person r = person("bar@x.ge", 4);
    Buf came = withdrawn_cert(&r, false);
    CHECK(import(&r.cert) && can("bar@x.ge") && !pgp_withdrawn_unwritten());
    disk_full(true); letter("bar@x.ge", &came, now - 5000); disk_full(false);
    CHECK(pgp_withdrawn_unwritten() && after_a_start("bar@x.ge"));
    pgp_init(); // "Try again"
    CHECK(!pgp_withdrawn_unwritten() && !after_a_start("bar@x.ge") && !can("bar@x.ge"));
    buf_free(&came); person_free(&r);
    forget();
    buf_free(&gone); buf_free(&late); buf_free(&sig); buf_free(&junk); buf_free(&large); buf_free(&out); person_free(&p); person_free(&q); person_free(&other);
}
static char *record(void) { // the newest file in the folder of what was withdrawn, malloc'd
    char cmd[200], line[300] = "";
    snprintf(cmd, sizeof cmd, "ls -t '%s'/fosta/keys/withdrawn/* 2>/dev/null | head -n1", home);
    FILE *f = popen(cmd, "r");
    if (!f || !fgets(line, sizeof line, f)) line[0] = 0;
    if (f) pclose(f);
    line[strcspn(line, "\n")] = 0;
    return xstrdup(line);
}
// While a letter is being sealed the news comes: before the key is used it is asked for once more
typedef struct { const Buf *cert; double since, done; } News;
static void *news_come(void *arg) { News *n = arg; usleep(30000); letter("busy@x.ge", n->cert, now - 4000); n->done = now_s() - n->since; return NULL; }
static void while_sealing(void) {
    Person p = person("busy@x.ge", 4);
    Buf gone = withdrawn_cert(&p, false), out = {0}, large = {0};
    char err[CRYPT_ERR];
    KeyInfo k;
    forget();
    CHECK(pgp_generate("Me", "me@x.ge", NULL, err) && import(&p.cert) && can("busy@x.ge"));
    for (int i = 0; i < 120 << 10; i++) buf_add(&large, (char[1024]){'x'}, 1024); // it is hashed for the signature first, and that lasts longer than the news needs
    News n = {.cert = &gone, .since = now_s()};
    pthread_t t;
    pthread_create(&t, NULL, news_come, &n);
    const bool sealed = pgp_encrypt(large.p, large.n, (const char *const[]){"busy@x.ge", NULL}, "me@x.ge", NULL, &out, err);
    const double took = now_s() - n.since;
    pthread_join(t, NULL);
    CHECK(!sealed && !out.n && n.done < took, "sealed after %.2f s, the news came at %.2f", took, n.done);
    CHECK(pgp_find("me@x.ge", &k) && pgp_delete(k.fingerprint));
    forget();
    buf_free(&gone); buf_free(&out); buf_free(&large); person_free(&p);
}
// Two that wait for the disk, and one of them cannot be written for another reason; and a folder whose name may not be there after a power cut
static void one_by_one(void) {
    Person a = person("a@x.ge", 4), b = person("b@x.ge", 4);
    Buf gone[2] = {withdrawn_cert(&a, true), withdrawn_cert(&b, true)}, another = withdrawn_cert(&b, false), junk = {0};
    char err[CRYPT_ERR], dir[200];
    forget();
    CHECK(import(&a.cert) && import(&b.cert));
    letter("b@x.ge", &gone[1], now - 5000);
    char *file = record();
    disk_full(true); letter("a@x.ge", &gone[0], now - 5000); disk_full(false); // a waits
    CHECK(write_file(file, "damaged", 7, 0600));
    letter("b@x.ge", &another, now - 4000); // and b, behind it
    can("a@x.ge");
    CHECK(!after_a_start("a@x.ge"), "the one holds up the other");
    for (int i = 0; i < 130; i++) { char name[20]; pgp_pkt_put(&junk, PKT_UID, name, (size_t)snprintf(name, sizeof name, "junk %d", i)); }
    Person c = person("c@x.ge", 4);
    Buf late = withdrawn_cert(&c, false), large = with(&late, &c.main, &junk, false);
    snprintf(dir, sizeof dir, "%s/fosta/keys", home);
    chmod(dir, 0300); // files can be made in there, but it cannot be synced
    CHECK(!pgp_import(large.p, large.n, err) && strstr(err, "could not be written down"), "%s", err);
    char *grows = record(); // it is there, but not for certain. However often that is tried again, it is there once
    struct stat first = {0}, last = {0};
    stat(grows, &first);
    for (int i = 0; i < 5; i++) can("c@x.ge");
    CHECK(!stat(grows, &last) && first.st_size > 32 && first.st_size == last.st_size, "%lld bytes, then %lld", (long long)first.st_size, (long long)last.st_size);
    // Another withdrawal of the same key, and the disk is full: both wait, one of them is in the file already. Each is written once
    Buf more = withdrawn_cert(&c, true), known = {0};
    disk_full(true); letter("c@x.ge", &more, now - 3000); disk_full(false);
    for (int i = 0; i < 3; i++) can("c@x.ge");
    CHECK(pgp_withdrawn_get(c.main.k.id, &known));
    int sigs = 0;
    Rd rd = pgp_rd_of(known.p, known.n);
    for (Pkt k; pgp_pkt_next(&rd, &k); pgp_pkt_free(&k)) sigs += k.tag == PKT_SIG;
    CHECK(sigs == 2 && !stat(grows, &last) && last.st_size == (off_t)known.n + 32, "%d withdrawals, %lld bytes", sigs, (long long)last.st_size);
    buf_free(&more); buf_free(&known);
    free(grows);
    chmod(dir, 0700);
    CHECK(!pgp_import(large.p, large.n, err) && strstr(err, "is not used any more"), "%s", err);
    unlink(file); free(file);
    forget();
    buf_free(&gone[0]); buf_free(&gone[1]); buf_free(&another); buf_free(&junk); buf_free(&late); buf_free(&large); person_free(&a); person_free(&b); person_free(&c);
}
static void written_down(void) { // what lies there tells nobody whose it is, and a disk that fails does not make a key good
    Person p = person("disk@x.ge", 4), q = person("full@x.ge", 4), other = person("fine@x.ge", 4);
    Buf gone = withdrawn_cert(&p, true), late = withdrawn_cert(&q, true), was = {0}, is = {0};
    char err[CRYPT_ERR], hex[72];
    forget();
    CHECK(import(&gone) && !can("disk@x.ge"));
    char *file = record();
    pgp_hex_of(p.main.k.fpr, p.main.k.fpr_n, hex, sizeof hex);
    CHECK(*file && !strstr(file, hex) && read_file(file, &was) && was.n > 100, "%s", file);
    CHECK(!memmem(was.p, was.n, p.main.k.fpr, 20) && !memmem(was.p, was.n, p.sub.pub.p + 6, 32) && !memmem(was.p, was.n, p.main.k.id, 8));
    // Damaged: nobody knows any more what of this key was withdrawn, so nothing of it is used. And nothing is written over it
    forget();
    was.p[20] ^= 1;
    CHECK(write_file(file, was.p, was.n, 0600));
    CHECK(import(&p.cert) && !can("disk@x.ge") && signed_at(&p.main, now - DAY / 2) != SIG_GOOD);
    pgp_import(gone.p, gone.n, err);
    CHECK(read_file(file, &is) && is.n == was.n && !memcmp(is.p, was.p, is.n));
    was.p[20] ^= 1;
    CHECK(write_file(file, was.p, was.n, 0600));
    // The folder cannot be written: it holds all the same, and when there is room again it is written
    forget();
    CHECK(import(&q.cert) && can("full@x.ge"));
    folder(false);
    letter("full@x.ge", &late, now - 5000);
    CHECK(!can("full@x.ge"));
    CHECK(import(&other.cert) && !can("fine@x.ge")); // of no key can be told now
    folder(true);
    const unsigned before = pgp_withdrawn_news();
    CHECK(import(&other.cert));
    Buf b = {0};
    CHECK(can("fine@x.ge")); // whoever is asked about next: then it is written
    free(file);
    file = record();
    CHECK(!can("full@x.ge") && pgp_withdrawn_news() == before);
    CHECK(pgp_withdrawn_get(q.main.k.id, &b) && b.n > 100);
    is.n = 0;
    CHECK(read_file(file, &is) && is.n == b.n + 32, "%zu, and %zu known", is.n, b.n);
    free(file);
    forget();
    buf_free(&gone); buf_free(&late); buf_free(&was); buf_free(&is); buf_free(&b); person_free(&p); person_free(&q); person_free(&other);
}

// ── By chance ───────────────────────────────────────────────────
// The slow judge. It keeps every signature that was ever shown, with what it stood behind, and goes through all of them for each question.
// It takes nothing from src/pim but the hash and the numbers of Ed25519
typedef struct { Buf main, on, sig; int tag; } Shown; // main empty: the signature came alone
static Vec(Shown) shown;
static Buf own(const u8 *p, size_t n) { Buf b = {0}; buf_add(&b, p ? (const void *)p : "", n); return b; }
static void show(const u8 *p, size_t n) {
    const u8 *end = p + n;
    Buf main = {0}, on = {0};
    int on_tag = 0;
    while (p < end) {
        const int tag = *p++ & 63;
        size_t k = *p++;
        if (k >= 192 && k < 224) k = ((k - 192) << 8) + *p++ + 192;
        else if (k == 255) { k = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3]; p += 4; }
        if (tag == 2) vec_push(&shown, ((Shown){own((u8 *)main.p, main.n), own((u8 *)on.p, on.n), own(p, k), on_tag}));
        else {
            on.n = 0;
            buf_add(&on, p, k);
            on_tag = tag;
            if (tag == 6) main.n = 0, buf_add(&main, p, k);
        }
        p += k;
    }
    buf_free(&main); buf_free(&on);
}
static void put_key(Hash *h, const Buf *k) {
    const u8 v4[3] = {0x99, (u8)(k->n >> 8), (u8)k->n}, v6[5] = {0x9B, 0, 0, (u8)(k->n >> 8), (u8)k->n};
    if (*k->p == 4) hash_add(h, v4, 3); else hash_add(h, v6, 5);
    hash_add(h, k->p, k->n);
}
static bool really(const Buf *sig, const Pair *by, const Buf *sub, const char *name) { // whether by has signed it, over his key, that key and that name
    const u8 *p = (const u8 *)sig->p;
    const bool six = *p == 6;
    const size_t head = six ? 8 + ((size_t)p[6] << 8 | p[7]) : 6 + ((size_t)p[4] << 8 | p[5]);
    const u8 tail[6] = {*p, 0xFF, 0, 0, (u8)(head >> 8), (u8)head}, len[5] = {0xB4, 0, 0, 0, (u8)(name ? strlen(name) : 0)};
    u8 sum[32];
    Hash h;
    if (*p != by->k.ver) return false;
    hash_init(&h, 256);
    if (six) hash_add(&h, p + sig->n - 64 - 16, 16);
    put_key(&h, &by->pub);
    if (sub) put_key(&h, sub);
    if (name) hash_add(&h, len, 5), hash_add(&h, name, strlen(name));
    hash_add(&h, p, head);
    hash_add(&h, tail, 6);
    hash_end(&h, sum);
    return ed25519_verify(p + sig->n - 64, sum, 32, by->k.point.p);
}
static bool same_buf(const Buf *a, const Buf *b) { return a->n == b->n && !memcmp(a->p, b->p, a->n); }
static bool gone(const Pair *main, const Pair *sub, const char *name) { // sub, name: that of it; neither: the key itself
    for (int i = 0; i < shown.n; i++) {
        const Shown *x = &shown.v[i];
        if ((u8)x->sig.p[1] != (sub ? 0x28 : name ? 0x30 : 0x20) || (x->main.n ? !same_buf(&x->main, &main->pub) : sub || name)) continue;
        if (sub && (x->tag != PKT_PUBSUB || !same_buf(&x->on, &sub->pub))) continue;
        if (name && (x->tag != PKT_UID || x->on.n != strlen(name) || memcmp(x->on.p, name, x->on.n))) continue;
        if (really(&x->sig, main, sub ? &sub->pub : NULL, name)) return true;
    }
    return false;
}

static u64 dice_at;
static int dice(int n) { dice_at = dice_at * 6364136223846793005u + 1442695040888963407u; return (int)((dice_at >> 33) % (u64)n); }
static bool one_in(int n) { return !dice(n); }
enum { PEOPLE = 3, SUBS = 2 };
typedef struct {
    Pair main, sub[SUBS];
    char name[80], who[40];
    Buf direct, named, bound[SUBS], gone, sub_gone[SUBS], name_gone; // every signature that there will be
    bool in_ring, has_direct, has_name, has_sub[SUBS]; // what the ring must have got
} One;
static One one_new(int world, int i) {
    One o = {0};
    const int ver = one_in(2) ? 4 : 6;
    Buf flags = for_letters(), main_flags = {0}, why[3] = {0};
    snprintf(o.who, sizeof o.who, "w%dp%d@x.ge", world, i);
    whose(o.who, o.name);
    for (int k = 0; k < 3; k++) if (one_in(2)) pgp_subpacket(&why[k], 29, (u8[]){(u8)(one_in(2) ? 3 : 2)}, 1); // retired, or stolen, or no word of it
    pgp_subpacket(&main_flags, 27, &(u8){CAN_CERTIFY | CAN_SIGN}, 1);
    o.main = pair_of(ver, ALG_ED25519, 0, 0, 0);
    o.direct = sig_of(&o.main, 0x1F, &o.main, NULL, now - 300 * DAY, &main_flags);
    o.named = sig_of(&o.main, 0x13, &o.main, NULL, now - 300 * DAY, &main_flags);
    o.name_gone = sig_of(&o.main, 0x30, &o.main, NULL, now - DAY, NULL);
    o.gone = sig_of(&o.main, 0x20, &o.main, NULL, now - DAY, &why[2]);
    for (int k = 0; k < SUBS; k++) {
        o.sub[k] = pair_of(ver, ALG_X25519, 0, 0, 0);
        o.bound[k] = sig_of(&o.main, 0x18, &o.main, &o.sub[k], now - 200 * DAY, &flags);
        o.sub_gone[k] = sig_of(&o.main, 0x28, &o.main, &o.sub[k], now - DAY, &why[k]);
    }
    buf_free(&flags); buf_free(&main_flags);
    for (int k = 0; k < 3; k++) buf_free(&why[k]);
    return o;
}
static void one_free(One *o) {
    buf_free(&o->main.pub); buf_free(&o->direct); buf_free(&o->named); buf_free(&o->gone); buf_free(&o->name_gone);
    for (int k = 0; k < SUBS; k++) { buf_free(&o->sub[k].pub); buf_free(&o->bound[k]); buf_free(&o->sub_gone[k]); }
}
static void put_sig(Buf *out, const Buf *s) { pgp_pkt_put(out, PKT_SIG, s->p, s->n); }
static void put_forged(Buf *out, const Buf *s) { Buf t = own((u8 *)s->p, s->n); t.p[t.n - 1 - (size_t)dice(60)] ^= 4; put_sig(out, &t); buf_free(&t); }
static void put_two(Buf *out, const Buf *good, bool with_good, const Buf *bad_news, bool with_news) { // in either order, and a forged one now and then
    const bool turned = one_in(2);
    if (one_in(9)) put_forged(out, bad_news);
    if (with_good && !turned) put_sig(out, good);
    if (with_news) put_sig(out, bad_news);
    if (with_good && turned) put_sig(out, good);
}
typedef struct { bool direct, name, sub[SUBS], refused; } Got;
// Parts repeated and in any order, each with some of its signatures
static Buf random_cert(const One *o, int news, Got *got, char *said) {
    Buf c = {0};
    const bool d = !one_in(4);
    *got = (Got){.direct = d};
    add_key(&c, PKT_PUBKEY, &o->main);
    const bool all_gone = one_in(news * 2);
    put_two(&c, &o->direct, d, &o->gone, all_gone);
    said += sprintf(said, " key%s%s", d ? "+" : "", all_gone ? "-" : "");
    for (int n = 2 + dice(7); n-- > 0;) {
        const int k = dice(SUBS + 1);
        const bool good = !one_in(3), bad_news = one_in(k ? news : news * 2);
        if (!k) { pgp_pkt_put(&c, PKT_UID, o->name, strlen(o->name)); put_two(&c, &o->named, good, &o->name_gone, bad_news); got->name |= good; }
        else { add_key(&c, PKT_PUBSUB, &o->sub[k - 1]); put_two(&c, &o->bound[k - 1], good, &o->sub_gone[k - 1], bad_news); got->sub[k - 1] |= good; }
        said += sprintf(said, " %s%s%s", k ? k == 1 ? "a" : "b" : "name", good ? "+" : "", bad_news ? "-" : "");
        if (one_in(news * 9)) put_sig(&c, &o->gone), said += sprintf(said, " (key-)"); // not where it belongs, but it says all by itself
        if (one_in(12) && !got->refused) {
            got->refused = true;
            if (one_in(2)) pgp_pkt_put(&c, 22, "?", 1);
            else for (int i = 0; i < 130; i++) { char junk[20]; pgp_pkt_put(&c, PKT_UID, junk, (size_t)snprintf(junk, sizeof junk, "junk %d", i)); }
            said += sprintf(said, " REFUSED");
        }
    }
    return c;
}
static bool self_signed(const One *o, bool direct, bool name) { return o->main.k.ver == 6 ? direct : direct || name; }
static void taken(One *o, const Got *g) { // what the ring must have now
    if (g->refused || !(o->in_ring || self_signed(o, g->direct, g->name) || gone(&o->main, NULL, NULL))) return;
    o->in_ring = true;
    o->has_direct |= g->direct;
    o->has_name |= g->name;
    for (int k = 0; k < SUBS; k++) o->has_sub[k] |= g->sub[k];
}
static int used, not_used;
static void compare(const One *o, const char *story) {
    u8 id[8];
    const bool dead = gone(&o->main, NULL, NULL), name_dead = gone(&o->main, NULL, o->name);
    bool must = o->in_ring && o->has_name && self_signed(o, o->has_direct, o->has_name) && !dead && !name_dead, any = false, legal = false;
    for (int k = 0; k < SUBS; k++) any |= o->has_sub[k] && !gone(&o->main, &o->sub[k], NULL);
    must &= any;
    const bool is = sealed_to(o->who, id);
    for (int k = 0; is && k < SUBS; k++) legal |= !memcmp(id, o->sub[k].k.id, 8) && !dead && !gone(&o->main, &o->sub[k], NULL);
    CHECK(!is || legal, "%s: sealed for a key that was withdrawn:\n%s", o->who, story);
    CHECK(is || !must, "%s: a good key is not used:\n%s", o->who, story);
    can(o->who);
    writer = o->who;
    const SigState sig = signed_at(&o->main, now - DAY / 2); // after the withdrawal, if there is one
    writer = "tea@x.ge";
    CHECK(sig != SIG_GOOD || !dead, "%s: believed, and withdrawn:\n%s", o->who, story);
    CHECK(sig == SIG_GOOD || !must, "%s: not believed (%d):\n%s", o->who, sig, story);
    if (is) used++; else not_used++;
}
static void one_world(int world) {
    One all[PEOPLE];
    static char story[100000];
    char *at = story;
    const int news = 6 + dice(30); // how rare a withdrawal is
    forget();
    pgp_autocrypt_forget(NULL);
    for (int i = 0; i < PEOPLE; i++) all[i] = one_new(world, i);
    for (int step = 0; step < 14; step++) {
        const int who = dice(PEOPLE), how = dice(10);
        One *o = &all[who];
        Got g[3];
        char err[CRYPT_ERR];
        at += sprintf(at, "  p%d (%d) ", who, o->main.k.ver);
        if (how < 5) { // a file with one to three keys
            Buf file = {0};
            One *whom[3];
            int n = 1 + dice(3);
            at += sprintf(at, "import");
            for (int i = 0; i < n; i++) {
                whom[i] = i ? &all[dice(PEOPLE)] : o;
                Buf c = random_cert(whom[i], news, &g[i], at);
                at += strlen(at);
                at += sprintf(at, " /%d", (int)(whom[i] - all));
                show((u8 *)c.p, c.n);
                buf_add(&file, c.p, c.n);
                buf_free(&c);
            }
            pgp_import(file.p, file.n, err);
            for (int i = 0; i < n; i++) taken(whom[i], &g[i]);
            buf_free(&file);
        } else if (how < 8) { // in his letter, or in that of somebody else; of today, or an old one
            at += sprintf(at, how == 7 ? "passed on" : "letter");
            Buf c = random_cert(o, news, &g[0], at);
            at += strlen(at);
            show((u8 *)c.p, c.n);
            if (how == 7) passed_on(o->who, &c, now - 1000 * dice(20)); else letter(o->who, &c, now - 1000 * dice(20));
            agree(o->who);
            buf_free(&c);
        } else if (how == 8 && one_in(3)) { // his withdrawal alone
            Buf s = {0};
            at += sprintf(at, "alone");
            if (one_in(3)) put_forged(&s, &o->gone); else put_sig(&s, &o->gone);
            show((u8 *)s.p, s.n);
            lone(&s);
            buf_free(&s);
        } else {
            char hex[72];
            at += sprintf(at, "deleted");
            pgp_hex_of(o->main.k.fpr, o->main.k.fpr_n, hex, sizeof hex);
            pgp_delete(hex);
            o->in_ring = o->has_direct = o->has_name = o->has_sub[0] = o->has_sub[1] = false;
        }
        at += sprintf(at, "\n");
        for (int i = 0; i < PEOPLE; i++) compare(&all[i], story);
        if (bad > 20) return;
    }
    for (int i = 0; i < PEOPLE; i++) one_free(&all[i]);
    for (int i = 0; i < shown.n; i++) { buf_free(&shown.v[i].main); buf_free(&shown.v[i].on); buf_free(&shown.v[i].sig); }
    vec_free(&shown);
}
static void by_chance(void) {
    const char *seed = getenv("SEED"), *worlds = getenv("WORLDS");
    const int n = worlds ? atoi(worlds) : 30;
    for (int i = 0; i < n && bad <= 20; i++) { dice_at = (seed ? strtoull(seed, NULL, 10) : 1) * 1000003 + (u64)i; dice(2); one_world(i); }
    printf("%d worlds: %d times a key was used, %d times not\n", n, used, not_used);
    CHECK(bad || (used > n * 4 && not_used > n * 4)); // or it would have shown nothing
}

int main(int argc, char **argv) {
    if (argc == 3 && str_eq(argv[1], "--can")) { u8 id[8]; return !sealed_to(argv[2], id); }
    if (readlink("/proc/self/exe", self, sizeof self - 1) < 0) return 2;
    begin_home();
    if (!getenv("WORLDS")) { every_way(); standing_twice(); only_name(); refused(); rival_signers(); told(); new_start(); while_sealing(); one_by_one(); written_down(); }
    by_chance();
    return end_home("pgp_withdrawn");
}
