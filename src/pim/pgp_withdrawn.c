// What was ever heard of withdrawn keys: one file for each key, keys/withdrawn/HASH. It outlives the certificate, which can be deleted, and it is
// there for keys that are nowhere else but in letters. pgp_cert_read adds to it and asks it; nobody else reads a certificate.
// With whom the person has to do is nobody's business (669): the name of the file is a hash of the key's id, and its content is sealed with that id.
// Whoever finds the folder can only ask about a key that he knows already.
#include "pim/pgp_int.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>

typedef struct { u8 id[8]; const void *dirs; Buf said; } Unwritten; // the disk would not take it: it holds as long as the program runs
static Vec(Unwritten) unwritten;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // of that and of the files. Nothing else is locked under it
static atomic_uint news;
static atomic_bool waits, own; // there is something unwritten, and of the person, not of the demo

static void of_id(const char *what, const u8 id[8], u8 out[32]) {
    Hash h;
    hash_init(&h, 256);
    hash_add(&h, what, strlen(what));
    hash_add(&h, id, 8);
    hash_end(&h, out);
}
static bool path_of(const u8 id[8], char *out, size_t max) {
    u8 h[32];
    char hex[33];
    of_id("fosta withdrawn name", id, h);
    pgp_hex_of(h, 16, hex, sizeof hex);
    return snprintf(out, max, "%s/keys/withdrawn/%s", dir_data(), hex) < (int)max;
}
static bool file_read(const char *path, const u8 id[8], Buf *out) { // false: it is there and cannot be made out
    struct stat st;
    Buf b = {0};
    u8 key[32];
    Aes a;
    if (lstat(path, &st)) return errno == ENOENT; // only that says that nothing was ever written down
    bool ok = read_file(path, &b) && b.n >= 16 + 16;
    if (ok) {
        const size_t n = b.n - 32, at = out->n;
        u8 *plain = xmalloc(n + 1);
        of_id("fosta withdrawn key", id, key);
        aes_init(&a, key, 256);
        ok = pgp_aead_open(AEAD_OCB, &a, (u8 *)b.p, "", 0, (u8 *)b.p + 16, n, (u8 *)b.p + 16 + n, plain);
        if (ok) buf_add(out, plain, n); else out->n = at;
        free(plain);
    }
    buf_free(&b);
    return ok;
}
static bool file_write(const char *path, const u8 id[8], const Buf *said) {
    char dir[4096];
    u8 key[32], nonce[16], tag[16];
    Buf b = {0};
    Aes a;
    snprintf(dir, sizeof dir, "%s/keys/withdrawn", dir_data());
    if (!make_dirs(dir)) return false;
    random_bytes(nonce, sizeof nonce);
    of_id("fosta withdrawn key", id, key);
    aes_init(&a, key, 256);
    u8 *t = xmalloc(said->n + 1);
    pgp_aead_seal(AEAD_OCB, &a, nonce, "", 0, (const u8 *)said->p, said->n, t, tag);
    buf_add(&b, nonce, 16);
    buf_add(&b, t, said->n);
    buf_add(&b, tag, 16);
    bool ok = write_file(path, b.p, b.n, 0600);
    for (int i = 0; ok && i < 3; i++) ok = sync_path(dir), *strrchr(dir, '/') = 0; // also the names have to be there after a power cut: of the file, and of the folders, when they are new
    free(t);
    buf_free(&b);
    return ok;
}
static Unwritten *held_for(const u8 id[8]) {
    for (int i = 0; i < unwritten.n; i++) if (!memcmp(unwritten.v[i].id, id, 8) && unwritten.v[i].dirs == dirs_here()) return &unwritten.v[i];
    return NULL;
}
static void count(void) {
    bool mine = false;
    for (int i = 0; i < unwritten.n; i++) mine |= !unwritten.v[i].dirs;
    atomic_store(&own, mine);
    atomic_store(&waits, unwritten.n > 0);
}
static void hold(const u8 id[8], const Buf *packets) {
    Unwritten *u = held_for(id);
    if (!u) { vec_push(&unwritten, ((Unwritten){.dirs = dirs_here()})); u = &unwritten.v[unwritten.n - 1]; memcpy(u->id, id, 8); }
    buf_add(&u->said, packets->p, packets->n);
    count();
}
// What is not there yet, one by one: each has its own part of the key before it (pgp_key.c)
static bool join(Buf *to, const Buf *more) { // true: there was something
    Rd in = pgp_rd_of(more->p, more->n);
    const size_t was = to->n;
    Pkt k;
    for (const u8 *from = in.p; pgp_pkt_next(&in, &k); pgp_pkt_free(&k)) {
        if (k.tag != PKT_SIG) continue;
        const size_t n = (size_t)(in.p - from);
        if (!to->n || !memmem(to->p, to->n, from, n)) buf_add(to, from, n);
        from = in.p;
    }
    return to->n > was;
}
static bool write_all(const char *path, const u8 id[8], const Buf *all) { // what could not be written before goes along
    if (!file_write(path, id, all)) return false;
    Unwritten *u = held_for(id);
    if (u) { buf_free(&u->said); vec_del(&unwritten, (int)(u - unwritten.v)); }
    count();
    return true;
}
static bool all_of(const char *path, const u8 id[8], Buf *out) {
    const bool ok = file_read(path, id, out);
    const Unwritten *u = held_for(id);
    if (u) join(out, &u->said); // some of it may be in the file, and only not be certain
    return ok;
}
static void try_again(void) { // what could not be written, of any key: there may be room again
    for (int i = unwritten.n; i-- > 0;) {
        if (unwritten.v[i].dirs != dirs_here()) continue;
        u8 id[8];
        char path[4096];
        Buf all = {0};
        memcpy(id, unwritten.v[i].id, 8);
        if (path_of(id, path, sizeof path) && all_of(path, id, &all)) write_all(path, id, &all); // one that cannot be written does not hold up the others
        buf_free(&all);
    }
}
bool pgp_withdrawn_sure(const u8 id[8]) {
    char path[4096];
    Buf all = {0};
    if (!path_of(id, path, sizeof path)) return false;
    pthread_mutex_lock(&lock);
    try_again();
    const bool ok = file_read(path, id, &all) && all.n && !held_for(id);
    pthread_mutex_unlock(&lock);
    buf_free(&all);
    return ok;
}
bool pgp_withdrawn_wait(unsigned since) {
    pthread_mutex_lock(&lock);
    if (since == atomic_load(&news)) return true;
    pthread_mutex_unlock(&lock);
    return false;
}
void pgp_withdrawn_go_on(void) { pthread_mutex_unlock(&lock); }
bool pgp_withdrawn_unwritten(void) { return atomic_load(&own) && !dirs_here(); }
unsigned pgp_withdrawn_news(void) {
    if (atomic_load(&waits)) { pthread_mutex_lock(&lock); try_again(); pthread_mutex_unlock(&lock); }
    return atomic_load(&news);
}
bool pgp_withdrawn_get(const u8 id[8], Buf *out) {
    char path[4096];
    if (!path_of(id, path, sizeof path)) return false;
    pthread_mutex_lock(&lock);
    const bool ok = all_of(path, id, out);
    pthread_mutex_unlock(&lock);
    return ok;
}
bool pgp_withdrawn_add(const u8 id[8], const Buf *packets) {
    char path[4096];
    Buf all = {0};
    if (!packets->n) return true;
    if (!path_of(id, path, sizeof path)) return false;
    pthread_mutex_lock(&lock);
    bool ok = all_of(path, id, &all);
    const bool known = !join(&all, packets);
    if (!known || held_for(id)) ok = ok && write_all(path, id, &all); // a file that cannot be made out is never written over
    if (!known) { if (!ok) hold(id, packets); atomic_fetch_add(&news, 1); }
    pthread_mutex_unlock(&lock);
    buf_free(&all);
    return ok;
}
