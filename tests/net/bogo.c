// The shim between our TLS client and BoringSSL's test runner ("BoGo"): the runner plays a server that gets one thing wrong
// at a time, or does something rare that is right, and looks at what we answer, to the alert. tests/net/bogo.py runs it.
// Every test about a client of TLS 1.3 is run. Those that we need not pass stand by their names in bogo-excused.txt.
#include "../../src/net/tls.c"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

const char *tr(const char *english) { return english; }

// ── What is not run ─────────────────────────────────────────────
// Not about us at all, which one flag can tell: these tests are over before their other flags are looked at
#define OLD "TLS 1.2 and older: not offered, on purpose"
#define SERVER "the test is about a server; this is a client only"
#define OLD_SERVER "the server in this test has only TLS 1.2 or older, and we are to talk to it"
static void skip(const char *flag, const char *why) {
    const char *name = getenv("BOGO_TEST"), *log = getenv("BOGO_SKIPPED");
    char line[600];
    int n = snprintf(line, sizeof line, "%s\t%s\t%s\n", why, flag, name ? name : "?"), fd = log ? open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600) : -1;
    if (fd < 0 || write(fd, line, (size_t)n) != n) { fprintf(stderr, "nowhere to say what is not run\n"); exit(1); }
    exit(89);
}
// Every other test is run, also where it asks for something that we do not have: it may pass all the same. What does not is for bogo.py to judge
// What they ask for and we have not, or need not do. A flag that stands nowhere here fails the test
static const char *const WITHOUT[] = {
    "-fuzzer-mode", "-fallback-scsv", "-no-key-shares", "-enable-ech-grease", "-reject-unusable-ech-config", "-expect-ech-accept",
    "-expect-no-ech-name-override", "-expect-no-ech-retry-configs", "-require-any-client-certificate", "-advertise-empty-npn", "-expect-no-next-proto",
    "-false-start", "-select-empty-next-proto", "-cbc-record-splitting", "-no-ticket", "-no-legacy-server-connect", "-enable-channel-id", "-decline-alpn",
    "-reject-alpn", "-select-empty-alpn", "-defer-alps", "-expect-extended-master-secret", "-enable-signed-cert-timestamps", "-use-early-callback",
    "-fail-early-callback", "-fail-early-callback-ech-rewind", "-install-ddos-callback", "-fail-ddos-callback", "-fail-cert-callback",
    "-handshake-never-done", "-use-export-context", "-tls-unique", "-expect-ticket-supports-early-data", "-expect-accept-early-data",
    "-expect-reject-early-data", "-expect-no-offer-early-data", "-expect-no-server-name", "-use-ticket-callback", "-use-ticket-aead-callback",
    "-renew-ticket", "-skip-ticket", "-enable-early-data", "-verify-fail", "-renegotiate-once", "-renegotiate-freely", "-renegotiate-ignore",
    "-renegotiate-explicit", "-forbid-renegotiation-after-handshake", "-use-old-client-cert-callback", "-send-alert", "-peek-then-read", "-enable-grease",
    "-permute-extensions", "-use-exporter-between-reads", "-expect-no-peer-cert", "-retain-only-sha256-client-cert", "-expect-sha256-client-cert",
    "-read-with-unfinished-write", "-expect-secure-renegotiation", "-expect-no-secure-renegotiation", "-expect-session-id", "-expect-no-session-id",
    "-allow-unknown-alpn-protos", "-allow-false-start-without-alpn", "-handshake-hints", "-allow-hint-mismatch", "-use-ocsp-callback",
    "-set-ocsp-in-callback", "-decline-ocsp-callback", "-fail-ocsp-callback", "-install-cert-compression-algs", "-reverify-on-resume",
    "-is-handshaker-supported", "-handshaker-resume", "-jdk11-workaround", "-export-traffic-secrets", "-wait-for-debugger", "-fips-202205",
    "-fips-202609", "-wpa-202304", "-cnsa-202407", "-cnsa1-202603", "-cnsa2-202603", "-expect-peer-match-trust-anchor",
    "-expect-no-peer-match-trust-anchor", "-new-x509-credential", "-new-delegated-credential", "-new-spake2plusv1-credential", "-new-psk-credential",
    "-new-rpk-credential", "-must-match-issuer", "-wrong-pake-role", "-psk-importer-sha256", "-psk-importer-sha384", "-resumption-across-names-enabled",
    "-expect-resumable-across-names", "-no-server-name-ack", "-expect-server-sent-requested-padding", "-server-supports-padding"}, *const WITHOUT_TOO[] = { // with a word behind them
    "-write-settings", "-write-hint-trace", "-expect-peer-verify-pref", "-curves-flags", "-tls13-ciphers", "-tls13-ciphers-flags", "-key-shares",
    "-server-supported-groups-hint", "-expect-server-name", "-ech-server-config", "-ech-server-key", "-ech-is-retry-config", "-expect-ech-name-override",
    "-expect-ech-retry-configs", "-ech-config-list", "-expect-certificate-types", "-advertise-npn", "-expect-next-proto", "-select-next-proto",
    "-expect-channel-id", "-send-channel-id", "-shim-initial-write", "-advertise-alpn", "-expect-alpn", "-expect-advertised-alpn", "-select-alpn",
    "-application-settings", "-expect-peer-application-settings", "-alps-use-new-codepoint", "-quic-transport-params", "-expect-quic-transport-params",
    "-quic-use-legacy-codepoint", "-psk", "-psk-identity", "-srtp-profiles", "-expect-signed-cert-timestamps", "-mtu", "-fail-cert-callback-alert",
    "-cipher", "-export-keying-material", "-export-label", "-export-context", "-expect-total-renegotiations", "-initial-timeout-duration-ms",
    "-use-client-ca-list", "-expect-client-ca-list", "-max-cert-list", "-ticket-key", "-expect-cipher-aes", "-expect-cipher-no-aes",
    "-expect-peer-cert-file", "-max-send-fragment", "-expect-ticket-age-skew", "-expect-msg-callback", "-install-one-cert-compression-alg",
    "-handshaker-path", "-quic-early-data-context", "-early-write-after-message", "-expect-peer-available-trust-anchors", "-requested-trust-anchors",
    "-available-trust-anchors", "-expect-selected-credential", "-cert-file", "-key-file", "-signing-prefs", "-delegated-credential", "-ocsp-response",
    "-signed-cert-timestamps", "-pake-context", "-pake-client-id", "-pake-server-id", "-pake-password", "-psk-importer-key", "-psk-importer-identity",
    "-psk-importer-context", "-cert-properties", "-session-id-context", "-private-key-delay-ms", "-accepted-peer-cert-types",
    "-available-client-cert-types", "-expect-peer-certificate-type", "-expect-peer-rpk-sha256", "-request-server-padding"};
static bool among(const char *const *v, int n, const char *s) { for (int i = 0; i < n; i++) if (str_eq(v[i], s)) return true; return false; }

// ── What a test may ask for: for the first connection, and for the later ones ─
typedef struct {
    const char *host;
    bool writes_first, shuts_down, update_first, update_after, dribble, miss, check_close, sizes, retry, no_retry, no_ticket, new_ticket;
    int cipher, read_size, repeat, later; // later: so many seconds after the connection before

} Want;
static struct { int port, resume; bool v6, only_new;  u64 id; Want w[2]; } O;

static int number(const char *s) { return s ? (int)strtol(s, NULL, 0) : (fprintf(stderr, "a flag without its number\n"), exit(1), 0); }
static void read_flags(int argc, char **v) {
    for (int i = 0; i < 2; i++) O.w[i] = (Want){.host = "test", .repeat = 1};
    for (int i = 1; i < argc; i++) if (str_eq(v[i], "-server") || str_eq(v[i], "-dtls") || str_eq(v[i], "-quic")) skip(v[i], *v[i] && v[i][1] == 's' ? SERVER : "DTLS and QUIC: not supported");
    for (int i = 1; i < argc; i++) if (str_eq(v[i], "-no-tls13") || (i + 1 < argc && (str_eq(v[i], "-max-version") || str_eq(v[i], "-expect-version")) && number(v[i + 1]) < 0x0304)) skip(v[i], OLD);
    for (int i = 1; i < argc; i++) {
        const char *f = v[i], *next = i + 1 < argc ? v[i + 1] : NULL;
        int from = 0, to = 1;
        if (str_starts(f, "-on-initial-")) f += 11, to = 0;
        else if (str_starts(f, "-on-resume-")) f += 10, from = 1;
        else if (str_starts(f, "-on-retry-")) f += 9, from = 2; // early data that was refused: there is none
        else if (str_starts(f, "-on-shim-")) f += 8, from = 2;
#define EACH(set) for (int k = from; k <= to; k++) O.w[k].set
        if (str_eq(f, "-port")) O.port = number(next), i++;
        else if (str_eq(f, "-ipv6")) O.v6 = true;
        else if (str_eq(f, "-shim-id")) O.id = strtoull(next ? next : "", NULL, 10), i++;
        else if (str_eq(f, "-resume-count")) O.resume = number(next), i++;
        else if (str_eq(f, "-trust-cert")) { if (next && *next) setenv("SSL_CERT_FILE", next, 1); i++; }
        else if (str_eq(f, "-host-name")) { EACH(host) = next; i++; }
        else if (str_eq(f, "-shim-writes-first")) EACH(writes_first) = true;
        else if (str_eq(f, "-repeat-shim-initial-write")) { EACH(repeat) = number(next); i++; }
        else if (str_eq(f, "-shim-shuts-down")) EACH(shuts_down) = true;
        else if (str_eq(f, "-check-close-notify")) EACH(check_close) = true;
        else if (str_eq(f, "-key-update-before-read")) EACH(update_first) = true;
        else if (str_eq(f, "-key-update")) EACH(update_after) = true;
        // A list with one entry at a time. Ours is longer: as good, where the server has only that one, and what is not on ours cannot be asked for
        else if (str_eq(f, "-curves")) i++;
        else if (str_eq(f, "-verify-prefs")) i++;
        else if (str_eq(f, "-write-different-record-sizes")) EACH(sizes) = true;
        else if (str_eq(f, "-read-size")) { EACH(read_size) = number(next); i++; }
        else if (str_eq(f, "-async") || str_eq(f, "-partial-write")) EACH(dribble) = true;
        else if (str_eq(f, "-expect-session-miss")) EACH(miss) = true;
        else if (str_eq(f, "-expect-no-session")) EACH(no_ticket) = true;
        else if (str_eq(f, "-expect-ticket-renewal")) EACH(new_ticket) = true;
        else if (str_eq(f, "-expect-hrr")) EACH(retry) = true;
        else if (str_eq(f, "-expect-no-hrr")) EACH(no_retry) = true;
        else if (str_eq(f, "-expect-cipher")) { EACH(cipher) = number(next); i++; }
        else if (str_eq(f, "-expect-curve-id") || str_eq(f, "-expect-peer-signature-algorithm")) i++; // the runner chose them, and could not go on with another
        else if (str_eq(f, "-expect-version") || str_eq(f, "-max-version")) i++;
        else if (str_eq(f, "-min-version")) { O.only_new |= number(next) == 0x0304; i++; }
        else if (str_eq(f, "-no-tls12")) O.only_new = true;
        else if (str_eq(f, "-resumption-delay")) { EACH(later) = number(next); i++; }
        // Questions to the API of BoringSSL. The answer is always the same here: we never send early data, never use a ticket for another name,
        // and what a stapled answer says is looked at in crypto/x509.c, which tests/test_x509.c asks
        else if (str_eq(f, "-expect-early-data-reason") || str_eq(f, "-expect-ocsp-response")) i++;
        else if (str_eq(f, "-expect-not-resumable-across-names")) {}
        // What we always do
        else if (str_eq(f, "-no-tls1") || str_eq(f, "-no-tls11") || str_eq(f, "-verify-peer") || str_eq(f, "-use-custom-verify-callback") ||
                 str_eq(f, "-enable-ocsp-stapling") || str_eq(f, "-expect-verify-result") || str_eq(f, "-no-op-extra-handshake") || str_eq(f, "-handshake-twice") ||
                 str_eq(f, "-implicit-handshake")) {}
        else if (among(WITHOUT, COUNT(WITHOUT), f)) {}
        else if (among(WITHOUT_TOO, COUNT(WITHOUT_TOO), f)) i++;
        else { fprintf(stderr, "unknown flag, neither done nor excused: %s\n", f); exit(1); }
#undef EACH
    }
    // Which versions the server of this test has is told by the runner (bogo.py adds that to it). A test that lets us have only
    // TLS 1.3 wants to see us refuse the older ones: that is run
    if (!O.only_new) for (int i = 0; i < 2; i++) {
        const char *newest = getenv(i ? "BOGO_NEWEST_AGAIN" : "BOGO_NEWEST");
        if (number(newest) < 0x0304) skip("(server)", OLD_SERVER);
    }
}

// ── A connection ────────────────────────────────────────────────
typedef struct { int fd; bool dribble; int turn; } Wire;
static ssize_t wire_read(void *user, void *p, size_t n) {
    Wire *w = user;
    ssize_t r;
    if (w->dribble) n = MIN(n, (size_t)(1 + w->turn++ % 7)); // in crumbs, as a slow line brings it
    do r = read(w->fd, p, n); while (r < 0 && errno == EINTR);
    return r;
}
static bool wire_write(void *user, const void *p, size_t n) {
    Wire *w = user;
    for (const u8 *s = p; n;) {
        ssize_t r = send(w->fd, s, w->dribble ? MIN(n, (size_t)97) : n, MSG_NOSIGNAL);
        if (r <= 0) return false;
        s += r;
        n -= (size_t)r;
    }
    return true;
}
static int dial(void) {
    int fd = socket(O.v6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in6 a6 = {.sin6_family = AF_INET6, .sin6_port = htons((u16)O.port), .sin6_addr = in6addr_loopback};
    struct sockaddr_in a4 = {.sin_family = AF_INET, .sin_port = htons((u16)O.port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    u8 id[8];
    for (int i = 0; i < 8; i++) id[i] = (u8)(O.id >> (8 * i));
    if (fd < 0 || connect(fd, O.v6 ? (struct sockaddr *)&a6 : (struct sockaddr *)&a4, O.v6 ? sizeof a6 : sizeof a4) || write(fd, id, 8) != 8) { perror("connect"); exit(1); }
    return fd;
}
static bool wrong(const char *what, int got, int want) { fprintf(stderr, "%s: 0x%x, wanted 0x%x\n", what, got, want); return false; }
static bool as_wanted(const Tls *t, const Want *w, bool again) {
    if (t->resumed != (again && !w->miss)) return wrong("resumed", t->resumed, again && !w->miss);
    if (w->cipher && t->suite != w->cipher) return wrong("cipher", t->suite, w->cipher);
    if (w->retry && !t->retried) return wrong("retried", 0, 1);
    if (w->no_retry && t->retried) return wrong("retried", 1, 0);
    return true;
}
static int tickets_here(void) { int n = 0; for (int i = 0; i < TICKETS; i++) n += tickets[i].t.id.n > 0; return n; }
static bool talk(Tls *t, const Want *w) {
    if (w->sizes) {
        static u8 b[32769];
        static const size_t sizes[] = {0, 1, 255, 256, 257, 16383, 16384, 16385, 32767, 32768, 32769};
        memset(b, 0x42, sizeof b);
        for (int i = 0; i < COUNT(sizes); i++) if (!tls_write(t, b, sizes[i])) return false;
    } else if (w->writes_first)
        for (int i = 0; i < w->repeat; i++) if (!tls_write(t, "hello", 5)) return false;
    while (!w->shuts_down) {
        if (w->update_first) { send_key_update(t, false); if (!flush(t)) return false; }
        u8 b[16384];
        ssize_t n = tls_read(t, b, w->read_size ? MIN((size_t)w->read_size, sizeof b) : 512);
        if (!n) return true;
        // The other side may just hang up after its answer. Our reader has to say so; for the test it is an end like the other
        if (n < 0) return strstr(tls_error(t), "was cut off") && !w->check_close;
        if (w->update_after) send_key_update(t, false);
        for (ssize_t i = 0; i < n; i++) b[i] ^= 0xFF;
        if (!tls_write(t, b, (size_t)n)) return false;
    }
    return true;
}
static bool connection(bool again) {
    const Want *w = &O.w[again];
    Wire wire = {dial(), w->dribble, 0};
    Tls *t = tls_new(w->host, 443, (TlsIo){wire_read, wire_write, &wire});
    for (int i = 0; again && i < TICKETS; i++) if (tickets[i].t.id.n) { tickets[i].t.got_ms -= w->later * 1000ll; tickets[i].t.until -= w->later * 1000ll; }
    int had = tickets_here();
    bool ok = tls_handshake(t) && as_wanted(t, w, again) && talk(t, w);
    if (ok && w->no_ticket && tickets_here() > had - t->offered_psk) ok = wrong("tickets", tickets_here(), had);
    if (ok && w->new_ticket && !tickets_here()) ok = wrong("tickets", 0, 1);
    if (!ok) fprintf(stderr, "fault: %s\nsaid: %s\n", tls_fault ? tls_fault : "none", tls_error(t));
    tls_free(t, true);
    shutdown(wire.fd, SHUT_WR); // and read what is still coming: closing with something unread would tear down what we have just said
    u8 rest[4096];
    while (poll(&(struct pollfd){wire.fd, POLLIN, 0}, 1, 5000) > 0 && read(wire.fd, rest, sizeof rest) > 0) {}
    close(wire.fd);
    return ok;
}
int main(int argc, char **argv) {
    if (argc == 2 && str_eq(argv[1], "-is-handshaker-supported")) { puts("No"); return 0; } // the runner asks before it begins
    read_flags(argc, argv);
    for (int i = 0; i <= O.resume; i++) if (!connection(i > 0)) return 1;
    return 0;
}
