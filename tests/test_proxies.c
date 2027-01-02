// uses: base/base.c draw/inflate.c draw/image.c net/net.c net/tls.c net/url.c crypto/*.c
// What the desktop said about proxies (src/net/http.c): servers, answers of every kind, late ones, silence, and a person who wants to go without one,
// all by chance, against a slow judge that keeps every question and its answer. Each server goes the way of its newest answer, whatever else happens;
// one of which nothing was said goes straight only when the person wants it, and nothing was answered since.
#include "../src/net/http.c"

#include <netinet/in.h>
#include <sys/socket.h>

const char *tr(const char *s) { return s; }
static int bad, straight_n, proxy_n, nobody_n, alone_n;
static Buf story;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("%s:%d: %s: ", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)
#define DIRECT "direct://"
#define PROXY "http://nino:secret@10.0.0.1:3128\n" DIRECT

// ── The desktop ─────────────────────────────────────────────────
enum { SERVERS = 4, ASKED_MAX = 600 };
typedef struct { int server; const char *says; bool given; } Question; // given: it has answered
static Question asked_[ASKED_MAX];
static int asked_n;
static pthread_mutex_t desk_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t desk_go = PTHREAD_COND_INITIALIZER;
static const char *next_says; // NULL: no answer
static bool next_late;
static char *desk(const char *url) {
    pthread_mutex_lock(&desk_mu);
    Question *q = &asked_[asked_n++];
    *q = (Question){url[9] - '0', next_says, !next_late}; // https://sN.test:443/
    while (!q->given) pthread_cond_wait(&desk_go, &desk_mu);
    pthread_mutex_unlock(&desk_mu);
    return q->says ? xstrdup(q->says) : NULL;
}
static int waiting(void) { pthread_mutex_lock(&desk_mu); int n = 0; for (int i = 0; i < asked_n; i++) n += !asked_[i].given; pthread_mutex_unlock(&desk_mu); return n; }
static int open_questions(void) { pthread_mutex_lock(&said_mu); const int n = running; pthread_mutex_unlock(&said_mu); return n; }
static void settled(void) { while (open_questions() > waiting()) usleep(300); } // whoever does not wait for its turn has been heard
static void answer_late(int which) { // the which-th of those that wait
    pthread_mutex_lock(&desk_mu);
    for (int i = 0; i < asked_n; i++) if (!asked_[i].given && !which--) { asked_[i].given = true; buf_fmt(&story, "  question %d answers late: %s\n", i, asked_[i].says ? asked_[i].says : "nothing"); break; }
    pthread_cond_broadcast(&desk_go);
    pthread_mutex_unlock(&desk_mu);
    settled();
}
// ── The judge ───────────────────────────────────────────────────
static int alone_at = -1; // so many answers had been heard when the person said so
static bool is_answer(const Question *q) { return q->given && q->says; }
static int heard(void) { pthread_mutex_lock(&desk_mu); int n = 0; for (int i = 0; i < asked_n; i++) n += is_answer(&asked_[i]); pthread_mutex_unlock(&desk_mu); return n; }
static int newest(int server) { // -1: none, 0: no proxy, 1: anything else
    int is = -1;
    pthread_mutex_lock(&desk_mu);
    for (int i = asked_n; is < 0 && i-- > 0;) if (asked_[i].server == server && is_answer(&asked_[i])) is = *asked_[i].says && !str_eq(asked_[i].says, DIRECT);
    pthread_mutex_unlock(&desk_mu);
    return is;
}
static int questions(int server) { pthread_mutex_lock(&desk_mu); int n = 0; for (int i = 0; i < asked_n; i++) n += server < 0 || asked_[i].server == server; pthread_mutex_unlock(&desk_mu); return n; } // about this one; -1: all

// ── The program ─────────────────────────────────────────────────
static void new_start(void) { // the story begins anew
    pthread_mutex_lock(&desk_mu);
    for (int i = 0; i < asked_n; i++) if (!asked_[i].given) asked_[i].given = true, asked_[i].says = NULL;
    pthread_cond_broadcast(&desk_go);
    pthread_mutex_unlock(&desk_mu);
    settled();
    while (said.n) { Said *s = said.v[--said.n]; free(s->origin), secret_free(s->list), free(s); }
    alone = nobody = false, asked_n = 0, story.n = 0, alone_at = -1;
}
static u64 dice_at;
static int dice(int n) { dice_at = dice_at * 6364136223846793005u + 1442695040888963407u; return (int)((dice_at >> 33) % (u64)n); }
static int go(int server) { // as link_open does. -1: no way, 0: straight, 1: something else
    char host[] = "s0.test";
    host[1] = (char)('0' + server);
    const Url u = {.scheme = (char *)"https", .host = host, .port = 443};
    ask_for = known_for = silent_for = next_late || waiting() >= MOST_ASKED ? .02 : 9; // only who does not answer, or may not be asked now, is waited for in vain
    int way = -1;
    for (bool again = true; again;) {
        bool desktop;
        char *w = ways_to(&u, false, NULL, &desktop);
        again = w && !still_said(&u, w);
        way = !w ? -1 : !str_eq(w, DIRECT);
        secret_free(w);
    }
    settled();
    return way;
}
static void speaks_again(void) { pthread_mutex_lock(&said_mu); for (int i = 0; i < said.n; i++) said.v[i]->silent = false, said.v[i]->asked = -ASK_ANEW; pthread_mutex_unlock(&said_mu); } // as when five seconds have gone by
static int says_to(int server, const char *says) { next_says = says; next_late = false; speaks_again(); return go(server); }

static void world(void) {
    static const char *const SAYS[] = {DIRECT, DIRECT, "", PROXY, "http://10.0.0.2:8080", NULL, NULL, NULL};
    new_start();
    for (int step = 0; step < 50; step++) {
        const int what = dice(20), server = dice(SERVERS);
        if (what < 2) { http_without_proxy(); alone_at = heard(); buf_fmt(&story, "  without one\n"); continue; }
        if (what < 5 && waiting()) { answer_late(dice(waiting())); continue; }
        next_says = SAYS[dice(COUNT(SAYS))], next_late = !dice(3);
        if (!next_late || !dice(3)) speaks_again(); // another question beside one that hangs. Else it waits for that one
        const int way = go(server), known = newest(server), want = known >= 0 ? known : alone_at == heard() ? 0 : -1;
        buf_fmt(&story, "  s%d, %s%s: %s\n", server, next_says ? *next_says ? next_says : "an empty list" : "nothing", next_late ? ", late" : "", way < 0 ? "no way" : way ? "proxy" : "straight");
        CHECK(way == want, "s%d goes another way than it should (%d):\n%s", server, want, story.p);
        CHECK(way >= 0 || http_unsure() > 0, "nobody is told why:\n%s", story.p);
        CHECK(open_questions() <= MOST_ASKED, "%d at once:\n%s", open_questions(), story.p);
        if (way < 0) nobody_n++; else if (way) proxy_n++; else if (known < 0) alone_n++; else straight_n++;
        if (bad > 3) return;
    }
}

// ── One by one ──────────────────────────────────────────────────
static void *without_soon(void *user) { (void)user; usleep(100000); http_without_proxy(); return NULL; }
static void one_by_one(void) {
    new_start(); // nothing is known: no way, and it is said. Then the person says so, also while somebody waits: for every server, until anything is answered
    CHECK(says_to(0, NULL) == -1 && http_unsure() > 0);
    const unsigned news = atomic_load(&ways_news);
    http_without_proxy();
    CHECK(!http_unsure() && says_to(0, NULL) == 0 && says_to(1, NULL) == 0 && atomic_load(&ways_news) == news);
    CHECK(says_to(2, DIRECT) == 0 && atomic_load(&ways_news) > news && says_to(0, NULL) == -1 && says_to(2, NULL) == 0); // and what was opened that way is looked at anew
    new_start();
    pthread_t t;
    const double since = now_s();
    pthread_create(&t, NULL, without_soon, NULL);
    next_says = NULL, next_late = true;
    const Url u = {.scheme = (char *)"https", .host = (char *)"s0.test", .port = 443};
    bool desktop;
    ask_for = 9;
    char *w = ways_to(&u, false, NULL, &desktop);
    CHECK(str_eq(w, DIRECT) && now_s() - since < 2, "%.1f s", now_s() - since);
    secret_free(w);
    pthread_join(t, NULL);
    new_start(); // two ask at once: the older question is answered last, and changes nothing
    next_says = DIRECT; next_late = true; go(0);
    CHECK(says_to(0, PROXY) == 1);
    answer_late(0);
    CHECK(says_to(0, NULL) == 1);
    new_start(); // nobody to ask: there is no proxy. But that is no answer about one that is known
    CHECK(says_to(0, HTTP_NOBODY_TO_ASK) == 0 && !http_unsure() && says_to(0, NULL) == -1 && says_to(0, PROXY) == 1 && says_to(0, HTTP_NOBODY_TO_ASK) == 1);
}
// A connection that was opened straight, for nobody was there to ask, or the person wanted it, or so the desktop said; and then, before it has to ask again, somebody else hears of a proxy
static void first_proxy(void) {
    HttpClient *c = http_new();
    const HttpReq q = {0};
    for (int i = 0; i < 4; i++) for (int other = 0; other < 2; other++) {
        new_start();
        if (i == 0) says_to(0, HTTP_NOBODY_TO_ASK); else if (i == 1) says_to(0, NULL), http_without_proxy(); else if (i == 2) says_to(0, DIRECT); else says_to(0, NULL);
        Run x = {.c = c, .q = &q, .url = {.scheme = (char *)"https", .host = (char *)"s0.test", .port = 443}};
        Link l = {.ways = (char *)DIRECT, .way = (char *)DIRECT, .news = atomic_load(&ways_news), .ask_again = now_s() + 60};
        CHECK(link_fits(&x, &l));
        says_to(other, PROXY);
        next_says = NULL; // and nothing more is heard
        CHECK(!link_fits(&x, &l) || (other && i == 2), "%d, %d: it goes on straight", i, other);
        forget_ways(&x);
    }
    // Nobody was there to ask, and it went straight. Now the desktop answers with an error: no way is known any more, for nobody. What the person said, or the desktop itself, stands
    for (int i = 0; i < 4; i++) for (int other = 0; other < 2; other++) {
        new_start();
        says_to(0, i == 2 ? DIRECT : HTTP_NOBODY_TO_ASK);
        if (i == 1) http_without_proxy();
        Run x = {.c = c, .q = &q, .url = {.scheme = (char *)"https", .host = (char *)"s0.test", .port = 443}};
        Link l = {.ways = (char *)DIRECT, .way = (char *)DIRECT, .news = atomic_load(&ways_news), .ask_again = now_s() + 60};
        CHECK(link_fits(&x, &l));
        says_to(other, i == 3 ? HTTP_NOBODY_TO_ASK : NULL);
        next_says = i == 3 ? HTTP_NOBODY_TO_ASK : NULL;
        CHECK(link_fits(&x, &l) == (i > 0), "%d, %d: after an error", i, other);
        forget_ways(&x);
    }
    http_free(c);
}
// The answer changes while the old proxy is being connected: it hears nothing any more, neither the name of the server nor the login
static void before_a_word(void) {
    new_start();
    CHECK(says_to(0, PROXY) == 1);
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr = {htonl(INADDR_LOOPBACK)}};
    socklen_t len = sizeof at;
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(!bind(fd, (struct sockaddr *)&at, len) && !listen(fd, 4) && !getsockname(fd, (struct sockaddr *)&at, &len));
    char way[100], err[ERR_TEXT] = "", heard_[200], *login = NULL, *name = NULL;
    snprintf(way, sizeof way, "http://nino:secret@127.0.0.1:%d", ntohs(at.sin_port));
    Cancel stop;
    net_cancel_init(&stop);
    for (int plain = 0; plain < 2; plain++) {
        bool next = false, again = false;
        const Url u = {.scheme = (char *)(plain ? "http" : "https"), .host = (char *)"s0.test", .port = 443};
        Conn *c = through_proxy(way, "http://the.old.one:1", &u, 5, &stop, &login, &name, &next, &again, err);
        const int peer = accept(fd, NULL, NULL);
        CHECK(!c && again && !login && !next && recv(peer, heard_, sizeof heard_, 0) == 0, "%d: %s", plain, err);
        close(peer);
    }
    net_cancel_free(&stop);
    close(fd);
}
// Ten want to know at the same time, of five servers, and the desktop hangs: four questions and no more, one for each server. The time of waiting is each one's own
static void *wants(void *user) { const int n = (int)(intptr_t)user; char host[] = "s0.test"; host[1] = (char)('0' + n); bool desktop; char *w = ways_to(&(Url){.scheme = (char *)"https", .host = host, .port = 443}, false, NULL, &desktop); const bool ok = str_eq(w, DIRECT); secret_free(w); return (void *)(intptr_t)ok; }
static void many_at_once(void) {
    pthread_t t[10];
    new_start();
    next_says = DIRECT, next_late = true, ask_for = 20;
    for (int i = 0; i < 10; i++) pthread_create(&t[i], NULL, wants, (void *)(intptr_t)(i % 5));
    for (int all = 0; all < 10; usleep(500)) { pthread_mutex_lock(&said_mu); all = 0; for (int i = 0; i < said.n; i++) all += said.v[i]->waiting; pthread_mutex_unlock(&said_mu); } // now all of them wait
    while (questions(-1) < MOST_ASKED) usleep(500);
    CHECK(questions(-1) == MOST_ASKED && open_questions() == MOST_ASKED, "%d questions", questions(-1));
    for (int i = 0; i < 5; i++) CHECK(questions(i) <= 1, "%d about %d", questions(i), i);
    const double waited = http_unsure();
    int got = 0;
    answer_late(0); // one is answered: the others have waited as long as they have, and the fifth gets its turn
    while (questions(-1) < 5) usleep(500);
    CHECK(waited > 0 && http_unsure() >= waited, "%.2f, then %.2f", waited, http_unsure());
    while (waiting()) answer_late(0);
    got = 0;
    for (int i = 0; i < 10; i++) { void *ok; pthread_join(t[i], &ok); got += ok != NULL; }
    CHECK(got == 10 && questions(-1) == 5 && !http_unsure(), "%d of 10, %d questions", got, questions(-1));
}
int main(void) {
    static const char *const vars[] = {"HTTPS_PROXY", "https_proxy", "ALL_PROXY", "all_proxy", "NO_PROXY", "no_proxy"};
    for (int i = 0; i < COUNT(vars); i++) unsetenv(vars[i]);
    http_ask_desktop = desk;
    const char *seed = getenv("SEED"), *worlds = getenv("WORLDS");
    const int n = worlds ? atoi(worlds) : 25;
    one_by_one(); first_proxy(); before_a_word(); many_at_once();
    for (int i = 0; i < n && bad <= 3; i++) { dice_at = (seed ? strtoull(seed, NULL, 10) : 1) * 1000003 + (u64)i; dice(2); world(); }
    printf("%d worlds: %d times straight, %d times because the person said so, %d times by a proxy, %d times no way\n", n, straight_n, alone_n, proxy_n, nobody_n);
    CHECK(bad || (straight_n > n && alone_n > n / 5 && proxy_n > n && nobody_n > n / 4));
    new_start();
    buf_free(&story);
    printf("proxies: %s\n", bad ? "not good" : "all good");
    return bad > 0;
}
