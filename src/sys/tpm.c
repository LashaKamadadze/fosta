// The machine's security chip (TPM 2.0), spoken to directly: one question,
// whose answer no other machine can give.
//
// The chip holds a seed that never leaves it. From the seed and a fixed
// template it derives the same HMAC key every time; we have it sign a label
// and use the result as key material. Nothing is stored in the chip.
#include "sys/tpm.h"
#include "crypto/crypto.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

const char *secret_tpm_path = "/dev/tpmrm0"; // through the kernel's resource manager, so others are not disturbed

enum { PLAIN = 0x8001, WITH_AUTH = 0x8002, CREATE_PRIMARY = 0x131, HMAC_CMD = 0x155, FLUSH = 0x165 };

static void be16(Buf *b, u32 v) { buf_add(b, (u8[]){(u8)(v >> 8), (u8)v}, 2); }
static void be32(Buf *b, u32 v) { be16(b, v >> 16); be16(b, v & 0xFFFF); }
static u32 get32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

double tpm_patience = 15; // seconds, for everything that one key takes, from the first call on: whoever else wants a password waits meanwhile
static bool ready(int fd, short events, double until) {
    struct pollfd p = {.fd = fd, .events = events};
    int r;
    do r = poll(&p, 1, (int)ceil(CLAMP(until - now_s(), 0, 1e6) * 1000)); while (r < 0 && errno == EINTR);
    return r > 0;
}
// *busy: it is there, but nobody has let us in in time
static int open_chip(double until, bool *busy) {
    struct stat st;
    if (!secret_tpm_path || stat(secret_tpm_path, &st)) return -1;
    if (!S_ISSOCK(st.st_mode)) return S_ISCHR(st.st_mode) ? open(secret_tpm_path, O_RDWR | O_CLOEXEC) : -1;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    int fd = strlen(secret_tpm_path) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0) : -1;
    if (fd < 0) return -1;
    strcpy(a.sun_path, secret_tpm_path);
    bool in;
    while (!(in = !connect(fd, (struct sockaddr *)&a, sizeof a)) && errno == EAGAIN && now_s() < until) usleep((useconds_t)(CLAMP(until - now_s(), 0, .005) * 1e6)); // a full queue
    if (in) return fd;
    *busy = errno == EAGAIN;
    close(fd);
    return -1;
}
// Sends one command; the answer's length, 0 on failure. The chip may ask to be asked again
static size_t ask(int fd, u32 tag, u32 code, const Buf *body, u8 *out, size_t cap, double until) {
    Buf c = {0};
    size_t got = 0;
    be16(&c, tag);
    be32(&c, (u32)(10 + body->n));
    be32(&c, code);
    buf_add(&c, body->p, body->n);
    for (int tries = 0; tries < 20 && now_s() < until; tries++) {
        size_t n = 0, all = 10, sent = 0; // the kernel gives an answer whole, a socket perhaps in pieces: what stayed there would be taken for the next one
        ssize_t r = 1;
        while (r > 0 && sent < c.n) if ((r = ready(fd, POLLOUT, until) ? write(fd, c.p + sent, c.n - sent) : -1) > 0) sent += (size_t)r;
        while (r > 0 && n < all) {
            if ((r = ready(fd, POLLIN, until) ? read(fd, out + n, cap - n) : -1) > 0) n += (size_t)r;
            if (n >= 10 && (all = get32(out + 2)) > cap) break; // that is no length: nobody waits for the rest
            if (now_s() >= until) break; // also when every byte comes in time
        }
        if (n < 10 || get32(out + 2) != n) break;
        u32 rc = get32(out + 6);
        if (rc == 0x922 || rc == 0x908 || rc == 0x90A) { usleep((useconds_t)(CLAMP(until - now_s(), 0, .02) * 1e6)); continue; } // retry, yielded, testing
        if (!rc) got = n;
        else log_msg("tpm: error %x", rc);
        break;
    }
    buf_free(&c);
    return got;
}
static void no_password(Buf *b) {
    be32(b, 9);
    be32(b, 0x40000009); // the empty password
    be16(b, 0);
    buf_ch(b, 0);
    be16(b, 0);
}
static bool make_key(int fd, const u8 label[32], u32 *key, double until) {
    Buf b = {0};
    u8 r[2048];
    be32(&b, 0x40000001); // under the owner's seed
    no_password(&b);
    be16(&b, 4); be16(&b, 0); be16(&b, 0); // no password on the key, no data of ours
    be16(&b, 16 + 32);
    be16(&b, 8); be16(&b, 0xB); // a keyed hash, named by SHA-256
    be32(&b, 0x00040472); // bound to this chip, made by it, signs, no lockout
    be16(&b, 0);
    be16(&b, 5); be16(&b, 0xB); // HMAC with SHA-256
    be16(&b, 32); buf_add(&b, label, 32);
    be16(&b, 0); be32(&b, 0);
    bool ok = ask(fd, WITH_AUTH, CREATE_PRIMARY, &b, r, sizeof r, until) >= 14;
    if (ok) *key = get32(r + 10);
    buf_free(&b);
    return ok;
}
CLEAN(TpmAnswer, tpm_talk, BELOW_16K, (const u8 label[32], u8 out[32], double until), (label, out, until)) {
    bool busy = false;
    int fd = open_chip(until, &busy);
    if (fd < 0) return busy ? TPM_SILENT : TPM_NONE;
    u32 key;
    bool ok = make_key(fd, label, &key, until);
    if (ok) {
        Buf b = {0};
        u8 r[256];
        be32(&b, key);
        no_password(&b);
        be16(&b, 32); buf_add(&b, label, 32);
        be16(&b, 0xB);
        size_t n = ask(fd, WITH_AUTH, HMAC_CMD, &b, r, sizeof r, until);
        ok = n >= 48 && r[14] == 0 && r[15] == 32;
        if (ok) memcpy(out, r + 16, 32);
        explicit_bzero(r, sizeof r);
        buf_drop(&b, b.n);
        be32(&b, key);
        ask(fd, PLAIN, FLUSH, &b, r, sizeof r, until);
        explicit_bzero(r, sizeof r); // whatever came
        regs_wipe();
        buf_free(&b);
    }
    close(fd);
    return ok ? TPM_OK : TPM_SILENT;
}

// While the chip works on a command the kernel holds a lock for the device, and nobody comes back from write, poll or close before it is done, whatever they were
// told about waiting (tpm-dev-common.c); that may take minutes, and a command cannot be called back. So a thread has the conversation, one at a time, and nobody waits
// for the thread longer than our patience: it ends by itself, and what it is told then nobody hears
typedef struct { atomic_int refs; atomic_bool done; u8 label[32], out[32]; double until; TpmAnswer says; } Talk;
static atomic_bool talking;
static void talk_drop(Talk *t) {
    if (atomic_fetch_sub(&t->refs, 1) > 1) return;
    wipe(t, sizeof *t);
    free(t);
}
static void *talks(void *user) {
    Talk *t = user;
    t->says = tpm_talk(t->label, t->out, t->until);
    atomic_store(&talking, false);
    atomic_store(&t->done, true);
    talk_drop(t);
    return NULL;
}
static bool wait_until(double until) { // false: it is over
    const double left = until - now_s();
    if (left > 0) usleep((useconds_t)(MIN(left, .001) * 1e6));
    return left > 0;
}
CLEAN(TpmAnswer, tpm_derive, BELOW_16K, (const u8 label[32], u8 out[32]), (label, out)) {
    struct stat st;
    if (!secret_tpm_path || stat(secret_tpm_path, &st)) return TPM_NONE; // most often, and without a thread
    const double until = now_s() + tpm_patience;
    while (atomic_exchange(&talking, true)) if (!wait_until(until)) return TPM_SILENT; // the last one has not come to its end
    Talk *t = xcalloc(1, sizeof *t);
    atomic_init(&t->refs, 2);
    memcpy(t->label, label, 32);
    t->until = until;
    pthread_t th;
    if (pthread_create(&th, NULL, talks, t)) { atomic_store(&talking, false); free(t); return TPM_SILENT; }
    pthread_detach(th);
    while (!atomic_load(&t->done) && wait_until(until)) {}
    TpmAnswer says = atomic_load(&t->done) ? t->says : TPM_SILENT;
    if (says == TPM_OK) memcpy(out, t->out, 32);
    talk_drop(t);
    return says;
}
