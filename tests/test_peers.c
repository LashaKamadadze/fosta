// uses: base/base.c base/json.c base/loop.c mail/jmap.c mail/jmap_net.c mail/principal.c mail/jmap_auth.c mail/jmap_sync.c mail/jmap_ops.c mail/jmap_bring.c mail/jmap_send.c mail/jmap_blob.c mail/jmap_search.c mail/jmap_map.c mail/draft_json.c mail/parts.c mail/store.c net/url.c crypto/*.c draw/image*.c sys/box_image.c sys/box.c sys/box_lock.c draw/inflate.c pim/zone.c pim/ics*.c pim/charset.c pim/mime_code.c mail/plain.c pim/pgp.c pim/pgp_[b-z]*.c pim/mime.c pim/mime_head.c pim/mime_write.c pim/smime*.c
// Keys that came with letters, through the real store and the real pim/pgp_auto.c: they stay when only the list of accounts is lost,
// and go when the person removes the last account, however that ends (779). The server and the keyring are those of test_jmap
#include "pim/pim.h"
#define pgp_autocrypt_store stand_in_store
#define main jmap_main
#include "test_jmap.c"
#undef main
#undef pgp_autocrypt_store
#define Session PgpSession
#define take auto_take // names that both of them have
#define when auto_when
#define join auto_join
#define opened auto_opened
#define same auto_same
#define held auto_held
#define store auto_store
#define lower auto_lower
#define answers auto_answers
#include "../src/pim/pgp_auto.c" // to forget what it has in memory, as the end of the program does

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); } // no box here
static char field[2][3000];
static const char *const WHO[] = {"nino@far.test", "gia@far.test"};
static void letter_from(int k) {
    char iso[64];
    const time_t t = time(NULL) - 3600;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(iso, sizeof iso, "%d %b %Y %H:%M:%S +0000", &tm);
    Buf b = {0};
    buf_fmt(&b, "From: %s\r\nDate: %s\r\nAutocrypt: %s\r\n", WHO[k], iso, field[k]);
    pgp_autocrypt_seen(b.p);
    buf_free(&b);
}
static bool known(int k) { AutocryptPeer p; return pgp_autocrypt_peer(WHO[k], &p) && p.accepted; }
static bool agree(int k) { letter_from(k); return pgp_autocrypt_accept((const char *const[]){WHO[k], NULL}) && known(k); }
static bool lies_there(int k) { char key[60]; snprintf(key, sizeof key, "peer/%s", WHO[k]); return jmap_db_has(jmap_ops_db(), key); }
static int sign_in(void) { return id = engine_add_account("me@x.ge", "Me", "https://api.x.ge/session", "me", "pw", false); }
static bool is_open(void) { return jmap_ops_db() && !jmap_db_in_memory(jmap_ops_db()); }
static void start_again(bool shut) {
    engine_stop(); model_clear(); loop_step(0);
    jmap_key_forget();
    secrets_shut = shut;
    engine_start();
    if (shut) { wait_ms(300); CHECK(!is_open()); } else WAIT(is_open(), 20);
    if (!shut) wait_ms(300); // the thread that puts things in their place
}
static void new_run(bool shut) { // start_again keeps what pgp_auto.c has in memory. The end of the program does not
    engine_stop(); model_clear(); loop_step(0);
    pthread_mutex_lock(&peer_lock);
    while (held.n) peer_free(&held.v[--held.n]);
    store = NULL, all_forgotten = files_looked = false;
    pthread_mutex_unlock(&peer_lock);
    start_again(shut);
}
static void opens(void) { secrets_shut = false; keyring_changed(NULL); engine_sync(); }
static void remove_last(bool killed) { // as account_remove in mail/model.c does it
    engine_remove_account(id);
    model_clear();
    if (!killed) pgp_autocrypt_forget(NULL);
}
int main(void) {
    char dir[] = "/tmp/fosta-peers-XXXXXX", path[1200], err[CRYPT_ERR], cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    M.thread = pthread_self();
    loop_init();
    extern atomic_int jmap_poll;
    jmap_poll = 1;
    for (int k = 0; k < 2; k++) { // what they send along; nothing of their keys stays here
        KeyInfo i;
        Buf v = {0};
        CHECK(pgp_generate("", WHO[k], NULL, err) && pgp_autocrypt_header(WHO[k], &v) && v.n < sizeof *field && pgp_find(WHO[k], &i) && pgp_delete(i.fingerprint));
        snprintf(field[k], sizeof *field, "%s", v.p ? v.p : "");
        buf_free(&v);
    }
    engine_start();
    sign_in();
    WAIT(settled() && is_open(), 20);
    WAIT(agree(0) && lies_there(0), 10);

    // The list is lost, and later it cannot be read: she signs in again, and every key is there
    for (int way = 0; way < 2; way++) {
        engine_stop(); model_clear(); loop_step(0);
        snprintf(path, sizeof path, "%s/accounts.json", dir_data());
        if (way) CHECK(write_file(path, "{\"next\":3,\"acc", 14, 0600)); else CHECK(!unlink(path));
        start_again(false);
        CHECK(known(0) && lies_there(0));
        sign_in();
        WAIT(settled(), 20);
        CHECK(known(0));
        start_again(false);
        CHECK(known(0) && lies_there(0) && !list_says("\"forget\""));
        WAIT(settled(), 20);
    }

    // The last account is removed: with the keyring open; with it closed; and the program is killed right after the list was written
    for (int way = 0; way < 4; way++) {
        const bool shut = way & 1, killed = way & 2;
        WAIT(agree(0) && lies_there(0), 10);
        start_again(shut);
        remove_last(killed);
        start_again(shut); // the note stays for as long as it takes
        CHECK(!shut || list_says("\"forget\""));
        if (shut) opens();
        WAIT(is_open() && !list_says("\"forget\""), 20);
        CHECK(!known(0) && !lies_there(0));
        start_again(false);
        CHECK(!known(0) && !lies_there(0));
        sign_in();
        WAIT(settled() && is_open(), 20);
    }

    // She comes back before the keyring opens: what she has agreed to since then is not swept away with the old
    CHECK(agree(0));
    start_again(true);
    remove_last(true);
    wait_ms(1200); // the note counts in seconds
    sign_in();
    CHECK(agree(1));
    start_again(true);
    opens();
    WAIT(is_open() && !list_says("\"forget\""), 20);
    CHECK(!known(0) && !lies_there(0) && known(1) && lies_there(1));

    // Two runs with the keyring closed from their beginning to their end, and only then it opens: what the first has learnt counts as well. The second one
    // cannot read it, and must not write over it (800)
    new_run(false);
    pgp_autocrypt_forget(WHO[0]);
    CHECK(!known(0) && known(1));
    new_run(true);
    CHECK(agree(0)); // a yes
    pgp_autocrypt_forget(WHO[1]); // and one that is taken back
    for (int more = 0; more < 2; more++) {
        new_run(true);
        letter_from(0), letter_from(1); // no more than another letter
        pgp_autocrypt_seen("From: news@far.test\r\nDate: 21 Dec 2026 10:00:00 +0000\r\n"); // who never sent a key
    }
    opens();
    WAIT(is_open(), 20);
    wait_ms(300);
    CHECK(known(0));
    CHECK(!known(1));
    new_run(false);
    Buf late = {0};
    CHECK(known(0) && !known(1) && lies_there(0) && lies_there(1) && !store->waits(0, &late)); // the letter of the second is known, the yes is not
    CHECK(!jmap_db_has(jmap_ops_db(), "peer/news@far.test")); // this is no list of everybody who ever wrote (803)

    engine_stop(); model_clear(); loop_step(0);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) bad++;
    printf(bad ? "%d wrong\n" : "peers: good\n", bad);
    return bad != 0;
}
