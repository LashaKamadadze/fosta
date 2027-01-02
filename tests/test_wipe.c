// uses: base/base.c base/loop.c crypto/*.c draw/image.c draw/inflate.c sys/wire.c sys/conn.c sys/bus.c sys/notify.c sys/tray.c sys/dh.c sys/uri.c sys/nodump.c sys/portal.c sys/instance.c sys/events.c sys/keyring.c sys/a11y.c sys/self.c sys/box.c sys/box_lock.c sys/tpm.c
// Nothing of a key, a passphrase or a shared secret stays on the stack or in memory that was given back (tests/crypto/left.h)
#include "crypto/crypto.h"
#include "crypto/left.h"
#include "steady.h"
#include "sys/tpm.h"
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>

// The file with the passwords, whole: its key is asked for alone. An id of 33 bytes, as most machines have it, wherever this runs
static bool some_id(const char *path, Buf *to) { if (!str_eq(path, "/etc/machine-id")) return read_file(path, to); buf_add(to, "0123456789abcdef0123456789abcdef\n", 33); return true; }
#define read_file some_id
#include "../src/sys/secret.c"
#undef read_file

static u8 key[32], key16[16], nonce[16], msg[3000], tag[16], point[97], scalar[48], pub[32], big[256];
static Buf out;
static u8 res[4096], nonce32[32];
static Aes aes;
static bool ok;

// The security chip, played by a thread: one question for a key, one for its answer, one to forget it
static u8 chip_says[32];
static _Atomic bool chip_short; // its answer is not one we can use
enum { WHOLE, IN_TWO, LATE, SLOW, AGAIN };
static _Atomic int chip_how; // the answer comes in two parts; it says that it is half as long, and the rest comes with the next one; byte by byte; "ask me again", every time
static void *chip(void *listener) {
    for (int c; (c = accept((int)(intptr_t)listener, NULL, NULL)) >= 0; close(c)) {
        u8 q[1000], a[48] = {0x80, 1};
        while (read(c, q, sizeof q) >= 10) {
            const int n = q[8] == 1 && q[9] == 0x31 ? 14 : q[8] == 1 && q[9] == 0x55 ? 48 : 10;
            memset(a + 2, 0, sizeof a - 2);
            a[5] = (u8)n;
            if (n == 48) a[15] = chip_short ? 31 : 32, memcpy(a + 16, chip_says, 32);
            if (n == 48 && chip_how == LATE) a[5] = 24;
            if (chip_how == AGAIN) { u8 no[10] = {0x80, 1, 0, 0, 0, 10, 0, 0, 9, 0x22}; if (write(c, no, 10) != 10) break; continue; }
            if (n == 48 && chip_how == SLOW) {
                int k = 0;
                while (k < 48 && send(c, a + k, 1, MSG_NOSIGNAL) == 1) k++, usleep(100000);
                if (k < 48) break;
                continue;
            }
            if (n == 48 && chip_how != WHOLE) {
                if (write(c, a, 24) != 24) break;
                if (chip_how == LATE && read(c, q, sizeof q) < 10) break;
                if (chip_how == IN_TWO) usleep(50000);
                if (write(c, a + 24, 24) != 24) break;
                continue;
            }
            if (write(c, a, (size_t)n) != n) break;
        }
        explicit_bzero(a, sizeof a);
    }
    return NULL;
}
static u8 salt[SALT], file_key[32];
static void c_machine_key(void) { salt[0] ^= 1; ok = machine_key('T', salt, file_key) == KEY_MADE; } // the other one each time, so that it is made anew
static void c_machine_key_kept(void) { ok = machine_key('T', salt, file_key) == KEY_MADE; }
static char password[] = "correct horse battery", *got_back;
static void c_file(void) {
    char name[40];
    wipe_free(got_back); // of the time before
    for (int i = 0; i < 6; i++) snprintf(name, sizeof name, "somebody%d@post.example", i), ok = secret_set(name, "password", password); // so many that what holds them has to grow
    got_back = secret_get("somebody3@post.example", "password");
}
static void c_file_back(void) { wipe_free(got_back); got_back = NULL; }
static void c_bus(void) { // as it goes to a keyring that does not encrypt, and comes back from it
    Msg *m = msg_call("a.b", "/a", "a.b", "C");
    Buf b = {.secret = true};
    msg_put(m, "s", password);
    for (int i = 0; i < 6; i++) msg_put(m, "s", "a longer text, so that what holds all of it has to grow and to move");
    ok = msg_encode(m, 1, &b);
    msg_free(m);
    m = msg_decode((u8 *)b.p, b.n);
    const char *back;
    Rd rd = msg_read(m);
    ok = ok && m && rd_get(&rd, "s", &back) && str_eq(back, password);
    msg_free(m);
    buf_free(&b);
}
static void c_tpm(void) { ok = tpm_talk(nonce32, res, now_s() + 15) == TPM_OK; } // the conversation; tpm_derive has it on a thread, whose stack nobody could look at
static void c_tpm_derive(void) { ok = tpm_derive(nonce32, res) == TPM_OK; }

static void prove_empty(void) { }
static void leaky(void) { u8 k[600]; memcpy(k, key, 32); __asm__("" : : "r"(k) : "memory"); } // deep enough that the way back does not write over it
static void leaky_heap(void) { u8 *k = malloc(32); memcpy(k, key, 32); __asm__("" : : "r"(k) : "memory"); free(k); }

__attribute__((zero_call_used_regs("skip"))) static void leaky_regs(void) { // not by memcpy: which registers that takes is up to the processor
#if defined __aarch64__
    __asm__ volatile("ldr q30, [%0]" : : "r"(key) : "memory");
#elif defined __x86_64__
    __asm__ volatile("movups (%0), %%xmm12" : : "r"(key) : "memory");
#endif
}

static void c_chacha(void) { chacha20(key, 1, nonce, msg, res, 700); }
static void c_chapoly(void) { chapoly_seal(key, nonce, "aad", 3, msg, 700, res, tag); ok = chapoly_open(key, nonce, "aad", 3, res, 700, tag, res); }
static void c_aes_init(void) { aes_init(&aes, key, 256); }
static void c_aes_block(void) { aes_block(&aes, msg, res); aes_block_dec(&aes, res, res); }
static void c_gcm(void) { aes_gcm_seal(&aes, nonce, "aad", 3, msg, 700, res, tag); ok = aes_gcm_open(&aes, nonce, "aad", 3, res, 700, tag, res); }
static void c_hmac(void) { hmac(256, key, 32, msg, 100, res); hmac(512, key, 32, msg, 300, res); }
static void c_hash(void) { sha256(key, 32, res); sha512(key, 32, res); Hash h; hash_init(&h, 160); hash_add(&h, key, 32); hash_end(&h, res); }
static void c_hkdf(void) { hkdf_extract(256, msg, 32, key, 32, res); hkdf_expand(256, key, "info", 4, res, 80); hkdf_expand(384, big, "info", 4, res, 80); }
static void c_pbkdf2(void) { pbkdf2_sha256("correct horse battery", nonce, 16, 3, res, 40); }
static void c_x25519(void) { x25519_base(res, key); ok = x25519_shared(res + 64, key, pub); }
static void c_ed25519(void) { ed25519_public(res, key); ed25519_sign(res + 32, msg, 100, key, res); }
static void c_p256(void) { ok = ec_public(EC_P256, res, scalar) && ecdh(EC_P256, res + 100, scalar, point, 65); }
static void c_p384(void) { ok = ec_public(EC_P384, res, scalar) && ecdh(EC_P384, res + 100, scalar, res, 97); }
static void c_ecdsa(void) { out.n = 0; ok = ecdsa_sign(EC_P256, msg, 32, scalar, &out) && ecdsa_sign(EC_P384, msg, 48, scalar, &out); }
static void c_base64(void) { Buf b = {.secret = true}, d = {.secret = true}; base64_encode(big, 100, false, &b); base64_decode(b.p, b.n, &d); buf_free(&b); buf_free(&d); }
static u8 refused[32]; // more than the order of the curve
static void c_refused(void) { out.n = 0; ok = !ecdsa_sign(EC_P256, msg, 32, refused, &out) && !ec_public(EC_P256, res, refused) && !ecdh(EC_P256, res, refused, point, 65); }
static void c_rsa(void) { ok = rsa_private(big, 256, scalar, 48, msg + 1, 200, res); }

int main(void) {
    signal(SIGPIPE, SIG_IGN); // the chip speaks to somebody who has gone, as in the program
    random_bytes(key, 32); random_bytes(key16, 16); random_bytes(nonce, 16); random_bytes(msg, sizeof msg); random_bytes(scalar, 48); random_bytes(big, 256); random_bytes(pub, 32);
    scalar[0] = 0x7F;
    big[0] |= 128; big[255] |= 1;
    ec_public(EC_P256, point, scalar);
    left_secret("key", key, 32);
    left_case("(nothing)", prove_empty, NULL);
    if (left_bad) die("sees what is not there");
    left_case("(on purpose)", leaky, NULL);
    left_case("(on purpose)", leaky_heap, NULL);
    left_case("(on purpose)", leaky_regs, NULL);
#ifndef __SANITIZE_ADDRESS__
    if (left_bad != 3) die("does not see what was left on purpose");
#endif
    left_bad = 0;

    left_case("chacha20", c_chacha, NULL);
    left_case("chapoly", c_chapoly, NULL);
    u8 stream[768] = {0}, zero[768] = {0};
    chacha20(key, 0, nonce, zero, stream, 768);
    left_secret("poly key, stream", stream, 764);
    left_case("chapoly, its stream", c_chapoly, NULL);
    left_forget();
    aes_init(&aes, key, 256);
    left_secret("key", key, 32); left_secret("round keys", aes.rk, 240);
    left_case("aes_init", c_aes_init, NULL);
    left_case("aes_block", c_aes_block, NULL);
    u8 h[16] = {0}; aes_block(&aes, h, h);
    left_secret("hash key of gcm", h, 16);
    left_case("gcm", c_gcm, NULL);
    left_case("hash", c_hash, NULL); left_case("hmac", c_hmac, NULL);
    left_secret("other key", big, 48);
    left_case("hkdf", c_hkdf, NULL);
    left_secret("passphrase", "correct horse battery", 21);
    left_case("pbkdf2", c_pbkdf2, NULL);
    x25519_shared(res, key, pub); left_secret("shared", res, 32);
    left_case("x25519", c_x25519, NULL);
    sha512(key, 32, res); left_secret("ed25519 halves", res, 64);
    left_case("ed25519", c_ed25519, NULL);
    left_secret("scalar", scalar, 32); left_secret("scalar 384", scalar, 48);
    ecdh(EC_P256, res, scalar, point, 65); left_secret("shared", res, 32);
    left_case("p-256", c_p256, NULL);
    left_case("p-384", c_p384, NULL);
    left_case("ecdsa", c_ecdsa, NULL);
    random_bytes(refused, 32), memset(refused, 0xFF, 8);
    left_secret("refused scalar", refused, 32);
    left_case("a scalar that is refused", c_refused, NULL);
    if (!ok) die("a scalar above the order was taken");
    left_forget();
    rsa_private(big, 256, scalar, 48, msg + 1, 200, res); left_secret("exponent", scalar, 48); left_secret("opened", res, 256);
    left_case("rsa", c_rsa, NULL);
    left_forget();
    left_secret("base64 bytes", big, 100);
    out.n = 0; base64_encode(big, 100, false, &out); left_secret("base64 text", out.p, out.n);
    left_case("base64", c_base64, NULL);
    left_forget();
    char dir[] = "/tmp/fosta-wipe-XXXXXX";
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    if (!mkdtemp(dir)) return 1;
    snprintf(at.sun_path, sizeof at.sun_path, "%s/chip", dir);
    const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    pthread_t t;
    random_bytes(chip_says, 32); random_bytes(nonce32, 32); // before the thread that says it
    if (bind(listener, (struct sockaddr *)&at, sizeof at) || listen(listener, 5) || pthread_create(&t, NULL, chip, (void *)(intptr_t)listener)) die("no chip");
    secret_tpm_path = at.sun_path;
    left_secret("answer of the chip", chip_says, 32);
    left_case("tpm", c_tpm, NULL);
    if (!ok || memcmp(res, chip_says, 32)) die("the chip was not asked");
    memset(res, 0, 32);
    left_case("tpm, on its thread", c_tpm_derive, NULL);
    if (!ok || memcmp(res, chip_says, 32)) die("the chip was not asked by the thread");
    chip_short = true;
    left_case("tpm, a useless answer", c_tpm, NULL);
    if (ok) die("a useless answer was taken");
    chip_short = false;
    for (chip_how = IN_TWO; chip_how <= LATE; chip_how++) {
        memset(res, 0, 32);
        left_case(chip_how == LATE ? "tpm, an answer that comes too late" : "tpm, an answer in two parts", c_tpm, NULL);
        if (ok != (chip_how == IN_TWO) || (ok && memcmp(res, chip_says, 32))) die("an answer in pieces");
    }
    chip_how = SLOW; // one patience for all of it, not anew for every byte
    tpm_patience = .5;
    double from = calm_s();
    TpmAnswer says = tpm_derive(nonce32, res);
    if (says != TPM_SILENT || calm_s() - from > 1) die("a chip that dawdles holds everybody up: %.1f s", calm_s() - from);
    chip_how = AGAIN; // nor one that is busy: no pause goes on after the end
    tpm_patience = .03;
    from = calm_s();
    says = tpm_derive(nonce32, res);
    if (says != TPM_SILENT || calm_s() - from > .04) die("a chip that is busy holds everybody up: %.3f s", calm_s() - from);
    tpm_patience = .5;
    chip_how = WHOLE;
    // Nor one that lets nobody in: it is there, so this is not "no chip", for which the file would get another key
    struct sockaddr_un crowded = {.sun_family = AF_UNIX};
    snprintf(crowded.sun_path, sizeof crowded.sun_path, "%s/full", dir);
    int crowd[9] = {socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)}, in = 0;
    if (bind(crowd[0], (struct sockaddr *)&crowded, sizeof crowded) || listen(crowd[0], 0)) die("no second chip");
    for (int i = 1; i < COUNT(crowd); i++) crowd[i] = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), in += !connect(crowd[i], (struct sockaddr *)&crowded, sizeof crowded);
    if (in >= COUNT(crowd) - 1) die("its queue is not full");
    secret_tpm_path = crowded.sun_path;
    from = calm_s();
    says = tpm_derive(nonce32, res);
    if (says != TPM_SILENT || calm_s() - from > 1) die("a chip that lets nobody in: %d after %.1f s", (int)says, calm_s() - from);
    for (int i = 0; i < COUNT(crowd); i++) close(crowd[i]);
    secret_tpm_path = at.sun_path;
    tpm_patience = 15;
    char home[64];
    snprintf(home, sizeof home, "%s/data", dir);
    setenv("XDG_DATA_HOME", home, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    left_secret("password", password, strlen(password));
    for (int i = 0; i < 2; i++) { // both of them, before anybody looks
        c_machine_key();
        if (!ok) die("no key for the file");
        left_secret("key of the file", file_key, 32);
    }
    left_case("the key of the file, from the chip", c_machine_key, NULL);
    if (!ok) die("no key for the file");
    left_case("the key of the file, once more", c_machine_key_kept, NULL);
    left_case("the file with the passwords", c_file, NULL);
    if (!ok || !str_eq(got_back, password)) die("the file does not give it back");
    left_on = false;
    c_file_back();
    left_case("a message with a password", c_bus, NULL);
    if (!ok) die("the message does not come back");
    shutdown(listener, SHUT_RDWR);
    pthread_join(t, NULL);
    close(listener), unlink(at.sun_path);
    char all[100];
    snprintf(all, sizeof all, "rm -r %s", dir);
    if (system(all)) puts("cannot tidy up");
    printf("%d cases, %d leave something\n", left_cases, left_bad);
    return left_bad != 0;
}
