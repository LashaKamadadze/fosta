// The machine's security chip (TPM 2.0), spoken to directly: one question,
// whose answer no other machine can give.
//
// The chip holds a seed that never leaves it. From the seed and a fixed
// template it derives the same HMAC key every time; we have it sign a label
// and use the result as key material. Nothing is stored in the chip.
#include "sys/tpm.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

const char *secret_tpm_path = "/dev/tpmrm0"; // through the kernel's resource manager, so others are not disturbed

enum { PLAIN = 0x8001, WITH_AUTH = 0x8002, CREATE_PRIMARY = 0x131, HMAC_CMD = 0x155, FLUSH = 0x165 };

static void be16(Buf *b, u32 v) { buf_add(b, (u8[]){(u8)(v >> 8), (u8)v}, 2); }
static void be32(Buf *b, u32 v) { be16(b, v >> 16); be16(b, v & 0xFFFF); }
static u32 get32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static int open_chip(void) {
    struct stat st;
    if (!secret_tpm_path || stat(secret_tpm_path, &st)) return -1;
    if (!S_ISSOCK(st.st_mode)) return S_ISCHR(st.st_mode) ? open(secret_tpm_path, O_RDWR | O_CLOEXEC) : -1;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    int fd = strlen(secret_tpm_path) < sizeof a.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (fd < 0) return -1;
    strcpy(a.sun_path, secret_tpm_path);
    if (!connect(fd, (struct sockaddr *)&a, sizeof a)) return fd;
    close(fd);
    return -1;
}
// Sends one command; the answer's length, 0 on failure. The chip may ask to be asked again
static size_t ask(int fd, u32 tag, u32 code, const Buf *body, u8 *out, size_t cap) {
    Buf c = {0};
    size_t got = 0;
    be16(&c, tag);
    be32(&c, (u32)(10 + body->n));
    be32(&c, code);
    buf_add(&c, body->p, body->n);
    for (int tries = 0; tries < 20; tries++) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        ssize_t n = write(fd, c.p, c.n) == (ssize_t)c.n && poll(&p, 1, 10000) > 0 ? read(fd, out, cap) : -1;
        if (n < 10 || get32(out + 2) != (u32)n) break;
        u32 rc = get32(out + 6);
        if (rc == 0x922 || rc == 0x908 || rc == 0x90A) { usleep(20000); continue; } // retry, yielded, testing
        if (!rc) got = (size_t)n;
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
static bool make_key(int fd, const u8 label[32], u32 *key) {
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
    bool ok = ask(fd, WITH_AUTH, CREATE_PRIMARY, &b, r, sizeof r) >= 14;
    if (ok) *key = get32(r + 10);
    buf_free(&b);
    return ok;
}
TpmAnswer tpm_derive(const u8 label[32], u8 out[32]) {
    int fd = open_chip();
    if (fd < 0) return TPM_NONE;
    u32 key;
    bool ok = make_key(fd, label, &key);
    if (ok) {
        Buf b = {0};
        u8 r[256];
        be32(&b, key);
        no_password(&b);
        be16(&b, 32); buf_add(&b, label, 32);
        be16(&b, 0xB);
        size_t n = ask(fd, WITH_AUTH, HMAC_CMD, &b, r, sizeof r);
        ok = n >= 48 && r[14] == 0 && r[15] == 32;
        if (ok) memcpy(out, r + 16, 32);
        explicit_bzero(r, sizeof r);
        buf_drop(&b, b.n);
        be32(&b, key);
        ask(fd, PLAIN, FLUSH, &b, r, sizeof r);
        buf_free(&b);
    }
    close(fd);
    return ok ? TPM_OK : TPM_SILENT;
}
