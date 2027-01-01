// The program's side of a letter (html.h). The letter itself is read, laid out and searched in a box (docs/sandbox.md); here is
// what the box was told, what it last said, and the painting. Orders wait here until something is asked: one message carries both.
// Whatever a frame needs while one scrolls or points is already here, because an answer may take long when the machine is busy.
// Nothing here holds the window: what is not answered in time is "not yet" (doc_waits), and comes with `news`.
#include "base/loop.h"
#include "html/links.h"
#include "html/serve.h"
#include "html/wire.h"
#include "sys/box.h"
#include <math.h>
#include <poll.h>
#include <unistd.h>

#if defined __SANITIZE_ADDRESS__ || defined __SANITIZE_THREAD__
enum { SLOW = 12 };
#else
enum { SLOW = 1 };
#endif
// Seconds: how long the interface may stand still, for all letters together, of which a tenth comes back; until a box that does not
// answer is ended; for what is found while somebody types; for a selection, within a frame; for some HTML on its own, when the interface waits for it
static const double HOLD = 0.1 * SLOW, END = 8 * SLOW, HOLD_FIND = 0.012 * SLOW, MOMENT = 0.001, HOLD_JOB = 0.25 * SLOW;

// ── The box, from here ──────────────────────────────────────────
static void *real_open(void) { return box_take(BOX_LETTER); }
static bool real_send(void *b, const void *head, size_t hn, const void *p, size_t n) {
    struct pollfd f = {.fd = box_fd(b), .events = POLLIN};
    if (poll(&f, 1, 0) > 0 && f.revents & (POLLHUP | POLLERR | POLLNVAL)) return false; // it died while it had nothing to do
    return box_send_parts(b, head, hn, p, n);
}
static int real_receive(void *b, Buf *out, double seconds) { return box_receive(b, out, seconds); }
static void real_close(void *b) { box_free(b); }
static void real_allow(void *b, double seconds) { box_allow_cpu(b, seconds); }
typedef struct { int fd; void (*fn)(void *); void *user; Box *b; } Watch;
static Vec(Watch) watches;
static void real_news(int fd, int revents, void *user) {
    (void)revents, (void)user;
    for (int i = 0; i < watches.n; i++) if (watches.v[i].fd == fd) { Watch w = watches.v[i]; box_woken(w.b); w.fn(w.user); return; }
}
static void real_watch(void *b, void (*fn)(void *user), void *user) {
    int fd = box_fd(b);
    for (int i = 0; i < watches.n; i++) if (watches.v[i].fd == fd) { vec_del(&watches, i); break; }
    if (!fn) { loop_unwatch(fd); return; }
    vec_push(&watches, ((Watch){fd, fn, user, b}));
    loop_watch(fd, POLLIN, real_news, NULL);
}
static bool real_job(bool clean, const char *html, size_t n, double seconds, Buf *out) { return box_job(clean ? JOB_HTML_CLEAN : JOB_HTML_TEXT, html, n, NULL, seconds, out, NULL); }
static const BoxCalls box_real = {real_open, real_send, real_receive, real_close, real_watch, real_allow, real_job, loop_timer, loop_cancel};
static const BoxCalls *calls = &box_real;
static bool patient;
void doc_box_test(const BoxCalls *c) { calls = c ? c : &box_real; }
void doc_box_patient(bool on) { patient = on; }

struct DocBox {
    void *box;
    int refs, ids, seq;
    bool dead, watched;
    Doc *by;              // whose letter was being read when it died
    Doc *reads;           // the one that was given to it last, as long as nothing has been answered since
    // The question under way: whose, what, its number, and whether whoever asked has gone on without the answer.
    // asker NULL: nobody wants it any more
    bool waits, left;
    Doc *asker;
    int about, number, timer;
    u64 key;
    double asked_at;
    Vec(Doc *) docs;
};

// ── One letter ──────────────────────────────────────────────────
typedef struct { int key; DocHit hit; } Told; // the words of one link
typedef struct { char *s; const Image *im; bool known, begun; } Web; // the address of a picture; known: im is what the program last said; begun: the box has its first bytes
typedef struct { u64 key; Buf said; } Late;   // an answer that came when nobody stood there for it
typedef struct { u32 build, small, sel, look; } Marks; // counts what makes a new layout necessary; what only changes colours and links; the selection; anything that is seen
struct Doc {
    DocBox *box;
    int id;
    DocOptions o;
    Buf orders;            // not sent yet
    bool open, built, laid, sent; // sent: the box has heard of it
    bool stale;            // it was changed since it was laid out: what is here is shown until the new one is there
    bool wants;            // a call has said "not yet"
    Marks now, then;       // then: when the question under way was put
    u32 lay;               // counts the layouts that came
    float width, zoom, h, w, ask_w, ask_z; // of the layout that is here; what was asked for
    int ask_what;          // which link, which match
    State s;
    bool sel_known, paints, paints_known;
    Arena spies;
    Vec(Web) urls;         // of the pictures it asked for, by number
    Vec(int) url_of;       // of the pictures as the box numbers them now
    u64 *webs, web_key; int nweb, webcap; // the addresses that stand in the letter, open addressing
    // What it looks like: the last one that came, and what it was made for
    Show show;
    bool has_show, more;   // more: a wider band is under way
    u32 shown, show_lay;
    float show_zoom;
    Color ask_sheet, show_sheet; // the ground that the colours in it were chosen for
    float band0, band1;    // asked for
    Easel easel;           // made for it
    Vec(int) show_of;      // of the pictures in it
    bool pics_old;         // they may be gone
    Places places;
    bool has_places;
    u32 places_lay;
    Vec(Spotted) links;
    bool has_links;
    Arena told_mem;
    Vec(Told) told;
    bool lies_known, found_known, has_went, went_ok;
    int lies, found, went; // went: the match that was looked up last
    u64 find_key;          // what was looked for
    Rect went_at;
    Buf hit_href, hit_raw, hit_text, hit_src, hit_alt, lie_href, lie_raw, lie_text;
    Late late[8];
    int nlate;
    // Where an answer goes
    Buf *text;
    DocHit hit;
    Arena hit_mem;
    bool good;
};

static void lose(DocBox *b, Doc *by) {
    if (b->dead) return;
    b->dead = true;
    b->by = by;
    b->waits = false;
    if (b->timer) calls->cancel(b->timer), b->timer = 0;
    if (b->watched) calls->watch(b->box, NULL, NULL);
    if (b->box) calls->close(b->box);
    b->box = NULL, b->watched = false;
    if (by) log_msg("a letter was lost: its box died, took too long or made no sense");
}
static void box_unref(DocBox *b) {
    if (--b->refs) return;
    lose(b, NULL);
    vec_free(&b->docs);
    free(b);
}
DocBox *doc_box_new(void) {
    DocBox *b = xcalloc(1, sizeof *b);
    b->refs = 1;
    return b;
}
void doc_box_free(DocBox *b) {
    if (!b) return;
    lose(b, NULL);
    box_unref(b);
}
bool doc_lost(Doc *d) { return d->box->dead; }
bool doc_lost_by(Doc *d) { return d->box->dead && d->box->by == d; }
bool doc_waits(Doc *d) { return d->wants && !d->box->dead; }

// ── Addresses that stand in the letter ──────────────────────────
// Whoever took the box over could ask for a picture whose address carries words of the conversation to him. So only what the
// letter names itself is asked for, sign for sign: a blank more or less, or http for https, would already be a way to say
// something. This looks for "//" and what follows, up to each sign that could end an address: no HTML is understood here. What it
// does not find (an address written in a way nobody uses) is a picture that is not shown.
// The sum over an address is a polynomial at a secret place, new for each letter: nobody can work out another address with that sum
static u64 web_sum(const Doc *d, u64 h, int c) {
    const u64 p = (1ull << 61) - 1;
    unsigned __int128 x = (unsigned __int128)h * d->web_key + (u32)c + 1;
    h = (u64)(x & p) + (u64)(x >> 61);
    return h >= p ? h - p : h;
}
static bool web_left_out(int c) { return c == '\t' || c == '\n' || c == '\r'; } // wherever they stand in an address, as browsers do it
static u64 web_first(const Doc *d, const char *s, const char *from) { bool plain = s - from >= 5 && str_istarts(s - 5, "http:"); return web_sum(d, 1, plain); } // what stands before the "//"
static void web_add(Doc *d, u64 h) {
    h |= 1;
    if (d->nweb * 2 >= d->webcap) {
        if (d->webcap >= 1 << 22) return;
        int cap = MAX(256, d->webcap * 2);
        u64 *t = xcalloc((size_t)cap, sizeof *t);
        for (int i = 0; i < d->webcap; i++) if (d->webs[i]) { u32 k = (u32)(d->webs[i] >> 30) & (u32)(cap - 1); while (t[k]) k = (k + 1) & (u32)(cap - 1); t[k] = d->webs[i]; }
        free(d->webs);
        d->webs = t, d->webcap = cap;
    }
    u32 k = (u32)(h >> 30) & (u32)(d->webcap - 1);
    while (d->webs[k] && d->webs[k] != h) k = (k + 1) & (u32)(d->webcap - 1);
    if (!d->webs[k]) d->webs[k] = h, d->nweb++;
}
static int web_char(const char **s, const char *end) { // the next one as the letter means it: &amp; and &#38; are one
    static const struct { const char *name; char c; } known[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    const char *p = *s;
    if (*p == '&' && end - p > 3) {
        for (int i = 0; i < COUNT(known); i++) { size_t n = strlen(known[i].name); if ((size_t)(end - p) >= n && !memcmp(p, known[i].name, n)) { *s = p + n; return (u8)known[i].c; } }
        if (p[1] == '#') {
            bool hex = p[2] == 'x' || p[2] == 'X';
            int v = 0, k = hex ? 3 : 2, d;
            for (; p + k < end && k < 9 && (d = hex_value(p[k])) >= 0 && (hex || d < 10); k++) v = v * (hex ? 16 : 10) + d;
            if (p + k < end && p[k] == ';' && v > 0 && v < 128) { *s = p + k + 1; return v; }
        }
    }
    *s = p + 1;
    return (u8)*p;
}
enum { WEB_MOST = 16384 };
static void web_note(Doc *d, const char *s, size_t n) {
    const char *end = s + n;
    i64 steps = 4 * (i64)n + 1000000;
    random_bytes(&d->web_key, sizeof d->web_key);
    d->web_key %= (1ull << 61) - 1;
    for (const char *p = s; steps > 0 && (p = memmem(p, (size_t)(end - p), "//", 2)); p += 2) {
        steps -= 8;
        if (p > s && !strchr(":\"'(= \t\r\n;,", p[-1])) continue; // the "//" of a path, or of a picture in base64
        u64 h = web_first(d, p, s);
        const char *q = p + 2;
        for (int k = 0; q < end && k < WEB_MOST && steps > 0; k++, steps--) {
            char c = *q;
            if (strchr("\"'()<> \t\r\n", c)) { web_add(d, h); if (c == '<' || c == '>') break; } // it may go on behind the others
            int v = web_char(&q, end);
            if (!web_left_out(v)) h = web_sum(d, h, v);
        }
        if (q >= end) web_add(d, h);
    }
}
static bool web_known(const Doc *d, const char *url) {
    const char *s = strstr(url, "//");
    if (!s || !d->webcap) return false;
    u64 h = web_first(d, s, url);
    for (s += 2; *s; s++) h = web_sum(d, h, (u8)*s);
    h |= 1;
    for (u32 k = (u32)(h >> 30) & (u32)(d->webcap - 1); d->webs[k]; k = (k + 1) & (u32)(d->webcap - 1)) if (d->webs[k] == h) return true;
    return false;
}

static void web_tidy(char *s) { // as it is asked for
    char *to = s;
    for (const char *c = s; *c; c++) if (!web_left_out(*c) && (*c != ' ' || to > s)) *to++ = *c;
    while (to > s && to[-1] == ' ') to--;
    *to = 0;
}

// ── Pictures it asks for ────────────────────────────────────────
static void picture(Doc *d, Web *u, Answer *a) { // the policy of the program decides, whoever asks
    bool ours = str_istarts(u->s, "cid:") || str_istarts(u->s, "data:") || web_known(d, u->s);
    if (!ours) log_msg("a picture with an address that is not in the letter: not asked for");
    const Image *im = ours && d->o.image ? d->o.image(u->s, &a->pending, &a->blocked, d->o.user) : NULL;
    u->im = im && im->w > 0 && im->h > 0 && im->px ? im : NULL;
    u->known = true;
    if (!a->pending || u->im || !d->o.begin) return;
    DocBegin b = {0};
    d->o.begin(u->s, &b, d->o.user);
    if (b.w > 0 && b.h > 0 && b.w <= 1 << 20 && b.h <= 1 << 20) a->w = b.w, a->h = b.h;
    else if (b.p && b.n && !u->begun) a->p = b.p, a->n = (int)MIN(b.n, (size_t)WIRE_BEGIN), a->most = CLAMP(b.most, 0, 1 << 20);
}
static void hang(Doc *d, const int *of, int n) { // the pictures with these numbers, onto the easel
    d->easel.pics.n = 0;
    for (int i = 0; i < n; i++) {
        Web *u = &d->urls.v[of[i]];
        Answer a = {0};
        if (!u->known) picture(d, u, &a);
        vec_push(&d->easel.pics, u->im);
    }
}
static void answer_picture(DocBox *b, Wire *w, Buf *out) {
    int id = 0, number = 0, url = 0;
    bool fresh = false;
    Answer a = {0};
    w_int(w, &id, 0, INT32_MAX); w_int(w, &number, 0, WIRE_PICS); w_int(w, &url, 0, WIRE_PICS);
    w_yes(w, &fresh);
    Doc *d = NULL;
    for (int i = 0; i < b->docs.n; i++) if (b->docs.v[i]->id == id) d = b->docs.v[i];
    if (!d) w->bad = true;
    if (!w->bad && fresh) {
        const char *s;
        int n;
        w_text(w, &s, &n, WIRE_TEXT);
        char *t = xstrdup(s);
        web_tidy(t);
        if (url != d->urls.n || !image_url_ok(t)) w->bad = true; // the kind as well: web_known only looks at what follows the "//", so that file://a.example/p.png would pass for https://
        if (w->bad) free(t); else vec_push(&d->urls, ((Web){.s = t}));
    }
    if (!wire_done(w) || url >= d->urls.n) { w->bad = true; return; }
    if (!number) d->url_of.n = 0; // a new build: numbers begin again
    if (number != d->url_of.n) { w->bad = true; return; } // one after the other and at most WIRE_PICS, or a box could make this list as long as it likes
    vec_push(&d->url_of, url);
    Web *u = &d->urls.v[url];
    picture(d, u, &a);
    if (u->im) a.there = true, a.w = u->im->w, a.h = u->im->h, a.frames = u->im->frames, a.covers = image_covers(u->im);
    Wire r = wire_to(out);
    u8 say = SAY_PICTURE;
    w_u8(&r, &say, SAY_COUNT);
    w_answer(&r, &a);
    if (a.n) buf_add(out, a.p, (size_t)a.n), u->begun = true;
}

static _Thread_local DocBox *asking;
bool box_answer_ask(const void *p, size_t n, Buf *out) {
    Arena mem = {0};
    Wire w = wire_from(p, n, &mem);
    u8 back = 0;
    w_u8(&w, &back, BACK_ANSWER);
    if (back != BACK_ASK || !asking) w.bad = true;
    if (!w.bad) answer_picture(asking, &w, out);
    arena_free(&mem);
    return !w.bad;
}

// ── Answers ─────────────────────────────────────────────────────
static const char *kept(Buf *b, const char *s) {
    if (!s) return NULL;
    b->n = 0;
    buf_str(b, s);
    buf_add(b, "", 0);
    return b->p;
}
static void keep_hit(Doc *d, Wire *w) { arena_reset(&d->hit_mem); w->mem = &d->hit_mem; w_hit(w, &d->hit); }
static void take(Doc *d, int about, Wire *w) {
    bool same = d->then.build == d->now.build && d->then.small == d->now.small; // nothing was changed since it was asked
    int n = 0;
    d->good = false;
    switch (about) {
    case ASK_STATE: {
        static State s;
        Arena mem = {0}, before = d->spies;
        s = (State){0};
        w->mem = &mem;
        w_state(w, &s);
        if (!wire_done(w)) { arena_free(&mem); break; }
        d->open = true;
        if (d->then.sel == d->now.sel) d->sel_known = true; else s.has_sel = d->s.has_sel;
        if (s.ready == READY_STYLE && same) d->paints = s.paints, d->paints_known = true;
        if (s.ready >= READY_BUILT) d->s = s, d->built = same, d->spies = mem, mem = before;
        else d->s.designed = s.designed, d->s.has_quote = s.has_quote, d->s.has_sel = s.has_sel;
        if (s.ready == READY_LAID) {
            d->laid = true, d->stale = d->then.build != d->now.build;
            d->h = s.h, d->w = s.w, d->width = d->ask_w, d->zoom = d->ask_z;
            d->lay++, d->now.look++;
            d->has_links = d->has_went = false;
            d->told.n = 0;
            arena_reset(&d->told_mem);
        }
        arena_free(&mem);
        break;
    }
    case ASK_SHOW: {
        bool sel = false;
        w_yes(w, &sel);
        w_int(w, &n, 0, INT32_MAX);
        if (w->bad || (size_t)n > w->n - w->at) { w->bad = true; break; }
        if (n) {
            arena_reset(&d->places.mem);
            Wire q = wire_from(w->p + w->at, (size_t)n, &d->places.mem);
            w_places(&q, &d->places, d->url_of.n);
            d->has_places = wire_done(&q);
            d->places.y0 = d->band0, d->places.y1 = d->band1, d->places_lay = d->lay;
            if (!d->has_places) { w->bad = true; break; }
            if (d->then.small != d->now.small) d->has_places = false;
        }
        d->has_show = show_read(&d->show, w->p + w->at + n, w->n - w->at - (size_t)n, d->url_of.n);
        w->at = w->n;
        w->bad = !d->has_show;
        if (w->bad) break;
        if (d->show_lay != d->lay) { // the first one of this layout: its pictures have other numbers
            easel_turn(&d->easel);
            d->show_of.n = 0;
            for (int i = 0; i < d->url_of.n; i++) vec_push(&d->show_of, d->url_of.v[i]);
            hang(d, d->show_of.v, d->show_of.n);
            d->pics_old = false;
        }
        d->show.y0 = d->band0, d->show.y1 = d->band1, d->show_lay = d->lay, d->show_zoom = d->zoom, d->show_sheet = d->ask_sheet, d->shown = d->then.look;
        d->more = false;
        if (d->then.sel == d->now.sel) d->s.has_sel = sel, d->sel_known = true;
        break;
    }
    case ASK_LINKS:
        d->links.n = 0;
        while (w->at < w->n && !w->bad && d->links.n < WIRE_LINKS) { Spotted s = {0}; w_rect(w, &s.r); w_int(w, &s.key, 0, INT32_MAX); vec_push(&d->links, s); }
        d->has_links = wire_done(w);
        break;
    case ASK_LINK:
        keep_hit(d, w);
        if (w->bad || !same) break;
        #define KEEP(f) if (d->hit.f) d->hit.f = arena_strndup(&d->told_mem, d->hit.f, strlen(d->hit.f))
        KEEP(href); KEEP(raw_href); KEEP(text); KEEP(image_src); KEEP(alt);
        #undef KEEP
        vec_push(&d->told, ((Told){d->ask_what, d->hit}));
        break;
    case ASK_LIES:
        w_int(w, &n, 0, INT32_MAX);
        keep_hit(d, w);
        if (w->bad || !same) break;
        d->lies_known = true, d->lies = d->hit.href ? n : 0;
        if (d->lies) kept(&d->lie_href, d->hit.href), kept(&d->lie_raw, d->hit.raw_href ? d->hit.raw_href : ""), kept(&d->lie_text, d->hit.text ? d->hit.text : "");
        break;
    case ASK_FIND: w_int(w, &d->found, 0, INT32_MAX); d->found_known = true, d->has_went = false, d->now.look++; break;
    case ASK_GOTO: w_yes(w, &d->went_ok); w_rect(w, &d->went_at); d->has_went = true, d->went = d->ask_what, d->now.look++; break; // it stands out from the others now
    case ASK_HIT: keep_hit(d, w); break;
    default: { // words
        const char *s;
        arena_reset(&d->hit_mem);
        w->mem = &d->hit_mem;
        w_text(w, &s, &n, WIRE_TEXT);
        if (wire_done(w) && d->text) buf_add(d->text, s, (size_t)n);
        arena_reset(&d->hit_mem);
    }
    }
    d->good = wire_done(w);
}

static double held, held_at; // seconds the interface has stood still for boxes lately
static double hold_most = HOLD_JOB;
double doc_patience(double seconds) { const double was = hold_most; hold_most = seconds; return was; }
static double may_hold(const DocBox *b) {
    const double most = MIN(b->about == ASK_FIND ? HOLD_FIND : HOLD, hold_most); // somebody types meanwhile, and what is found may come a moment after the letter: in a very long one it takes longer than a frame
    double now = now_s(), left = most - (now - b->asked_at);
    held = MAX(held - (now - held_at) / 10, 0), held_at = now;
    return patient ? END : left <= 0 ? 0 : CLAMP(most - held, MOMENT, left);
}
static void tick(void *user);
static void tick_in(DocBox *b, double seconds) {
    if (!calls->timer || patient) return;
    if (b->timer) calls->cancel(b->timer);
    b->timer = calls->timer(MAX(seconds, 0), tick, b);
}
static bool any_wants(const DocBox *b) { for (int i = 0; i < b->docs.n; i++) if (b->docs.v[i]->wants) return true; return false; }
// The answer under way, if it comes in time: true when there is none any more, false when it is not there yet
static bool settle(DocBox *b, double seconds) {
    if (!b->waits || b->dead) return true;
    Buf m = {0};
    double t = now_s(), end = t + MIN(seconds, may_hold(b)), enough = MAX(end, t + 0.01 * SLOW); // questions about pictures, one after the other, hold nobody either
    while (b->waits && !b->dead) {
        m.n = 0;
        int got = calls->receive(b->box, &m, MAX(end - now_s(), 0));
        double now = now_s();
        if (got < 0 || (!got && now - b->asked_at >= END)) { lose(b, b->asker); break; }
        if (!got) break;
        Arena mem = {0};
        Wire w = wire_from(m.p, m.n, &mem);
        u8 back = 0;
        w_u8(&w, &back, BACK_ANSWER);
        if (back == BACK_ASK && !w.bad) {
            Buf r = {0};
            answer_picture(b, &w, &r);
            if (w.bad || now - b->asked_at >= END || !calls->send(b->box, r.p, r.n, NULL, 0)) lose(b, b->asker); // one that only asks never answers
            buf_free(&r);
        } else {
            int number = 0;
            w_int(&w, &number, 0, INT32_MAX);
            Doc *d = b->asker;
            if (w.bad || number != b->number) lose(b, d);
            else {
                b->waits = false, b->reads = NULL;
                if (d && b->left && (b->about == ASK_HIT || b->about == ASK_WORDS)) { // for when it is asked again
                    Late *l = &d->late[d->nlate++ % COUNT(d->late)];
                    l->said.n = 0, l->key = b->key;
                    buf_add(&l->said, w.p + w.at, w.n - w.at);
                } else if (d) { take(d, b->about, &w); if (!d->good) lose(b, d); }
            }
        }
        arena_free(&mem);
        if (now > enough && !patient) break;
    }
    buf_free(&m);
    held += now_s() - t;
    if (b->dead) return true;
    if (b->waits) { if (!b->timer) tick_in(b, b->asked_at + END - now_s()); return false; } // so that it ends even when nobody looks again
    if (any_wants(b)) tick_in(b, 0); // they hear of it in the loop
    else if (b->timer) calls->cancel(b->timer), b->timer = 0;
    return true;
}

// ── News, in the loop ───────────────────────────────────────────
static void tell(DocBox *b) { // whoever hears of it may let go of everything: the caller holds the box
    if (b->dead) {
        for (int i = b->docs.n - 1; i >= 0; i--) if (i < b->docs.n) { Doc *d = b->docs.v[i]; d->wants = false; if (d->o.news) d->o.news(d->o.user); }
        return;
    }
    for (int i = 0; i < b->docs.n && !b->dead; i++) {
        Doc *d = b->docs.v[i];
        if (!d->wants) continue;
        d->wants = false;
        if (d->o.news) d->o.news(d->o.user);
        i = -1; // they may be others now
    }
}
static void box_news(void *user) { // something came, or it died
    DocBox *b = user;
    Doc *who = b->asker;
    b->refs++;
    if (b->waits) {
        if (settle(b, 0) && !b->dead) for (int i = 0; i < b->docs.n; i++) if (b->docs.v[i] == who) who->wants = true;
    } else {
        Buf m = {0};
        if (calls->receive(b->box, &m, 0)) lose(b, b->reads); // nobody asked
        buf_free(&m);
    }
    if (b->dead || !b->waits) tell(b);
    box_unref(b);
}
static void tick(void *user) { // it was answered while somebody else was looking, or it is too late
    DocBox *b = user;
    b->timer = 0;
    b->refs++;
    if (settle(b, 0)) tell(b);
    box_unref(b);
}

// ── Orders and questions ────────────────────────────────────────
static Wire order(Doc *d, int say) {
    if (!d->orders.n) { Wire h = wire_to(&d->orders); w_int(&h, &d->id, 0, INT32_MAX); }
    Wire w = wire_to(&d->orders);
    u8 b = (u8)say;
    w_u8(&w, &b, SAY_COUNT);
    return w;
}
static Wire question(Doc *d, int ask) {
    Wire w = order(d, ask);
    d->box->seq = d->box->seq % 1000000000 + 1;
    d->then = d->now, d->ask_sheet = d->o.sheet;
    w_int(&w, &d->box->seq, 0, INT32_MAX);
    return w;
}
static bool send(Doc *d, int about, u64 key, const char *more, size_t n) { // about -1: nothing is asked. more: goes right behind the orders
    DocBox *b = d->box;
    if (!b->box && !b->dead) {
        b->box = calls->open();
        if (!b->box) lose(b, NULL);
        else if (calls->watch) calls->watch(b->box, box_news, b), b->watched = true;
    }
    d->sent = true;
    if (!b->dead) {
        if (calls->allow) calls->allow(b->box, 2 * END);
        if (about >= 0) b->waits = true, b->left = false, b->asker = d, b->about = about, b->key = key, b->number = b->seq, b->asked_at = now_s();
        asking = b;
        bool ok = calls->send(b->box, d->orders.p, d->orders.n, more, n);
        asking = NULL;
        if (!ok) lose(b, b->reads); // it was gone already: no fault of this letter, but perhaps of the one it was given
        else if (about < 0) b->reads = d;
    }
    if (d->orders.cap > 1 << 16) buf_free(&d->orders); else d->orders.n = 0;
    return !b->dead;
}
static bool ready(Doc *d) { // before a question is written: what is under way is taken first
    if (!settle(d->box, END)) { d->wants = true; return false; }
    return !d->box->dead;
}
static bool ask(Doc *d, int about, u64 key) { // the question that was just written, and its answer
    DocBox *b = d->box;
    d->good = false;
    if (!send(d, about, key, NULL, 0)) return false;
    if (!settle(b, END)) { b->left = true, d->wants = true; return false; }
    return !b->dead && d->good;
}
static bool state(Doc *d, int want, float width, float zoom) {
    if (!ready(d)) return false;
    Wire w = question(d, ASK_STATE);
    w_int(&w, &want, READY_OPEN, READY_LAID);
    w_float(&w, &width); w_float(&w, &zoom);
    return ask(d, ASK_STATE, 0);
}
// Answers that are not kept anywhere else, when they came late: the same question about the same letter finds them
static bool known(Doc *d, int about, u64 key) {
    for (int i = 0; i < COUNT(d->late); i++) {
        if (!d->late[i].said.p || d->late[i].key != key) continue;
        Wire w = wire_from(d->late[i].said.p, d->late[i].said.n, NULL);
        take(d, about, &w);
        if (!d->good) lose(d->box, d);
        return d->good;
    }
    return false;
}
typedef enum { HAVE, LATER, ASK } Have;
static Have have(Doc *d, int about, u64 key) {
    if (d->box->dead) return LATER;
    if (known(d, about, key)) return HAVE;
    if (d->box->dead || !ready(d)) return LATER;
    return known(d, about, key) ? HAVE : d->box->dead ? LATER : ASK;
}

static Doc *doc_new(int say, const char *s, size_t n, bool flowed, const DocOptions *o) {
    Doc *d = xcalloc(1, sizeof *d);
    d->o = *o;
    d->zoom = 1;
    d->now.look = 1;
    d->sel_known = true; // there is none
    d->box = o->box ? o->box : doc_box_new();
    if (o->box) d->box->refs++;
    d->id = ++d->box->ids;
    vec_push(&d->box->docs, d);
    bool image = o->image != NULL;
    int k = (int)MIN(n, (size_t)WIRE_TEXT);
    Wire w = order(d, say);
    w_options(&w, &d->o, &image);
    w_yes(&w, &flowed);
    w_bytes(&w, &s, &k, WIRE_TEXT);
    if (say == SAY_HTML && image) web_note(d, s, (size_t)k);
    send(d, -1, 0, s, (size_t)k); // it reads while the program goes on
    return d;
}
Doc *doc_html(const char *html, size_t n, const DocOptions *o) { return doc_new(SAY_HTML, html, n, false, o); }
Doc *doc_text(const char *text, size_t n, bool flowed, const DocOptions *o) { return doc_new(SAY_TEXT, text, n, flowed, o); }
Doc *doc_lines(const char *text, size_t n, const DocOptions *o) { // doc_text makes a letter of it: it joins lines, takes ">" for a quotation and leaves out what is empty at the ends
    Buf b = {0};
    buf_str(&b, "<pre style=\"white-space:pre-wrap;margin:0\">\n"); // a line end right after the tag is not text
    html_escape(&b, text, (int)MIN(n, (size_t)WIRE_TEXT / 6));
    buf_str(&b, "</pre>");
    Doc *d = doc_html(b.p, b.n, o);
    buf_free(&b);
    return d;
}
void doc_free(Doc *d) {
    if (!d) return;
    DocBox *b = d->box;
    for (int i = 0; i < b->docs.n; i++) if (b->docs.v[i] == d) { vec_del(&b->docs, i); break; }
    if (b->asker == d) b->asker = NULL;
    if (b->by == d) b->by = NULL;
    if (b->reads == d) b->reads = NULL;
    if (b->box && b->refs > 1 && d->sent) { // others stay
        d->orders.n = 0;
        order(d, SAY_CLOSE);
        if (!calls->send(b->box, d->orders.p, d->orders.n, NULL, 0)) lose(b, NULL);
    }
    box_unref(b);
    for (int i = 0; i < d->urls.n; i++) free(d->urls.v[i].s);
    for (int i = 0; i < COUNT(d->late); i++) buf_free(&d->late[i].said);
    free(d->webs);
    vec_free(&d->urls); vec_free(&d->url_of); vec_free(&d->show_of); vec_free(&d->links); vec_free(&d->told);
    vec_free(&d->places.areas); vec_free(&d->places.links); vec_free(&d->places.pics);
    arena_free(&d->places.mem); arena_free(&d->spies); arena_free(&d->told_mem); arena_free(&d->hit_mem);
    show_free(&d->show);
    easel_free(&d->easel);
    Buf *all[] = {&d->orders, &d->hit_href, &d->hit_raw, &d->hit_text, &d->hit_src, &d->hit_alt, &d->lie_href, &d->lie_raw, &d->lie_text};
    for (int i = 0; i < COUNT(all); i++) buf_free(all[i]);
    free(d);
}

// ── What changes it ─────────────────────────────────────────────
static void rebuild(Doc *d, bool pictures) { // pictures: the ones that were shown until now may be gone
    d->now.build++, d->now.look++;
    d->stale = true;
    d->built = d->paints_known = d->lies_known = d->found_known = false;
    if (pictures) { d->pics_old = true; for (int i = 0; i < d->urls.n; i++) d->urls.v[i].known = false; }
}
void doc_set_options(Doc *d, const DocOptions *o) {
    DocOptions *a = &d->o;
    bool same = a->dark == o->dark && a->keep_colors == o->keep_colors && a->text == o->text && a->link == o->link && a->quote == o->quote && a->sheet == o->sheet &&
                a->body.size == o->body.size && a->body.family == o->body.family && a->body.weight == o->body.weight && a->body.italic == o->body.italic;
    bool others = a->image != o->image || a->user != o->user, small = a->select != o->select || a->find != o->find || a->clean_links != o->clean_links;
    d->o = *o;
    d->o.box = d->box;
    if (same && !others && !small) return;
    bool image = o->image != NULL;
    Wire w = order(d, SAY_OPTIONS);
    w_options(&w, &d->o, &image);
    if (others) order(d, SAY_PICTURES); // other people to ask for them
    if (!same || others) rebuild(d, true);
    else d->now.look++, d->now.small++, d->has_places = d->lies_known = false, d->told.n = 0;
}
void doc_images_changed(Doc *d) { order(d, SAY_PICTURES); rebuild(d, true); }
void doc_toggle_quote(Doc *d) {
    if (!doc_has_quote(d)) return;
    order(d, SAY_TOGGLE);
    rebuild(d, false);
    d->now.sel++;
    d->s.has_sel = false, d->sel_known = true;
}
static bool stands(const Doc *d, float width, float zoom) { return d->laid && !d->stale && d->width == width && d->zoom == zoom; }
float doc_layout(Doc *d, float width, float zoom) {
    width = CLAMP(width, 40, 20000);
    zoom = CLAMP(zoom, 0.1f, 10);
    if (doc_lost(d)) return 0;
    if (!stands(d, width, zoom) && ready(d) && !stands(d, width, zoom)) { // the one under way may have been this
        if (width != d->ask_w) d->paints_known = false;
        d->ask_w = width, d->ask_z = zoom;
        state(d, READY_LAID, width, zoom);
    }
    return d->laid && !doc_lost(d) ? d->h : 0; // of the one before, while the box still works on this
}
float doc_width(Doc *d) { return d->laid && !doc_lost(d) ? d->w : d->ask_w; }

// ── What it is ──────────────────────────────────────────────────
static bool opened(Doc *d) { return !doc_lost(d) && (d->open || state(d, READY_OPEN, 0, 0)); }
static bool built(Doc *d) { return !doc_lost(d) && (d->built || state(d, READY_BUILT, 0, 0)); }
bool doc_has_quote(Doc *d) { return opened(d) && d->s.has_quote; }
bool doc_designed(Doc *d) { return opened(d) && d->s.designed; }
bool doc_paints_page(Doc *d) { return !doc_lost(d) && (d->paints_known || state(d, READY_STYLE, 0, 0)) && d->paints; }
int doc_blocked_images(Doc *d) { return built(d) ? d->s.blocked : 0; }
int doc_trackers(Doc *d) { return built(d) ? d->s.trackers : 0; }
int doc_tracker_urls(Doc *d, const char **url, int max) {
    int n = built(d) ? MIN(d->s.nspies, max) : 0;
    for (int i = 0; i < n; i++) url[i] = d->s.spy[i];
    return n;
}
bool doc_quote_button(Doc *d, bool *folded, Rect *r) {
    if (!d->laid || doc_lost(d) || !d->s.has_quote) return false;
    if (folded) *folded = d->s.folded;
    if (r && d->s.button) *r = d->s.at;
    return d->s.button;
}

// ── Painting ────────────────────────────────────────────────────
static bool ask_show(Doc *d, float top, float bottom) { // sends, does not wait
    float tall = bottom - top, more = CLAMP(tall, 400, 2000);
    bool places = !d->has_places || d->places_lay != d->lay || d->places.y0 > top - more || d->places.y1 < bottom + more;
    d->band0 = floorf(top - more), d->band1 = ceilf(bottom + more);
    d->more = true;
    Wire w = question(d, ASK_SHOW);
    w_float(&w, &d->band0); w_float(&w, &d->band1);
    w_yes(&w, &places);
    return send(d, ASK_SHOW, 0, NULL, 0);
}
static bool there(const Doc *d, float top, float bottom) { return d->has_show && d->show_lay == d->lay && d->show.y0 <= top && d->show.y1 >= bottom; }
void doc_draw(Doc *d, DrawList *dl, float x, float y, Rect visible) {
    if (doc_lost(d) || !d->laid || visible.w <= 0 || visible.h <= 0) return;
    DocBox *b = d->box;
    float top = MAX(visible.y - y, -1000), bottom = MIN(visible.y + visible.h - y, d->h + 1000), room = CLAMP(bottom - top, 400, 2000) / 2;
    if (bottom <= top) return;
    if (b->waits) settle(b, 0);
    if (d->stale) d->wants |= b->waits; // the box is at the new one, or nobody has asked for it yet
    else if (!there(d, top, bottom)) {
        if (ready(d) && !there(d, top, bottom) && ask_show(d, top, bottom) && !settle(b, END)) d->wants = true;
    } else if (d->shown != d->now.look) { // looks a little different: a moment, then the one before once more
        double moment = patient ? END : MOMENT;
        if (settle(b, moment) && !b->dead && d->shown != d->now.look && ask_show(d, top, bottom)) settle(b, moment);
    } else if (!d->more && !b->waits && ((d->show.y0 > top - room && d->show.y0 > 0) || (d->show.y1 < bottom + room && d->show.y1 < d->h))) ask_show(d, top, bottom); // the end of the band comes near
    if (b->dead || !d->has_show) return;
    if (d->pics_old) hang(d, d->show_of.v, d->show_of.n), d->pics_old = false;
    if (d->show_sheet != d->o.sheet) dl_rect(dl, visible, d->show_sheet, 0); // the theme has changed: until the new colours are there the old ones keep their ground, or nobody could read them
    show_draw(&d->show, &d->easel, &d->o, d->show_zoom, dl, x, y, visible); // the last one that came, while there is no better
}

// ── Pointing ────────────────────────────────────────────────────
static bool hit_out(Doc *d, const DocHit *h, DocHit *out) { // the strings live until the next call
    *out = *h;
    out->href = kept(&d->hit_href, h->href), out->raw_href = kept(&d->hit_raw, h->raw_href), out->text = kept(&d->hit_text, h->text);
    out->image_src = kept(&d->hit_src, h->image_src), out->alt = kept(&d->hit_alt, h->alt);
    if (out->image_src) { // the picture can be fetched once more, to be saved
        web_tidy(d->hit_src.p);
        if (!str_istarts(d->hit_src.p, "cid:") && !str_istarts(d->hit_src.p, "data:") && (str_istarts(d->hit_src.p, "http") || strstr(d->hit_src.p, "//")) && !web_known(d, d->hit_src.p)) out->image_src = NULL;
    }
    return out->href || out->image_src || out->quote_toggle;
}
static void link_words(const Doc *d, int i, DocHit *h) {
    if (i < 0) return;
    const WLink *k = &d->places.links.v[i];
    h->href = k->href, h->raw_href = k->raw, h->text = k->text, h->deceptive = k->lies;
}
bool doc_hit(Doc *d, float x, float y, DocHit *out) {
    *out = (DocHit){0};
    if (!d->laid || doc_lost(d)) return false;
    bool in_it = d->has_places && y >= d->places.y0 + 1 && y <= d->places.y1 - 1;
    if ((!in_it || d->places_lay != d->lay) && !d->stale) { // before it was drawn, or far away
        struct { float x, y; u32 lay, build, small; } at = {x, y, d->lay, d->now.build, d->now.small};
        u64 key = hash_bytes(&at, sizeof at, ASK_HIT);
        Have h = have(d, ASK_HIT, key);
        if (h == ASK) {
            Wire w = question(d, ASK_HIT);
            w_float(&w, &x); w_float(&w, &y);
            if (ask(d, ASK_HIT, key)) h = HAVE;
        }
        if (h == HAVE) return hit_out(d, &d->hit, out);
    }
    if (doc_lost(d) || !in_it) return false; // else what is on the screen, although it is the one before
    const Area *found[AREA_KINDS] = {0};
    for (int i = 0; i < d->places.areas.n; i++) {
        const Area *a = &d->places.areas.v[i];
        bool in = a->kind == AREA_WORDS ? x >= a->in.x && (a->top ? y >= a->in.y : y > a->in.y) && x <= a->in.x + a->in.w && y <= a->in.y + a->in.h : inside(a->in, x, y); // an edge between two lines belongs to the upper one
        if (in && (!found[a->kind] || a->kind == AREA_PIC)) found[a->kind] = a; // of pictures the one on top
    }
    DocHit h = {0};
    if (found[AREA_TOGGLE]) { h.quote_toggle = true, h.r = found[AREA_TOGGLE]->r; return hit_out(d, &h, out); }
    const Area *a = found[AREA_PIC] ? found[AREA_PIC] : found[AREA_WORDS] ? found[AREA_WORDS] : found[AREA_BUTTON];
    if (!a) return false;
    h.r = a->r;
    link_words(d, a->link, &h);
    if (a->kind == AREA_PIC) {
        const WSeen *s = &d->places.pics.v[a->pic];
        h.image_src = s->url >= 0 ? s->url < d->show_of.n ? d->urls.v[d->show_of.v[s->url]].s : NULL : s->src;
        h.alt = s->alt;
    }
    return hit_out(d, &h, out);
}
static bool linked(Doc *d) {
    if (!d->laid || doc_lost(d)) return false;
    if (d->has_links || d->stale) return d->has_links;
    if (!ready(d)) return false;
    if (d->has_links) return true;
    question(d, ASK_LINKS);
    return ask(d, ASK_LINKS, 0) && d->has_links;
}
bool doc_link_place(Doc *d, int index, Rect *r) {
    if (index < 0 || !linked(d) || index >= d->links.n) return false;
    *r = d->links.v[index].r;
    return true;
}
static bool link_told(Doc *d, int key, DocHit *h) {
    for (int i = 0; d->has_places && i < d->places.links.n; i++) if (d->places.links.v[i].key == key) { link_words(d, i, h); return true; }
    for (int i = 0; i < d->told.n; i++) if (d->told.v[i].key == key) { *h = d->told.v[i].hit; return true; }
    return false;
}
bool doc_link(Doc *d, int index, DocHit *out) {
    *out = (DocHit){0};
    if (index < 0 || !linked(d) || index >= d->links.n) return false;
    const Spotted s = d->links.v[index];
    DocHit h = {0};
    if (!link_told(d, s.key, &h)) {
        if (d->stale || !ready(d)) return false;
        if (!link_told(d, s.key, &h)) { // it may just have come
            Wire w = question(d, ASK_LINK);
            w_int(&w, &index, 0, WIRE_LINKS);
            d->ask_what = s.key;
            if (!ask(d, ASK_LINK, 0) || !link_told(d, s.key, &h)) return false;
        }
    }
    h.r = s.r;
    hit_out(d, &h, out);
    return true;
}
int doc_deceptive(Doc *d, DocHit *first) {
    *first = (DocHit){0};
    if (doc_lost(d)) return 0;
    if (!d->lies_known && ready(d) && !d->lies_known) { question(d, ASK_LIES); ask(d, ASK_LIES, 0); }
    if (doc_lost(d) || !d->lies_known || !d->lies) return 0;
    *first = (DocHit){.href = d->lie_href.p, .raw_href = d->lie_raw.p, .text = d->lie_text.p, .deceptive = true};
    return d->lies;
}

// ── Selecting and copying ───────────────────────────────────────
static void selects(Doc *d) { d->sel_known = false; d->now.sel++, d->now.look++; }
void doc_select_start(Doc *d, float x, float y, int clicks) {
    if (doc_lost(d)) return;
    Wire w = order(d, SAY_SELECT);
    w_float(&w, &x); w_float(&w, &y); w_int(&w, &clicks, 0, 1000);
    selects(d);
}
void doc_select_to(Doc *d, float x, float y) {
    if (doc_lost(d)) return;
    Wire w = order(d, SAY_SELECT_TO);
    w_float(&w, &x); w_float(&w, &y);
    selects(d);
}
void doc_select_all(Doc *d) { if (!doc_lost(d)) order(d, SAY_SELECT_ALL), selects(d); }
void doc_select_clear(Doc *d) {
    if (doc_lost(d) || (d->sel_known && !d->s.has_sel)) return;
    order(d, SAY_SELECT_NONE);
    d->now.look++, d->now.sel++;
    d->s.has_sel = false, d->sel_known = true;
}
bool doc_has_selection(Doc *d) { return !doc_lost(d) && (d->sel_known || state(d, READY_OPEN, 0, 0)) && d->s.has_sel; }
static bool words(Doc *d, int which, Buf *out) {
    struct { int which; u32 build, small, sel; } what = {which, d->now.build, d->now.small, which == WORDS_ALL ? 0 : d->now.sel};
    u64 key = hash_bytes(&what, sizeof what, ASK_WORDS);
    d->text = out;
    Have k = have(d, ASK_WORDS, key);
    if (k == ASK) {
        Wire w = question(d, ASK_WORDS);
        w_int(&w, &which, WORDS_SELECTED, WORDS_ALL);
        if (ask(d, ASK_WORDS, key)) k = HAVE;
    }
    d->text = NULL;
    return k == HAVE;
}
static void html_words(Doc *d, int which, Buf *out) {
    Buf b = {0};
    if (words(d, which, &b) && b.n) {
        if (!quoted_html_ok(b.p, b.n, which == WORDS_CLIP)) lose(d->box, d);
        else {
            if (which == WORDS_CLIP) { // its numbers are those of the box, which may be ahead of what is shown
                hang(d, d->url_of.v, d->url_of.n);
                clip_pictures(&d->easel, &b);
                hang(d, d->show_of.v, d->show_of.n);
            }
            buf_add(out, b.p, b.n);
        }
    }
    buf_free(&b);
}
void doc_selection_text(Doc *d, Buf *out) { words(d, WORDS_SELECTED, out); }
void doc_selection_html(Doc *d, Buf *out) { html_words(d, WORDS_HTML, out); }
void doc_selection_clip(Doc *d, Buf *out) { html_words(d, WORDS_CLIP, out); }
void doc_plain(Doc *d, Buf *out) { words(d, WORDS_ALL, out); }

// ── Finding ─────────────────────────────────────────────────────
int doc_find(Doc *d, const char *needle) {
    if (doc_lost(d)) return 0;
    if (!needle) needle = "";
    int n = (int)MIN(strlen(needle), (size_t)1 << 16);
    u64 key = hash_bytes(needle, (size_t)n, d->now.build + 1);
    #define FOUND (d->found_known && d->find_key == key)
    if (!FOUND && ready(d) && !FOUND) {
        Wire w = question(d, ASK_FIND);
        w_text(&w, &needle, &n, 1 << 16);
        d->find_key = key, d->found_known = false;
        ask(d, ASK_FIND, 0);
    }
    return FOUND && !doc_lost(d) ? d->found : 0;
    #undef FOUND
}
bool doc_find_goto(Doc *d, int index, Rect *where) {
    if (doc_lost(d) || !d->laid || d->stale) return false;
    #define WENT (d->has_went && d->went == index)
    if (!WENT && ready(d) && !WENT) {
        Wire w = question(d, ASK_GOTO);
        w_int(&w, &index, INT32_MIN, INT32_MAX);
        d->ask_what = index;
        ask(d, ASK_GOTO, 0);
    }
    if (!WENT || doc_lost(d)) return false;
    #undef WENT
    if (where && d->went_ok) *where = d->went_at;
    return d->went_ok;
}

// ── HTML on its own ─────────────────────────────────────────────
static bool job(bool clean, const char *html, size_t n, Buf *out) { // any thread
    Buf b = {0};
    double seconds = gettid() == getpid() && !patient ? HOLD_JOB : END;
    bool ok = calls->job(clean, html, MIN(n, (size_t)WIRE_TEXT), seconds, &b) && b.n && b.p[0] == 1 && b.n <= WIRE_TEXT * 2u;
    ok = ok && utf8_good(b.p + 1, b.n - 1) && (!clean || quoted_html_ok(b.p + 1, b.n - 1, false));
    if (ok) buf_add(out, b.p + 1, b.n - 1);
    else log_msg("some HTML was not read: its box died, took too long or made no sense");
    buf_free(&b);
    return ok;
}
bool html_sanitize(const char *html, size_t n, Buf *out) { return job(true, html, n, out); }
bool html_to_text(const char *html, size_t n, Buf *out) { return job(false, html, n, out); }
