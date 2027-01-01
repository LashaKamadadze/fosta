// What a letter needs before it can be shown: its body as a document, the
// pictures in it, its files, what its signature says, and whether something
// about it is wrong.
#include "app/reader.h"
#include "sys/box.h"
#include "app/shell.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "pim/mime_code.h"
#include "net/net.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
void dumps_as_before(pid_t child); // sys/nodump.c

// ── Workers ─────────────────────────────────────────────────────
typedef struct Work { struct Work *next; WorkFn run, done; void *user; const void *dirs; } Work; // dirs: see dirs_stay
static pthread_mutex_t work_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_there = PTHREAD_COND_INITIALIZER;
static Work *work_first, *work_last;
static int work_threads, work_idle;

static void work_finish(void *p) {
    Work *w = p;
    w->done(w->user);
    free(w);
}

static void *work_loop(void *unused) {
    (void)unused;
    pthread_mutex_lock(&work_lock);
    for (;;) {
        work_idle++;
        while (!work_first) pthread_cond_wait(&work_there, &work_lock);
        work_idle--;
        Work *w = work_first;
        work_first = w->next;
        if (!work_first) work_last = NULL;
        pthread_mutex_unlock(&work_lock);
        dirs_stay(w->dirs);
        w->run(w->user);
        loop_post(work_finish, w);
        pthread_mutex_lock(&work_lock);
    }
    return NULL;
}

static bool thread_start(void *(*fn)(void *), void *arg) {
    pthread_t t;
    if (pthread_create(&t, NULL, fn, arg)) return false;
    pthread_detach(t);
    return true;
}

void work_post(WorkFn run, WorkFn done, void *user) {
    Work *w = xcalloc(1, sizeof *w);
    *w = (Work){.run = run, .done = done, .user = user, .dirs = dirs_here()};
    pthread_mutex_lock(&work_lock);
    if (work_last) work_last->next = w; else work_first = w;
    work_last = w;
    if (!work_idle && work_threads < 3 && thread_start(work_loop, NULL)) work_threads++;
    pthread_cond_signal(&work_there);
    pthread_mutex_unlock(&work_lock);
}

static void *alone_loop(void *p) {
    Work *w = p;
    w->run(w->user);
    loop_post(work_finish, w);
    return NULL;
}

// For work that may take minutes: a thread of its own
static void work_alone(WorkFn run, WorkFn done, void *user) {
    Work *w = xcalloc(1, sizeof *w);
    *w = (Work){.run = run, .done = done, .user = user};
    if (!thread_start(alone_loop, w)) alone_loop(w);
}

Halt *halt_use(Halt **h) {
    if (!*h) { *h = xcalloc(1, sizeof **h); (*h)->refs = 1; }
    (*h)->refs++;
    return *h;
}
void halt_drop(Halt *h) { if (h && !--h->refs) free(h); }
void halt_now(Halt **h) {
    if (*h) __atomic_store_n(&(*h)->on, true, __ATOMIC_RELAXED);
    halt_drop(*h);
    *h = NULL;
}

// ── Letters ─────────────────────────────────────────────────────
static Vec(Letter *) letters;
static u32 next_serial;

static void handed_begin(void);
Letter *letter_new(int email) {
    handed_begin();
    Letter *l = xcalloc(1, sizeof *l);
    l->pass.secret = l->code.secret = true;
    l->serial = ++next_serial;
    l->email = email;
    l->body_scale = 1;
    const Email *e = email_get(email);
    l->was_seen = !e || e->flags & (F_SEEN | F_DRAFT);
    vec_push(&letters, l);
    return l;
}

static void sec_free(CryptoResult *s) {
    if (!s) return;
    if (s->plain.p) wipe(s->plain.p, s->plain.n);
    buf_free(&s->plain);
    free(s);
}

static void security_free(Letter *l) {
    email_free(l->inner);
    mime_free(l->inner_mime);
    sec_free(l->sec);
    l->inner = NULL; l->inner_mime = NULL; l->sec = NULL;
}

void letter_free(Letter *l) {
    if (!l) return;
    for (int i = 0; i < letters.n; i++)
        if (letters.v[i] == l) { vec_del(&letters, i); break; }
    doc_free(l->doc);
    plain_free(l->words);
    if (l->invite) event_free(l->invite);
    halt_now(&l->halt);
    buf_free(&l->plain);
    for (LetterPic *p = l->pics, *next; p; p = next) {
        next = p->next;
        image_free(p->im);
        buf_free(&p->begin);
        free(p->url);
        free(p);
    }
    for (int i = 0; i < l->thumbs.n; i++) image_free(l->thumbs.v[i]);
    vec_free(&l->thumbs); vec_free(&l->thumb_state);
    security_free(l);
    buf_free(&l->source); buf_free(&l->answer);
    buf_free(&l->pass);
    buf_free(&l->code);
    free(l);
}

Letter *letter_find(u32 serial) {
    for (int i = 0; i < letters.n; i++)
        if (letters.v[i]->serial == serial) return letters.v[i];
    return NULL;
}

static Letter *letter_of_email(int email) {
    for (int i = 0; i < letters.n; i++)
        if (letters.v[i]->email == email) return letters.v[i];
    return NULL;
}

const Email *letter_mail(const Letter *l) { return l->inner && !l->outside ? l->inner : email_get(l->email); }

bool account_has(int account, const char *email) {
    const Account *a = account_get(account);
    if (!a || !email || !*email) return false;
    if (str_ieq(a->email, email)) return true;
    for (int k = 0; k < a->identities.n; k++) if (str_ieq(a->identities.v[k].email, email)) return true;
    return false;
}
bool reader_is_me(const char *email) {
    for (int i = 0; i < account_count(); i++) if (account_has(account_at(i)->id, email)) return true;
    return false;
}

// ── Addresses on the web ────────────────────────────────────────
bool host_of(const char *url, char *out, int n) {
    out[0] = 0;
    if (str_istarts(url, "http://")) url += 7;
    else if (str_istarts(url, "https://")) url += 8;
    else return false;
    int len = (int)strcspn(url, "/?#\\");
    for (int i = 0; i < len; i++)
        if (url[i] == '@') { url += i + 1; len -= i + 1; i = -1; }
    int k = 0;
    for (int i = 0; i < len && url[i] != ':' && k < n - 1; i++) out[k++] = url[i] >= 'A' && url[i] <= 'Z' ? (char)(url[i] + 32) : url[i];
    out[k] = 0;
    return k > 0;
}

void site_of(const char *host, char *out, int n) {
    static const char *const second[] = {"co", "com", "net", "org", "gov", "edu", "ac", "or", "ne", "go", "gob", "nom", "ltd", "plc", "me"};
    const char *dots[3] = {0};
    int found = 0;
    for (const char *p = host + strlen(host); p > host && found < 3; p--)
        if (p[-1] == '.' && *p) dots[found++] = p;
    const char *from = found >= 2 ? dots[1] : host;
    if (found >= 2 && strlen(dots[0]) == 2) {
        size_t len = strcspn(dots[1], ".");
        for (int i = 0; i < COUNT(second); i++)
            if (strlen(second[i]) == len && !strncmp(second[i], dots[1], len)) from = found == 3 ? dots[2] : host;
    }
    snprintf(out, (size_t)n, "%s", from);
}

// ── Pictures from the web ───────────────────────────────────────
void letter_allow_pictures(Letter *l, bool always) {
    const Email *e = email_get(l->email);
    l->pics_allowed = true;
    if (always && e && e->from.n) sender_allow(e->from.v[0].email, true);
    for (int i = 0; i < letters.n; i++) letters.v[i]->pics_changed = true;
    views_repaint();
}

bool letter_forged(const Email *e) { return e->dmarc == 2 || (e->spf == 2 && e->dkim == 2); }
// Nobody vouches for the sender although the server has looked: anybody could have written this name. A server that writes no results at all
// says nothing about it, and the person has decided
static bool unproven(const Email *e) { return e->judged && e->spf != 1 && e->dkim != 1 && e->dmarc != 1; }
static bool pictures_allowed(const Letter *l) {
    // Never in an encrypted letter, not even when asked for once: whoever changed it on its way could have the text sent to him (EFAIL)
    if (letter_sealed(l)) return false;
    if (l->pics_allowed) return true;
    const Email *e = email_get(l->email);
    if (!e || (e->flags & F_JUNK) || !e->from.n) return false;
    if (cfg.images == 1) return true;
    return !letter_forged(e) && !unproven(e) && sender_allowed(e->from.v[0].email); // the name of a friend is easily borrowed
}
// To be saved it is fetched once more: that is for one that is here already, or may be fetched
bool letter_picture_may(const Letter *l, const char *url) {
    if (!str_istarts(url, "http")) return true; // came with the letter
    for (const LetterPic *p = l->pics; p; p = p->next) if (p->im && str_eq(p->url, url)) return true;
    return pictures_allowed(l);
}

// ── Pictures in the text ────────────────────────────────────────
typedef struct { u32 serial; char *url; int thumb; Buf data; Image *im; ImageGot got; Halt *halt; } PicJob; // thumb: the file index, -1 for the text


// Each decoder stops by itself after a while, but a letter can bring hundreds of small files made to take long and to
// become large. Together they get five seconds of a processor, more only as far as the size of the files explains it
// (honest ones need about 65 ns for a byte, on a slow computer twice that), and as much memory as a very long letter with photographs needs
#define PICS_WORK 5000000000
#define PICS_BYTE 150
enum { PICS_HELD = 384 << 20 };

// A letter keeps the place of a picture free while it is made, so that nothing jumps when it comes (459). How large it will be is
// told by its first bytes, which only the box of the letter reads, or by the last time it was here
typedef struct { u64 key; int w, h; } PicSize;
static PicSize *size_of(u64 key) { static PicSize kept[4096]; return &kept[key % COUNT(kept)]; }
void pic_begins(Buf *b, const void *p, size_t n) { if (!b->n && n) buf_add(b, p, MIN(n, (size_t)PIC_BEGIN)); }
static void letter_begin(const char *url, DocBegin *b, void *user) {
    for (const LetterPic *p = ((Letter *)user)->pics; p; p = p->next) {
        if (!str_eq(p->url, url)) continue;
        const PicSize *s = size_of(p->key);
        if (p->key && s->key == p->key) b->w = s->w, b->h = s->h;
        b->p = p->begin.p, b->n = p->begin.n, b->most = PIC_MOST;
        return;
    }
}

static Image *pic_shrink(Image *im, int most, bool small) {
    if (im && im->frames > 1 && small) {
        Image *first = image_new(im->w, im->h);
        memcpy(first->px, im->px, (size_t)first->w * (size_t)first->h * 4);
        image_free(im);
        im = first;
    }
    if (!im || im->frames > 1) return im;
    float big = (float)(small ? MIN(im->w, im->h) : MAX(im->w, im->h)), k = (float)most / big;
    Image *less = big > (float)most ? image_scale(im, MAX(1, (int)((float)im->w * k)), MAX(1, (int)((float)im->h * k))) : NULL;
    if (!less) return im;
    image_free(im);
    return less;
}
Image *halt_image(Halt *h, const Buf *data, int most, bool small, ImageGot *got) {
    ImageGot unused;
    if (!got) got = &unused;
    *got = (ImageGot){.rounds = -1};
    if (h->worked > PICS_WORK || h->held >= PICS_HELD) return NULL;
    // One that is small on its shorter side may still be long: what is left of it is done here
    ImageAsk ask = {.stop = &h->on, .first = small, .most_w = small ? 0 : most, .most_h = small ? 0 : most, .most_area = small ? (i64)most * most * 16 : 0};
    Image *im = pic_shrink(image_foreign(data->p, data->n, &ask, got), most, small);
    h->worked += MAX((i64)(got->cpu * 1e9) - PICS_BYTE * (i64)data->n, 0);
    i64 bytes = im ? (i64)im->w * im->h * 4 * MAX(im->frames, 1) : 0;
    if ((h->held += bytes) <= PICS_HELD) return im;
    h->held -= bytes;
    image_free(im);
    return NULL;
}
int image_moves(UI *ui, const Image *im, Moving *m) {
    if (!im || im->frames < 2 || !im->delay_ms) return 0;
    m->frame = MIN(m->frame, im->frames - 1);
    if (ui->reduce_motion || !m->rounds) return m->frame;
#define SHOWS(k) (MAX(20, im->delay_ms[k]) / 1000.0)
    if (m->due < ui->now - 1) m->due = ui->now + SHOWS(m->frame); // new, or it was out of sight: on from where it stood
    while (ui->now >= m->due) {
        if (m->frame == im->frames - 1 && m->rounds > 0 && !--m->rounds) return m->frame;
        m->frame = (m->frame + 1) % im->frames;
        m->due += SHOWS(m->frame);
    }
#undef SHOWS
    ui_repaint_in(ui, m->due - ui->now);
    return m->frame;
}
static void pic_decode(void *user) {
    PicJob *j = user;
    j->im = halt_image(j->halt, &j->data, j->thumb >= 0 ? 192 : PIC_MOST, j->thumb >= 0, &j->got);
}
static void pic_ready(void *user) {
    PicJob *j = user;
    Letter *l = letter_find(j->serial);
    if (l && j->thumb >= 0) {
        if (j->thumb < l->thumbs.n) { l->thumbs.v[j->thumb] = j->im; l->thumb_state.v[j->thumb] = 2; j->im = NULL; }
    } else if (l) {
        for (LetterPic *p = l->pics; p; p = p->next)
            if (p->state == PIC_WAIT && str_eq(p->url, j->url)) {
                p->im = j->im;
                p->move.rounds = j->got.rounds;
                p->state = j->im ? PIC_READY : PIC_BROKEN;
                if (p->key && j->im) *size_of(p->key) = (PicSize){p->key, j->im->w, j->im->h};
                buf_free(&p->begin);
                j->im = NULL;
                l->pics_changed = true;
                break;
            }
    }
    image_free(j->im);
    halt_drop(j->halt);
    buf_free(&j->data);
    free(j->url);
    free(j);
    views_repaint();
}

static void pic_data(const void *data, size_t n, const char *err, void *user) {
    PicJob *j = user;
    if (err || !data) { pic_ready(j); return; }
    Letter *l = j->thumb < 0 ? letter_find(j->serial) : NULL;
    for (LetterPic *p = l ? l->pics : NULL; p; p = p->next) if (p->state == PIC_WAIT && str_eq(p->url, j->url)) pic_begins(&p->begin, data, n);
    buf_add(&j->data, data, n);
    work_post(pic_decode, pic_ready, j);
}

void data_url_bytes(const char *url, Buf *out) {
    const char *comma = strchr(url, ',');
    if (!comma) return;
    bool b64 = false;
    for (const char *p = url; p + 7 <= comma; p++)
        if (!strncasecmp(p, ";base64", 7)) b64 = true;
    if (b64) base64_decode(comma + 1, strlen(comma + 1), out);
    else url_decode(out, comma + 1, strlen(comma + 1));
}

static int file_by_cid(const Email *e, const char *cid) {
    size_t n = strlen(cid);
    for (int i = 0; e && i < e->files.n; i++) {
        const char *c = e->files.v[i].cid;
        if (!c) continue;
        if (*c == '<') c++;
        size_t cn = strcspn(c, ">");
        if (cn == n && !strncasecmp(c, cid, n)) return i;
    }
    return -1;
}

static const Image *letter_image(const char *url, bool *pending, bool *blocked, void *user) {
    Letter *l = user;
    if (!url) return NULL;
    for (const LetterPic *p = l->pics; p; p = p->next)
        if (str_eq(p->url, url)) { *pending = p->state == PIC_WAIT; return p->im; }
    bool remote = str_istarts(url, "http://") || str_istarts(url, "https://");
    if (remote && !pictures_allowed(l)) { *blocked = true; return NULL; }
    if (!remote && !str_istarts(url, "cid:") && !str_istarts(url, "data:")) return NULL;
    int file = -1;
    if (str_istarts(url, "cid:")) {
        file = file_by_cid(letter_mail(l), url + 4);
        if (file < 0) return NULL;
    }
    LetterPic *p = xcalloc(1, sizeof *p);
    p->url = xstrdup(url);
    p->next = l->pics;
    l->pics = p;
    PicJob *j = xcalloc(1, sizeof *j);
    j->serial = l->serial; j->url = xstrdup(url); j->thumb = -1; j->halt = halt_use(&l->halt);
    *pending = true;
    const Attachment *a = file >= 0 ? &letter_mail(l)->files.v[file] : NULL;
    const Email *e = email_get(l->email);
    if (remote) p->key = hash_str(url) | 1, mail_remote(url, pic_data, j);
    else if (a) {
        const void *begin;
        size_t n;
        if (e && a->blob && !str_starts(a->blob, "part:")) { // the parts of an opened letter are here at once, and have the same names in every one
            p->key = hash_bytes(a->blob, strlen(a->blob), (u64)e->account + 1) | 1;
            if (mail_blob_begin(l->email, a->blob, &begin, &n)) pic_begins(&p->begin, begin, n);
        }
        file_data(l->email, file, pic_data, j);
    } else { data_url_bytes(url, &j->data); pic_begins(&p->begin, j->data.p, j->data.n); work_post(pic_decode, pic_ready, j); }
    return NULL; // even when it was there at once: the document hears of it before the next layout
}

static int letter_frame(const Image *im, void *user) {
    for (LetterPic *p = ((Letter *)user)->pics; p; p = p->next) if (p->im == im) return image_moves(app.ui, im, &p->move);
    return 0;
}

void letter_thumb(Letter *l, int file) {
    const Email *e = letter_mail(l);
    if (!e || file >= e->files.n) return;
    while (l->thumbs.n < e->files.n) { vec_push(&l->thumbs, NULL); vec_push(&l->thumb_state, 0); }
    if (l->thumb_state.v[file]) return;
    const Attachment *a = &e->files.v[file];
    l->thumb_state.v[file] = 1;
    if (!a->type || !str_istarts(a->type, "image/") || a->size > 12u << 20) return;
    PicJob *j = xcalloc(1, sizeof *j);
    j->serial = l->serial; j->thumb = file; j->halt = halt_use(&l->halt);
    file_data(l->email, file, pic_data, j);
}

// ── Pictures that report back ───────────────────────────────────
static const struct { const char *host, *name; } known_trackers[] = {
    {"list-manage.com", "Mailchimp"}, {"mandrillapp.com", "Mailchimp"}, {"sendgrid.net", "SendGrid"}, {"mailgun.org", "Mailgun"},
    {"hubspotemail.net", "HubSpot"}, {"hubspot.com", "HubSpot"}, {"hs-analytics.net", "HubSpot"}, {"google-analytics.com", "Google Analytics"},
    {"doubleclick.net", "Google Ads"}, {"facebook.com", "Facebook"}, {"exacttarget.com", "Salesforce"}, {"salesforce.com", "Salesforce"},
    {"pardot.com", "Salesforce"}, {"mktotracking.com", "Marketo"}, {"marketo.com", "Marketo"}, {"klaviyomail.com", "Klaviyo"},
    {"sparkpostmail.com", "SparkPost"}, {"awstrack.me", "Amazon SES"}, {"createsend.com", "Campaign Monitor"},
    {"cmail19.com", "Campaign Monitor"}, {"cmail20.com", "Campaign Monitor"}, {"mailtrack.io", "Mailtrack"}, {"superhuman.com", "Superhuman"},
    {"yesware.com", "Yesware"}, {"customeriomail.com", "Customer.io"}, {"intercom-mail.com", "Intercom"}, {"mixpanel.com", "Mixpanel"},
    {"litmus.com", "Litmus"}, {"emltrk.com", "Litmus"}, {"convertkit-mail.com", "ConvertKit"}, {"substack.com", "Substack"},
    {"mailjet.com", "Mailjet"}, {"sendinblue.com", "Brevo"}, {"brevo.com", "Brevo"}, {"returnpath.net", "Validity"},
};

// Whose pictures report back: by name where we know it, else by the site they come from
static void find_trackers(Letter *l) {
    const char *url[64];
    l->trackers[0] = 0;
    l->tracker_n = doc_trackers(l->doc);
    int n = doc_tracker_urls(l->doc, url, COUNT(url)), named = 0;
    for (int i = 0; i < n && named < 3; i++) {
        char full[1024], host[256], site[256];
        snprintf(full, sizeof full, "%s%s", url[i] && str_starts(url[i], "//") ? "https:" : "", url[i] ? url[i] : "");
        if (!host_of(full, host, sizeof host)) continue;
        site_of(host, site, sizeof site);
        const char *name = site;
        for (int k = 0; k < COUNT(known_trackers); k++) if (str_eq(site, known_trackers[k].host)) name = known_trackers[k].name;
        if (strstr(l->trackers, name)) continue;
        size_t used = strlen(l->trackers);
        snprintf(l->trackers + used, sizeof l->trackers - used, "%s%s", used ? ", " : "", name);
        named++;
    }
}

// ── Warnings ────────────────────────────────────────────────────
// RFC 3492, the way back: "xn--pypal-4ve" as it is shown elsewhere
static void puny_decode(const char *s, size_t n, Buf *out) {
    u32 cp[64], at = 128, i = 0, bias = 72;
    const char *end = s + n, *dash = NULL; // the last one
    for (const char *p = s; p < end; p++) if (*p == '-') dash = p;
    int len = 0;
    if (dash) { for (const char *p = s; p < dash && len < 63; p++) cp[len++] = (u8)*p; s = dash + 1; }
    for (bool first = true; s < end && len < 63; first = false) {
        u32 was = i, w = 1;
        for (u32 k = 36;; k += 36) {
            if (s >= end) return;
            char c = *s++;
            u32 d = c >= 'a' && c <= 'z' ? (u32)(c - 'a') : c >= '0' && c <= '9' ? (u32)(c - '0') + 26 : 36, t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
            if (d > 35 || d > (0x7FFFFFFF - i) / w) return;
            i += d * w;
            if (d < t) break;
            if (w > 0x7FFFFFFF / (36 - t)) return;
            w *= 36 - t;
        }
        u32 delta = first ? (i - was) / 700 : (i - was) / 2, k = 0;
        delta += delta / (u32)(len + 1);
        for (; delta > 455; k += 36) delta /= 35;
        bias = k + 36 * delta / (delta + 38);
        at += i / (u32)(len + 1);
        i %= (u32)(len + 1);
        if (at > 0x10FFFF) return;
        memmove(cp + i + 1, cp + i, ((size_t)len - i) * sizeof *cp);
        cp[i++] = at;
        len++;
    }
    for (int k = 0; k < len; k++) buf_utf8(out, cp[k]);
}

// Letters of other alphabets that look like ours, as ours; the rest as it is
static void latin_look(const char *host, char *out, int n) {
    static const struct { u16 c; char l; } same[] = {{0x430, 'a'}, {0x435, 'e'}, {0x43E, 'o'}, {0x440, 'p'}, {0x441, 'c'}, {0x445, 'x'}, {0x443, 'y'}, {0x456, 'i'},
        {0x458, 'j'}, {0x455, 's'}, {0x501, 'd'}, {0x51B, 'q'}, {0x51D, 'w'}, {0x4BB, 'h'}, {0x4CF, 'l'}, {0x3BF, 'o'}, {0x3B1, 'a'}, {0x3BD, 'v'}, {0x3C1, 'p'}, {0x3B9, 'i'},
        {0x3BA, 'k'}, {0x3C5, 'u'}, {0x261, 'g'}, {0x131, 'i'}, {0x269, 'i'}, {0x251, 'a'}, {0x43A, 'k'}, {0x432, 'b'}, {0x43C, 'm'}, {0x43D, 'h'}, {0x442, 't'}, {0x1E37, 'l'}};
    Buf wide = {0};
    for (const char *s = host; *s;) {
        size_t k = strcspn(s, ".");
        if (k > 4 && !strncasecmp(s, "xn--", 4)) puny_decode(s + 4, k - 4, &wide); else buf_add(&wide, s, k);
        s += k;
        if (*s) buf_ch(&wide, *s++);
    }
    int k = 0;
    for (const char *s = wide.p ? wide.p : "", *end = s + wide.n; s < end && k < n - 5;) {
        u32 c = cp_lower(utf8_next(&s, end));
        for (int i = 0; i < COUNT(same); i++) if (same[i].c == c) c = (u8)same[i].l;
        k += utf8_put(out + k, c);
    }
    out[k] = 0;
    buf_free(&wide);
}

// Letters that pass for one another at a glance
static void skeleton(const char *host, char *out, int n) {
    char seen[256];
    latin_look(host, seen, sizeof seen);
    int k = 0;
    for (const char *s = seen; *s && k < n - 1; s++) {
        if (s[0] == 'r' && s[1] == 'n') { out[k++] = 'm'; s++; }
        else if (s[0] == 'v' && s[1] == 'v') { out[k++] = 'w'; s++; }
        else out[k++] = *s == '0' ? 'o' : *s == '1' || *s == 'i' ? 'l' : *s == '5' ? 's' : *s;
    }
    out[k] = 0;
}

static bool one_edit(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    if (n > m) return one_edit(b, a);
    if (m - n > 1 || n < 6) return false;
    size_t i = 0;
    while (i < n && a[i] == b[i]) i++;
    if (n == m && i + 1 < n && a[i] == b[i + 1] && a[i + 1] == b[i] && !strcmp(a + i + 2, b + i + 2)) return true;
    return n == m ? i < n && !strcmp(a + i + 1, b + i + 1) : !strcmp(a + i, b + i + 1);
}

static bool passes_for(const char *site, const char *look, const char *real, const char *real_look) { // look: their skeletons
    return *real && !str_ieq(site, real) && (str_eq(look, real_look) || one_edit(site, real));
}
static bool imitates(const char *site, const char *real) {
    char a[256], b[256];
    skeleton(site, a, sizeof a);
    skeleton(real, b, sizeof b);
    return passes_for(site, a, real, b);
}

// "paypal.com.evil.net": a good name in front of the one that counts
static bool in_front(const char *host, const char *real) {
    size_t n = strlen(real);
    if (n < 5 || !strchr(real, '.')) return false;
    const char *s = str_ifind(host, real);
    return s && (s == host || s[-1] == '.') && s[n] == '.';
}

// Whether the name shown for a sender holds an address of another site than his own
static bool other_address(const char *name, const char *site) {
    for (const char *s = name, *end = name ? name + strlen(name) : NULL; s && s < end;) {
        u32 c = utf8_next(&s, end);
        if (c != '@' && c != 0xFF20 && c != 0xFE6B) continue; // the wide and the small one look the same
        char host[256], other[256];
        snprintf(host, sizeof host, "%.*s", (int)MIN(strcspn(s, " <>()[]\"',;"), sizeof host - 1), s);
        if (!strchr(host, '.')) continue;
        site_of(host, other, sizeof other);
        if (!str_ieq(other, site)) return true;
    }
    return false;
}

static bool known_sender(const char *email, int letter) { // letter: the one that is looked at
    if (contact_by_email(email)) return true;
    Addr a[8];
    int n = contact_complete(email, a, COUNT(a));
    for (int i = 0; i < n; i++)
        if (str_ieq(a[i].email, email)) return true;
    char term[400];
    snprintf(term, sizeof term, "from:%s", email);
    Query q = {.box = SMART_ALL_MAIL, .search = term};
    List l = mail_list(&q);
    for (int i = 0; i < MIN(l.n, 500); i++) { // the search finds addresses that only look alike as well
        const Email *e = l.v[i] != letter ? email_get(l.v[i]) : NULL;
        if (e && e->from.n && str_ieq(e->from.v[0].email, email)) return true;
    }
    return false;
}

// Marks that nobody sees; those that turn the direction of writing can make "exe" look like "pdf"
static bool unseen(u32 c) {
    return c < 32 || c == 127 || (c >= 0x80 && c < 0xA0) || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || c == 0xFFFD;
}

// Words of a stranger inside of a sentence of ours: on one line, and never so long that they push out what we say
enum { BRIEF = 100 };
static const char *brief(char out[BRIEF], const char *s) {
    int k = 0;
    for (const char *end = s ? s + strlen(s) : s; s < end;) {
        u32 c = utf8_next(&s, end);
        if (cp_is_space(c) || (c < 32 && c)) { if (k && out[k - 1] != ' ') out[k++] = ' '; }
        else if (!unseen(c)) k += utf8_put(out + k, c);
        if (k > BRIEF - 12) { k += snprintf(out + k, 4, "…"); break; }
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
    return out;
}

// An address: what is too long goes out of its middle, for who it really is stands at the end
static const char *brief_address(char out[BRIEF], const char *email) {
    enum { HEAD = 28, TAIL = 66 }; // a name in the DNS has up to 63 bytes between two dots
    Buf clean = {0};
    for (const char *s = email ? email : "", *end = s + strlen(s); s < end;) {
        u32 c = utf8_next(&s, end);
        if (!unseen(c)) buf_utf8(&clean, c);
    }
    const char *s = clean.p ? clean.p : "";
    int n = (int)clean.n, head = 0, tail = n;
    if (n < BRIEF) snprintf(out, BRIEF, "%s", s);
    else {
        for (int at; (at = utf8_after(s, n, head)) > head && at <= HEAD;) head = at;
        for (int at; tail > 0 && n - (at = utf8_prev(s, tail)) <= TAIL;) tail = at;
        snprintf(out, BRIEF, "%.*s…%s", head, s, s + tail);
    }
    buf_free(&clean);
    return out;
}

// A receipt goes where the letter asks for it (receipt_send in mail/draft.c), and that need not be its sender. NULL: it is, or the head is not here
const char *letter_receipt_to(const Letter *l) { // valid until the next call
    static char who[BRIEF];
    const Email *e = email_get(l->email);
    char *want = e && e->headers ? mime_header(e->headers, "Disposition-Notification-To", true) : NULL;
    Addrs to = {0};
    addrs_parse(want, &to);
    const bool other = to.n && !(e->from.n && str_ieq(to.v[0].email, e->from.v[0].email));
    if (other) brief_address(who, to.v[0].email);
    addrs_free(&to);
    free(want);
    return other ? who : NULL;
}

// The sites and the names of the contacts, each of them once: a letter from a stranger is held against all of them. at: whose it is, the first one in the list
typedef struct { u64 key; int at; } Name;
typedef struct { char *site, *look; int at; } Site;
static struct { u64 stamp; Vec(Site) sites; Vec(Name) names; } familiar;
static u64 name_key(const char *s) { u64 h = 1; for (; *s; s++) h = (h ^ (u8)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 0x100000001b3u; return h; }
static int by_name_key(const void *a, const void *b) { const Name *x = a, *y = b; return x->key != y->key ? x->key < y->key ? -1 : 1 : x->at - y->at; }
static int by_site(const void *a, const void *b) { const Site *x = a, *y = b; const int d = strcmp(x->site, y->site); return d ? d : x->at - y->at; }
static void familiar_update(void) {
    if (familiar.stamp == contacts_stamp() && familiar.stamp) return;
    familiar.stamp = contacts_stamp();
    for (int i = 0; i < familiar.sites.n; i++) free(familiar.sites.v[i].site), free(familiar.sites.v[i].look);
    familiar.sites.n = familiar.names.n = 0;
    Vec(Site) all = {0};
    for (int i = 0, n = contact_count(); i < n; i++) {
        const Contact *c = contact_at(i);
        char site[256];
        if (!c->emails.n) continue;
        site_of(domain_of(c->emails.v[0].value), site, sizeof site);
        if (!all.n || !str_eq(all.v[all.n - 1].site, site)) vec_push(&all, ((Site){.site = xstrdup(site), .at = i})); // many have the one of those before them
        if (c->name && *c->name) vec_push(&familiar.names, ((Name){name_key(c->name), i}));
    }
    if (all.n) qsort(all.v, (size_t)all.n, sizeof *all.v, by_site);
    if (familiar.names.n) qsort(familiar.names.v, (size_t)familiar.names.n, sizeof *familiar.names.v, by_name_key);
    for (int i = 0; i < all.n; i++) {
        if (i && str_eq(all.v[i].site, familiar.sites.v[familiar.sites.n - 1].site)) { free(all.v[i].site); continue; }
        char look[256];
        skeleton(all.v[i].site, look, sizeof look);
        all.v[i].look = xstrdup(look);
        vec_push(&familiar.sites, all.v[i]);
    }
    vec_free(&all);
}
// Whom among the contacts this sender could be taken for, though he is not there: the first one, or NULL. by_name: he has his very name
static const Contact *taken_for(const Addr *from, const char *site, bool *by_name) {
    char look[256], other[256];
    int first = -1;
    familiar_update();
    skeleton(site, look, sizeof look);
    for (int i = 0; i < familiar.sites.n; i++) {
        const Site *s = &familiar.sites.v[i];
        if ((first < 0 || s->at < first) && (passes_for(site, look, s->site, s->look) || in_front(domain_of(from->email), s->site))) first = s->at;
    }
    const u64 key = from->name && *from->name ? name_key(from->name) : 0;
    int lo = 0, hi = key ? familiar.names.n : 0;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (familiar.names.v[mid].key < key) lo = mid + 1; else hi = mid; }
    for (; key && lo < familiar.names.n && familiar.names.v[lo].key == key; lo++) {
        const int at = familiar.names.v[lo].at;
        const Contact *c = contact_at(at);
        site_of(domain_of(c->emails.v[0].value), other, sizeof other);
        if (!str_ieq(c->name, from->name) || str_ieq(other, site)) continue;
        *by_name = first < 0 || at <= first;
        return *by_name ? c : contact_at(first);
    }
    *by_name = false;
    return first < 0 ? NULL : contact_at(first);
}

static void warn(Letter *l, Warning w, const char *fmt, ...) PRINTF(3, 4);
static void warn(Letter *l, Warning w, const char *fmt, ...) {
    if (w <= l->warning) return;
    l->warning = w;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l->warn_text, sizeof l->warn_text, fmt, ap);
    va_end(ap);
}

void letter_check(Letter *l) {
    static const char *const often[] = {"paypal.com", "apple.com", "google.com", "microsoft.com", "amazon.com", "netflix.com", "facebook.com",
                                        "instagram.com", "linkedin.com", "github.com", "dhl.com", "tbcbank.ge", "bankofgeorgia.ge"};
    const Email *e = email_get(l->email), *body = letter_mail(l);
    if (l->checked || !e || !body) return;
    bool late = false;
    if (l->doc) {
        doc_trackers(l->doc);
        doc_deceptive(l->doc, &(DocHit){0});
        late = doc_waits(l->doc); // not known is not the same as none: once more when it is
        if (late && l->known_key == l->doc_key) return; // and what was found in it before holds until then
        find_trackers(l);
        l->known_key = late ? 0 : l->doc_key;
    }
    l->checked = !late;
    l->warning = WARN_NONE;
    if (!e->from.n || reader_is_me(e->from.v[0].email)) return;
    const Addr *from = &e->from.v[0];
    char site[256], other[256], example[600] = "", name[BRIEF], address[BRIEF], second[BRIEF], both[2 * BRIEF + 4];
    brief(name, from->name);
    brief_address(address, from->email);
    snprintf(both, sizeof both, *name && !str_eq(name, address) ? "%s (%s)" : "%s%s", name, *name && str_eq(name, address) ? "" : address);
    site_of(domain_of(from->email), site, sizeof site);

    DocHit lie = {0};
    if ((l->link_warnings = l->doc ? doc_deceptive(l->doc, &lie) : 0)) {
        char shown[BRIEF], goes[256];
        if (!host_of(lie.href, goes, sizeof goes)) snprintf(goes, sizeof goes, "%.200s", lie.href);
        snprintf(example, sizeof example, tr("One says %s and goes to %s."), brief(shown, lie.text), goes);
    }
    if (letter_forged(e))
        warn(l, WARN_AUTH, tr("This letter may be forged. It says it is from %s, but the checks that prove where a letter comes from have failed. Do not open links or files in it unless you expected it."), both);
    if (other_address(from->name, site)) warn(l, WARN_NAME, tr("The sender calls itself “%s”, but the letter comes from %s."), name, address);
    const Contact *known = contact_by_email(from->email);
    bool by_name = false;
    const Contact *like = known ? NULL : taken_for(from, site, &by_name);
    if (like) {
        site_of(domain_of(like->emails.v[0].value), other, sizeof other);
        if (by_name) warn(l, WARN_LOOKALIKE, tr("This may not be the %s in your contacts, who writes from %s. This letter comes from %s."), name, brief_address(second, like->emails.v[0].value), address);
        else warn(l, WARN_LOOKALIKE, tr("%s looks like %s, but is another address."), site, other);
    }
    for (int i = 0; !known && i < COUNT(often); i++)
        if (imitates(site, often[i]) || in_front(domain_of(from->email), often[i])) warn(l, WARN_LOOKALIKE, tr("%s looks like %s, but is another address."), site, often[i]);
    if (l->link_warnings)
        warn(l, WARN_LINKS, tr("Some links in this letter do not go where they say. %s"), example);
    if (e->flags & (F_BULK | F_NOTICE | F_JUNK) || e->list_id || l->warning >= WARN_LINKS || known || known_sender(from->email, l->email)) return;
    if (e->reply_to.n && e->reply_to.v[0].email) {
        site_of(domain_of(e->reply_to.v[0].email), other, sizeof other);
        if (!str_ieq(other, site))
            warn(l, WARN_REPLY_TO, tr("You have not heard from this sender before, and answers would go to another address: %s."), brief_address(second, e->reply_to.v[0].email));
    }
    warn(l, WARN_FIRST, tr("This is the first letter from %s."), address);
}

// ── Signed and encrypted ────────────────────────────────────────
bool letter_sealed(const Letter *l) {
    const Email *e = email_get(l->email);
    return (l->sec && l->sec->encrypted) || (e && e->flags & F_ENCRYPTED);
}
// The calendar only knows what the server sees. Beside an opened letter that would be something from outside of what was protected
bool letter_said(const Letter *l) { return l->invite && str_ieq(l->invite_method, "REPLY"); }
bool letter_card(const Letter *l) { return l->invite && (!letter_said(l) || event_said(l->invite, &(GuestSaid){0})) && (!l->inner || l->outside || !(l->wrapped || l->sec->encrypted)); }
bool letter_opened(int email) {
    const Letter *l = letter_of_email(email);
    return l && l->inner && !l->outside && l->sec->encrypted;
}
bool letter_locked(const Letter *l) { return l->sec && l->sec->encrypted && !l->sec->decrypted && !l->wrapped; }

// Any other error cannot be helped by typing something
bool seal_wants_pass(const CryptoResult *s) {
    return s->encrypted && !s->decrypted && (s->why == WHY_PASS_NEEDED || s->why == WHY_PASS_WRONG);
}

// The signature fits, and the certificate leads to a root. Is it still good? Only what lists_mean calls clear is; with OpenPGP the owner says it himself in his key.
// One that was withdrawn and counts all the same (smime_list_judge) is as good as what is known of those above it. In the demo nobody looks
static Seal seal_good(const CryptoResult *s) {
    if (!s->by_certificate || app.demo) return SEAL_GOOD;
    if (s->list.coming) return SEAL_CHECKING;
    const ListsMean m = lists_mean(&s->list);
    return m == LISTS_CLEAR || (m == LISTS_GONE && !s->list.unsure) ? SEAL_GOOD : m == LISTS_WAIT ? SEAL_CHECKING : SEAL_UNCHECKED;
}
Seal seal_of(const CryptoResult *s) {
    switch (s->sig) {
    case SIG_NONE: return SEAL_NONE;
    case SIG_GOOD: return seal_good(s);
    case SIG_BAD: return SEAL_BROKEN;
    case SIG_UNKNOWN_KEY: case SIG_EXPIRED: return SEAL_UNCHECKED;
    case SIG_UNTRUSTED: break;
    }
    if (s->why == WHY_OTHER_ADDRESS) return SEAL_STRANGER;
    return s->why == WHY_UNCONFIRMED ? SEAL_UNCHECKED : SEAL_DOUBTFUL; // a key that came with the letters is no alarm
}

// An issuer's list has come, or has not
void letters_look_again(void) { for (int i = 0; i < letters.n; i++) if (letters.v[i]->sec) smime_look_again(letters.v[i]->sec); }

typedef struct { u32 serial; int email; Buf source, pass; char *headers; CryptoResult *sec; Mime *mime; Email *inner; bool smime, wrapped, lost; u32 flags; char winmail_mark[40]; } SealJob; // flags: of the letter; lost: a box died on it

static bool is_smime(const Mime *m) {
    return (m->type && str_ifind(m->type, "pkcs7")) || (m->protocol && str_ifind(m->protocol, "pkcs7"));
}

static bool is_part(const Mime *m, const char *type) { return m && m->type && str_ieq(m->type, type); }
static bool is_blank(const Mime *m) { // a gateway leaves such a part behind where it has taken something out
    if (m->child || !m->type || !str_istarts(m->type, "text/")) return false;
    Buf words = {0};
    if (is_part(m, "text/html")) html_words(m->body.p ? m->body.p : "", m->body.n, &words); else buf_add(&words, m->body.p ? m->body.p : "", m->body.n);
    bool blank = true;
    for (size_t i = 0; i < words.n; i++) blank &= (u8)words.p[i] <= ' ';
    buf_free(&words);
    return blank;
}
static bool is_p7m(const Mime *m) { return is_part(m, "application/octet-stream") && m->name && (str_ends(m->name, ".p7m") || str_ends(m->name, ".P7M")); } // from a gateway that does not know the kind
static bool is_sealed(const Mime *m) { // encrypted, or a kind that only shows once it is opened
    if (is_part(m, "multipart/encrypted") || is_part(m, "application/pkcs7-mime") || is_part(m, "application/x-pkcs7-mime")) return true;
    return is_p7m(m) || (is_part(m, "text/plain") && m->body.n && memmem(m->body.p, m->body.n, "-----BEGIN PGP MESSAGE-----", 27));
}
// The protected part of a letter that somebody has put something around, one level deep; *more: there is something
// beside it. NULL: it is not wrapped
static const Mime *wrapped_part(const Mime *m, bool *more) {
    if (!m || !m->type || !str_istarts(m->type, "multipart/") || is_part(m, "multipart/encrypted") || is_part(m, "multipart/signed") || is_part(m, "multipart/alternative")) return NULL;
    const Mime *found = NULL;
    bool exchange = false; // which turns multipart/encrypted into mixed: pgp_open knows that, it has two parts
    int others = 0;
    for (const Mime *c = m->child; c; c = c->next) {
        if (!found && is_part(c, "application/pgp-encrypted") && c->next) { found = m; exchange = true; c = c->next; }
        else if (!found && is_sealed(c) && !is_part(c, "text/plain")) found = c;
        else if (!is_blank(c)) others++;
    }
    if (found) *more = others > 0;
    return exchange ? m : found;
}
static void seal_open(const Mime *m, char *headers, const char *pass, CryptoResult *r, bool *smime) {
    Mime part = *m;
    part.headers = headers; // of the whole letter: whoever signed it is compared with its sender
    *smime = is_smime(&part) || is_p7m(m);
    if (*smime) smime_open(&part, pass, r);
    else pgp_open(&part, pass, r);
}
static void seal_clear(CryptoResult *r) { if (r->plain.p) wipe(r->plain.p, r->plain.n); buf_free(&r->plain); }

// Signed on the outside, by the sender or by a gateway, and encrypted within: the second layer, unless pim has seen to it
static bool seal_open_inside(const Mime *top, const char *pass, CryptoResult *r, bool *smime, bool *more) { // false: lost
    if (r->encrypted || r->sig == SIG_NONE || !r->plain.n) return true;
    Mime *in = mime_foreign(r->plain.p, r->plain.n, NULL);
    if (!in) return false;
    bool kind = false, beside = false;
    const Mime *part = is_sealed(in) ? in : wrapped_part(in, &beside);
    CryptoResult s = {0};
    if (part) seal_open(part, top->headers, pass, &s, &kind);
    mime_free(in);
    if (!s.encrypted) { seal_clear(&s); return true; }
    if (s.decrypted && s.sig == SIG_NONE) { // what is known of the signer stands on the outside
        s.sig = r->sig;
        memcpy(s.signer, r->signer, sizeof s.signer);
        memcpy(s.fingerprint, r->fingerprint, sizeof s.fingerprint);
        s.list = r->list, s.by_certificate = r->by_certificate, s.signed_at = r->signed_at;
        if (!s.error[0]) { memcpy(s.error, r->error, sizeof s.error); s.why = r->why; }
    }
    seal_clear(r);
    *r = s;
    *smime = kind;
    *more |= beside;
    return true;
}
// A box died on some layer of it. What was found out about the others is dropped: under a verdict only that may stand which was checked
static void seal_lost(SealJob *j) {
    CryptoResult *r = j->sec;
    bool encrypted = r->encrypted || j->flags & F_ENCRYPTED;
    seal_clear(r);
    *r = (CryptoResult){.encrypted = encrypted};
    snprintf(r->error, sizeof r->error, "%s", !encrypted && j->flags & F_SIGNED && !box_none() ? tr("The signature could not be checked") : lost_letter());
    j->wrapped = false;
    j->lost = true;
}

// ── What only Outlook reads: winmail.dat ────────────────────────
static bool is_winmail(const char *type, const char *name) { return mail_held(type, name, NULL, 0) == HOLDS_TNEF; }
static bool has_winmail(const Email *e) { // or may have: then its letter is fetched, and the bytes say it
    for (int i = 0; i < e->files.n; i++) { const MailHeld is = mail_held(e->files.v[i].type, e->files.v[i].name, NULL, 0); if (is == HOLDS_TNEF || is == HOLDS_MAYBE) return true; }
    return false;
}
static const Mime *winmail_part(const Mime *m, const Mime **words) { // the first one, and the text that stands before it
    const Mime *before = NULL;
    for (; m; before = m, m = m->next) {
        if (!m->child && m->body.n && mail_held(m->type, m->name, m->body.p, m->body.n) == HOLDS_TNEF) { *words = before && !before->child && str_istarts(before->type, "text/") ? before : NULL; return m; }
        const Mime *in = is_part(m, "message/rfc822") ? NULL : winmail_part(m->child, words);
        if (in) return in;
    }
    return NULL;
}
// What is in it takes its place in the letter, beside the words that were there for everybody else; and that letter is read like any other. The file itself goes only when there is
// nothing in it that the letter now lacks
static void winmail_open(const char *headers, const Mime *top, Mime **m, Email **mail, char mark[40]) { // mark: of the part that holds what was in it. By that it is found again, so it is one that stands nowhere in the letter
    const Mime *words = NULL, *part = winmail_part(top, &words);
    size_t n;
    const char *all = mime_own(top, &n);
    Buf in = {0}, whole = {0};
    if (!part || !all || part->raw < all || part->raw + part->raw_n > all + n) return;
    if (words && (words->raw < all || words->raw > part->raw)) words = NULL;
    Buf beside = {0};
    if (words && is_part(words, "text/plain") && words->body.n) charset_to_utf8(words->charset ? words->charset : "utf-8", words->body.p, words->body.n, &beside); // of any other kind they are not compared: then what is in winmail.dat is kept as well
    const OutlookRead read = outlook_foreign(part->body.p, part->body.n, headers ? headers : "", words ? beside.p ? beside.p : "" : NULL, &in);
    buf_free(&beside);
    if (read != OUTLOOK_NOT) {
        do {
            u64 chance[2];
            random_bytes(chance, sizeof chance);
            snprintf(mark, 40, "=_w%016llx%016llx", (unsigned long long)chance[0], (unsigned long long)chance[1]);
        } while (memmem(all, n, mark, strlen(mark)) || memmem(in.p, in.n, mark, strlen(mark)));
        const char *from = words ? words->raw : part->raw;
        if (part != top) buf_add(&whole, all, (size_t)(from - all));
        buf_fmt(&whole, "Content-Type: multipart/mixed; boundary=\"%s\"\r\n\r\n--%s\r\n", mark, mark);
        if (words) {
            buf_fmt(&whole, "Content-Type: multipart/alternative; boundary=\"%sa\"\r\n\r\n--%sa\r\n", mark, mark);
            buf_add(&whole, words->raw, words->raw_n);
            buf_fmt(&whole, "\r\n--%sa\r\n", mark);
        }
        buf_add(&whole, in.p, in.n);
        if (words) buf_fmt(&whole, "\r\n--%sa--\r\n", mark);
        if (read == OUTLOOK_SOME) buf_fmt(&whole, "\r\n--%s\r\n", mark), buf_add(&whole, part->raw, part->raw_n);
        buf_fmt(&whole, "\r\n--%s--\r\n", mark);
        if (part != top) buf_add(&whole, part->raw + part->raw_n, (size_t)(all + n - part->raw) - part->raw_n);
        Email *e = NULL;
        Mime *is = mime_foreign(whole.p, whole.n, &e);
        if (is && e) { Mime *old = *m; Email *was = *mail; *m = is, *mail = e; mime_free(old), email_free(was); }
        else mime_free(is), email_free(e);
    }
    buf_free(&in), buf_free(&whole);
}
static bool holds(const Mime *m, const Mime *part) { for (; m; m = m->next) if (m == part || holds(m->child, part)) return true; return false; }
static const Mime *unpacked(const Mime *m, const char *mark) { // what winmail_open has put in
    for (; m && *mark; m = m->next) {
        if (m->boundary && !strcmp(m->boundary, mark)) return m;
        const Mime *in = unpacked(m->child, mark);
        if (in) return in;
    }
    return NULL;
}
static bool out_of_winmail(const Letter *l, const Attachment *a) { // one of the files of the opened letter
    const Mime *from = l->winmail && l->inner ? unpacked(l->inner_mime, l->winmail_mark) : NULL, *m = from && a->blob ? mime_part(l->inner_mime, atoi(a->blob + 5)) : NULL;
    return m && holds(from->child, m);
}

void letter_unpacked_along(int email, Draft *d) { // whoever gets it need not have Outlook: what was in winmail.dat goes along instead of it, or beside it if there is more in it
    const Letter *l = letter_of_email(email);
    const Mime *from = l && l->winmail && l->inner ? unpacked(l->inner_mime, l->winmail_mark) : NULL;
    if (!from) return;
    int left = 0; // one that could not be read, or not all of it, is still among the files
    for (int i = 0; i < l->inner->files.n; i++) left += is_winmail(l->inner->files.v[i].type, l->inner->files.v[i].name);
    for (int i = 0; i < d->files.n && !left; i++) {
        OutFile *f = &d->files.v[i];
        if (!is_winmail(f->type, f->name)) continue;
        free(f->name), free(f->type), free(f->cid), free(f->blob);
        vec_del(&d->files, i);
        break;
    }
    for (int i = 0; i < l->inner->files.n; i++) { // what stood beside it is on the server and goes along from there, whatever it is called
        const Attachment *a = &l->inner->files.v[i];
        if (!out_of_winmail(l, a) || is_winmail(a->type, a->name)) continue;
        const Mime *m = mime_part(l->inner_mime, atoi(a->blob + 5));
        OutFile f = {.name = xstrdup(a->name ? a->name : ""), .type = a->type ? xstrdup(a->type) : NULL, .size = m->body.n};
        buf_add(&f.data, m->body.p ? m->body.p : "", m->body.n);
        vec_push(&d->files, f);
    }
}

static void seal_run(void *user) { // on a worker: a passphrase alone costs a third of a second
    SealJob *j = user;
    CryptoResult *r = j->sec = xcalloc(1, sizeof *j->sec);
    if (j->headers) pgp_autocrypt_seen(j->headers); // first, so that the key it brings along is known when its signature is looked at
    Mime *m = mime_foreign(j->source.p ? j->source.p : "", j->source.n, NULL);
    if (!m) { seal_lost(j); return; }
    const char *pass = j->pass.n ? j->pass.p : NULL;
    const Mime *part = wrapped_part(m, &j->wrapped);
    seal_open(part ? part : m, m->headers, pass, r, &j->smime);
    bool whole = seal_open_inside(m, pass, r, &j->smime, &j->wrapped);
    if (!whole) { mime_free(m); seal_lost(j); return; }
    j->wrapped &= r->encrypted || r->sig != SIG_NONE;
    // The server took the letter apart in its own way. What was checked is `plain`, so only that is shown under a signature
    if (r->plain.n && (r->decrypted || (!r->encrypted && r->sig != SIG_NONE))) { // always a MIME part
        j->mime = mime_foreign(r->plain.p, r->plain.n, &j->inner);
        if (!j->mime) { mime_free(m); seal_lost(j); return; }
    }
    if (j->mime || (!r->encrypted && r->sig == SIG_NONE)) winmail_open(m->headers, j->mime ? j->mime : m, &j->mime, &j->inner, j->winmail_mark); // top may be what it replaces
    mime_free(m);
    if (!j->mime && (!(r->encrypted && !r->decrypted) || j->wrapped)) return; // of a wrapped one that stays closed the rest is shown
    if (!j->inner) j->inner = xcalloc(1, sizeof *j->inner);
    j->inner->id = j->email;
    j->inner->body = BODY_READY;
}

static void thumbs_drop(Letter *l) { // the files are others now
    for (int i = 0; i < l->thumbs.n; i++) image_free(l->thumbs.v[i]);
    l->thumbs.n = l->thumb_state.n = 0;
}
void letter_outside(Letter *l, bool on) {
    l->outside = on;
    l->checked = false;
    l->invite_version = 0;
    thumbs_drop(l);
    views_repaint();
}

static void seal_done(void *user) {
    SealJob *j = user;
    Letter *l = letter_find(j->serial);
    if (l) {
        security_free(l);
        l->sec = j->sec; l->inner_mime = j->mime; l->inner = j->inner;
        memcpy(l->winmail_mark, j->winmail_mark, sizeof l->winmail_mark);
        smime_look_again(l->sec); // the list may have come since
        l->sec_smime = j->smime;
        l->wrapped = j->wrapped;
        l->sec_lost = j->lost;
        l->outside = false;
        l->crypto = 2;
        l->unlocking = false;
        for (int i = 0, at = 0; l->inner && !l->sec->encrypted && i < l->inner->files.n; i++) { // a meeting that was in winmail.dat: the card and the answers are those of any other letter
            const Attachment *a = &l->inner->files.v[i];
            if (!event_dates_in(a) || !out_of_winmail(l, a)) continue;
            const Mime *dates = mime_part(l->inner_mime, atoi(a->blob + 5));
            if (dates->body.n && !strcmp(a->name ? a->name : "", WINMAIL_DATES)) { event_letter_brings(l->email, at, dates->body.p, dates->body.n); break; } // the first one, which the converter has made
            at++;
        }
        bool deeper = l->inner && email_seal(l->inner) == SEALED_YES; // what was opened holds something encrypted again
        if (l->sec->encrypted || l->sec->plain.n || l->sec->sig != SIG_NONE) email_seal_found(l->email, l->sec->encrypted || deeper); // else nobody could look into it
        const Email *e = email_get(l->email);
        if (l->sec->sig == SIG_GOOD && (!e || e->from.n != 1 || !e->from.v[0].email || !*e->from.v[0].email)) { // then nothing was compared with the signer
            l->sec->sig = SIG_UNTRUSTED;
            snprintf(l->sec->error, sizeof l->sec->error, tr("Signed by %.150s, but the letter does not say clearly who sent it."), l->sec->signer);
        }
        l->checked = false;
        l->invite_version = 0;
        thumbs_drop(l);
        if (l->sec->decrypted) buf_free(&l->pass);
    } else {
        email_free(j->inner);
        mime_free(j->mime);
        sec_free(j->sec);
    }
    buf_free(&j->pass);
    buf_free(&j->source);
    free(j->headers);
    free(j);
    views_repaint();
}

static char *key_brought(Letter *l);
static void seal_start(Letter *l, const char *pass) {
    SealJob *j = xcalloc(1, sizeof *j);
    j->serial = l->serial; j->email = l->email;
    const Email *e = email_get(l->email);
    j->flags = e ? e->flags : 0;
    buf_add(&j->source, l->source.p, l->source.n);
    j->pass.secret = true;
    if (pass) buf_str(&j->pass, pass);
    j->headers = key_brought(l);
    if (l->sec) l->unlocking = true; else l->crypto = 1;
    work_post(seal_run, seal_done, j);
}

static void seal_source(const void *data, size_t n, const char *err, void *user) {
    Letter *l = letter_find((u32)(uintptr_t)user);
    if (!l) return;
    if (err || !data) {
        const Email *e = email_get(l->email);
        l->crypto = 2;
        l->sec = xcalloc(1, sizeof *l->sec);
        l->sec->encrypted = e && e->flags & F_ENCRYPTED;
        snprintf(l->sec->error, sizeof l->sec->error, "%s", err ? err : tr("The letter could not be loaded."));
    } else {
        buf_free(&l->source);
        buf_add(&l->source, data, n);
        seal_start(l, NULL);
    }
    views_repaint();
}

void letter_unlock(Letter *l, const char *passphrase) {
    if (l->unlocking) return;
    if (l->source.n) seal_start(l, passphrase);
    else {
        security_free(l);
        l->crypto = 1;
        mail_source(l->email, seal_source, (void *)(uintptr_t)l->serial);
    }
    ui_repaint(app.ui);
}

static bool has_seal(const Email *e) {
    if (e->flags & (F_SIGNED | F_ENCRYPTED | F_INSIDE)) return true;
    const char *p = e->text ? strstr(e->text, "-----BEGIN PGP ") : NULL; // put into the text by hand
    return p && (p == e->text || p[-1] == '\n') && (str_starts(p + 15, "MESSAGE-----") || str_starts(p + 15, "SIGNED MESSAGE-----"));
}

// ── Keys that travel in letters (Autocrypt) ─────────────────────
static void key_told_run(void *user) { pgp_autocrypt_seen(user); }
static void key_told(void *user) { free(user); ui_repaint(app.ui); } // the bar may have to say that it could not be written down

// The headers, once, when they hold a key that may be taken
static char *key_brought(Letter *l) {
    const Email *e = email_get(l->email);
    if (l->key_told || !e) return NULL;
    l->key_told = true;
    if (!e->headers || !strcasestr(e->headers, "autocrypt") || e->flags & (F_JUNK | F_DRAFT) || letter_forged(e) || !e->from.n || reader_is_me(e->from.v[0].email)) return NULL;
    return xstrdup(e->headers);
}

typedef struct { u32 serial; Buf source; char code[80], begin[8], error[768]; bool ok; } SetupJob;

static void setup_run(void *user) {
    SetupJob *j = user;
    Mime *m = mime_foreign(j->source.p ? j->source.p : "", j->source.n, NULL);
    if (!m) { snprintf(j->error, sizeof j->error, "%s", lost_letter()); return; }
    j->ok = *j->code ? pgp_autocrypt_setup(m, j->code, j->error) : pgp_autocrypt_is_setup(m, j->begin);
    mime_free(m);
}

static void setup_done(void *user) {
    SetupJob *j = user;
    Letter *l = letter_find(j->serial);
    if (l) {
        l->setup = *j->code ? j->ok ? 4 : 2 : j->ok ? 2 : 5;
        if (!*j->code) memcpy(l->setup_begin, j->begin, sizeof l->setup_begin);
        snprintf(l->setup_error, sizeof l->setup_error, "%s", j->error);
        if (l->setup == 4) buf_free(&l->code);
    }
    wipe(j->code, sizeof j->code);
    buf_free(&j->source);
    free(j);
    views_repaint();
}

static void setup_source(const void *data, size_t n, const char *err, void *user) {
    Letter *l = letter_find((u32)(uintptr_t)user);
    if (!l) return;
    if (err || !data) { l->setup = 5; return; }
    SetupJob *j = xcalloc(1, sizeof *j);
    j->serial = l->serial;
    buf_add(&j->source, data, n);
    if (l->setup == 3) snprintf(j->code, sizeof j->code, "%s", l->code.p ? l->code.p : "");
    work_post(setup_run, setup_done, j);
}

static void setup_ask(Letter *l, int state) {
    l->setup = state;
    mail_source(l->email, setup_source, (void *)(uintptr_t)l->serial);
}

void letter_setup(Letter *l) {
    if (l->setup == 2 && l->code.n) setup_ask(l, 3);
    ui_repaint(app.ui);
}

// ── The body as a document ──────────────────────────────────────
static void doc_news(void *user) { (void)user; views_repaint(); }
static DocOptions doc_options(UI *ui, Letter *l) {
    const Theme *t = ui->t;
    DocOptions o = {.image = letter_image, .begin = letter_begin, .frame = letter_frame, .news = doc_news, .user = l, .box = l->alone ? NULL : l->box, .clean_links = cfg.clean_links};
    bool own = l->original || (t->dark && !cfg.dark_letters && l->designed);
    if (own) t = ui_theme(false);
    o.dark = t->dark;
    o.keep_colors = own;
    o.text = t->text; o.link = t->link; o.quote = t->text2; o.sheet = t->sheet;
    o.select = with_alpha(t->link, 0.28f);
    o.find = t->find;
    o.body = ui_type(ui, T_READ);
    if (cfg.reading_font == 1) { o.body.family = FAM_SERIF; o.body.size *= 1.06f; o.body.track = 0; }
    if (cfg.reading_font == 2) { o.body = ui_type(ui, T_MONO); }
    if (l->paper) { const float k = o.body.grown; o.body.size /= k, o.body.track /= k, o.body.grown = 1; } // paper does not follow the text size of the window
    return o;
}

static u64 type_key(const DocOptions *o) {
    u32 k[4] = {(u32)(o->body.size * 64), (u32)(o->body.track * 1024), o->body.weight, o->body.family};
    return hash_bytes(k, sizeof k, 1);
}
static u64 options_key(const DocOptions *o) {
    u32 k[16] = {o->dark, o->keep_colors, o->clean_links, o->text, o->link, o->quote, o->sheet, o->select, o->find,
                 (u32)(o->body.size * 64), (u32)(o->body.track * 1024), o->body.weight, o->body.family};
    return hash_bytes(k, sizeof k, 1);
}

static void invite_look(Letter *l, const Email *e) {
    if (l->invite_version == mail_version() + 1) return;
    l->invite_version = mail_version() + 1;
    bool some = e->flags & F_INVITE;
    for (int i = 0; i < e->files.n && !some; i++)
        some = (e->files.v[i].type && str_istarts(e->files.v[i].type, "text/calendar")) || str_ends(e->files.v[i].name ? e->files.v[i].name : "", ".ics");
    if (!some) return;
    if (!l->invite_asked) l->invite_asked = true, event_again(l->email); // opened anew
    CalEvent *now = xcalloc(1, sizeof *now);
    if (event_from_email(l->email, now, l->invite_method)) {
        if (l->invite) event_free(l->invite);
        l->invite = now;
        l->invite_why = NULL;
    } else {
        free(now);
        bool lost = !l->invite && event_unread(l->email) == 1;
        if (!lost || !l->invite_why) l->invite_why = lost ? lost_why(tr("The invitation in this letter could not be read. Its file is below.")) : NULL;
    }
}

// ── When the box of a letter dies ───────────────────────────────
static void lost_over(Letter *l) {
    l->lost = LOST_NOT;
    plain_free(l->words);
    l->words = NULL;
    l->checked = false;
}
void letter_again(Letter *l) { lost_over(l); l->alone = true; event_again(l->email); }
void letter_bare(Letter *l) {
    const Email *e = letter_mail(l);
    if (!l->lost || !e) return;
    if (!l->words) l->words = plain_of(e);
    l->lost = LOST_WORDS;
}
void letter_rest(Letter *l) {
    bool folded;
    l->unfolded = l->doc && !doc_lost(l->doc) && !l->dug && doc_quote_button(l->doc, &folded, &(Rect){0}) && !folded;
    doc_free(l->doc);
    l->doc = NULL;
    l->dug = false;
}
static void letter_lose(Letter *l) {
    letter_rest(l);
    l->lost = LOST_SAID;
    l->why = lost_letter();
    l->designed = l->bleeds = l->checked = false;
    l->tracker_n = l->link_warnings = l->blocked = 0; // not known
    l->known_key = 0;
    log_msg("reader: the box died on letter %d", l->email);
}
bool letters_rescue(Letter **v, int n, DocBox **box, int *times) {
    enum { MOST = 3 }; // a box that hangs holds the window for seconds: a thread full of such letters must not do it for each
    bool any = false, shared = false;
    for (int i = 0; i < n; i++) {
        if (!v[i]->doc || !doc_lost(v[i]->doc)) continue;
        any = true;
        if (!v[i]->alone) shared = true;
    }
    if (!any) return false;
    bool all = ++*times > MOST || box_none();
    for (int i = 0; i < n; i++) {
        if (!v[i]->doc || !doc_lost(v[i]->doc)) continue;
        if (v[i]->alone || (all && shared) || doc_lost_by(v[i]->doc)) letter_lose(v[i]); else letter_rest(v[i]);
    }
    if (shared) {
        doc_box_free(*box);
        *box = NULL;
        for (int i = 0; i < n; i++) v[i]->box = NULL;
    }
    return true;
}

static void letter_learn(Letter *l) {
    if (!l->learnt) {
        bool designed = doc_designed(l->doc);
        if (doc_waits(l->doc)) return;
        l->designed = designed; // which may ask for other colours
        l->learnt = 1;
    } else {
        bool paints = l->designed && doc_paints_page(l->doc), turn = l->unfolded && doc_has_quote(l->doc);
        if (doc_waits(l->doc)) return;
        l->bleeds = paints;
        if (turn) doc_toggle_quote(l->doc); // it is folded at first
        l->unfolded = false;
        l->learnt = 2;
    }
}

void letter_prepare(UI *ui, Letter *l) {
    const Email *e = email_get(l->email);
    if (!e) return;
    if (e->body == BODY_NONE) mail_want_body(l->email);
    if (e->body == BODY_READY) {
        char *key = has_seal(e) ? NULL : key_brought(l);
        if (key) work_post(key_told_run, key_told, key);
        if (!l->setup) {
            if (e->headers && strcasestr(e->headers, "\nautocrypt-setup-message:")) setup_ask(l, 1);
            else l->setup = 5;
        }
        if (!l->crypto && (has_seal(e) || (l->winmail = has_winmail(e)))) {
            l->crypto = 1;
            mail_source(l->email, seal_source, (void *)(uintptr_t)l->serial);
        }
    }
    const Email *b = letter_mail(l);
    if (!b || b->body != BODY_READY || l->crypto == 1) return; // nothing is shown before it is known what it is
    if (letter_locked(l)) {
        doc_free(l->doc);
        l->doc = NULL;
        letter_check(l);
        return;
    }

    const char *html = b->html && *b->html ? b->html : NULL;
    const char *text = b->text ? b->text : "";
    const void *parts[2] = {html, text};
    u64 look = hash_bytes(parts, sizeof parts, l->crypto + 1ull);
    if (html && look != l->hollow_key) l->hollow_key = look, l->hollow = html_hollow(html, text);
    if (l->hollow) html = NULL;
    const void *from[4] = {html, text, l->outside ? NULL : l->inner, (void *)(uintptr_t)(html ? strlen(html) : strlen(text))};
    u64 key = hash_bytes(from, sizeof from, 7);
    if (l->lost && key != l->doc_key) lost_over(l); // it is another text now
    l->doc_key = key;
    if (l->lost) { letter_check(l); invite_look(l, b); return; }
    if (!l->doc || key != l->shown_key) {
        doc_free(l->doc);
        l->dug = false;
        l->opt = doc_options(ui, l);
        char *whole = html && b->flags & F_DRAFT && raw_packed(html) ? raw_open(html) : NULL; // a draft that was kept while the box hung: the letter in it, not its source
        l->doc = whole ? doc_html(whole, strlen(whole), &l->opt) : html ? doc_html(html, strlen(html), &l->opt) : doc_text(text, strlen(text), b->flowed, &l->opt);
        free(whole);
        l->shown_key = key;
        l->opt_key = options_key(&l->opt);
        l->learnt = 0;
        if (l->known_key != key) l->blocked = 0;
        l->designed = l->bleeds = false;
        l->checked = false;
    }
    for (bool more = true; more;) { // the look depends on what it is, and whether it paints its page on its look
        int before = l->learnt;
        if (l->learnt < 2) letter_learn(l);
        DocOptions o = doc_options(ui, l);
        u64 ok = options_key(&o);
        if (ok != l->opt_key) { l->opt = o; l->opt_key = ok; doc_set_options(l->doc, &o); }
        more = l->learnt != before && l->learnt < 2;
    }
    l->type_key = type_key(&l->opt);
    int blocked = doc_blocked_images(l->doc);
    if (!doc_waits(l->doc)) l->blocked = blocked;
    if (l->pics_changed) { l->pics_changed = false; l->fit_key = 0; doc_images_changed(l->doc); }
    letter_check(l);
    invite_look(l, b);
}

// ── Files ───────────────────────────────────────────────────────
const Attachment *file_get(int email, int i) {
    const Letter *l = letter_of_email(email);
    const Email *e = l ? letter_mail(l) : email_get(email);
    return e && i >= 0 && i < e->files.n ? &e->files.v[i] : NULL;
}

// Pictures that stand in the text are not listed again below it
bool file_shown(const Email *e, int i) {
    const Attachment *a = &e->files.v[i];
    // What the seal itself consists of. A key that somebody sends is a file, and so is what lies encrypted once more in an opened letter
    if (a->type && (str_ieq(a->type, "application/pgp-encrypted") || str_ieq(a->type, "application/pgp-signature") || str_istarts(a->type, "application/pkcs7-signature") || str_istarts(a->type, "application/x-pkcs7-signature"))) return false;
    if (a->type && (str_ieq(a->type, "application/pkcs7-mime") || str_ieq(a->type, "application/x-pkcs7-mime")) && e == email_get(e->id)) return false;
    if (e->flags & F_INVITE && a->type && str_istarts(a->type, "text/calendar")) { // the card above shows it, if there is one
        const Letter *l = e == email_get(e->id) ? NULL : letter_of_email(e->id); // it was taken out of the letter
        const bool within = l && out_of_winmail(l, a);
        int at = 0;
        for (int k = 0; k < i; k++) at += event_dates_in(&e->files.v[k]) && (l && out_of_winmail(l, &e->files.v[k])) == within;
        if ((l ? letter_card(l) : e == email_get(e->id) && !event_unread(e->id)) && event_letter_file(e->id, at, within)) return false;
    }
    if (a->type && str_istarts(a->type, "text/x-amp-html") && (!a->name || !strchr(a->name, '.'))) return false; // the letter once more, for another program
    if (!a->cid || !*a->cid || !e->html) return true;
    char ref[300];
    const char *c = *a->cid == '<' ? a->cid + 1 : a->cid;
    snprintf(ref, sizeof ref, "cid:%.*s", (int)MIN(strcspn(c, ">"), 280), c);
    return !strcasestr(e->html, ref);
}

int file_count(const Email *e) {
    int n = 0;
    for (int i = 0; i < e->files.n; i++) n += file_shown(e, i);
    return n;
}

// A letter that is attached shows only in its own lines whether it was encrypted. Nothing is fetched to find out, but when
// it passes by here it is looked at: how the parts are named near its beginning, without taking it apart
static Vec(u64) sealed_files;
static u64 file_key(int email, const Attachment *a) { return hash_str(a->blob ? a->blob : "") * 31 + (u64)email; }
bool file_known_sealed(int email, const Attachment *a) {
    for (int i = 0; i < sealed_files.n; i++) if (sealed_files.v[i] == file_key(email, a)) return true;
    return false;
}
static bool holds_sealed(const char *s, size_t n) {
    static const char kind[] = "Content-Type:", pgp[] = "-----BEGIN PGP MESSAGE-----";
    for (const char *end = s + MIN(n, (size_t)1 << 20); s < end;) {
        const char *stop = memchr(s, '\n', (size_t)(end - s));
        size_t len = (size_t)((stop ? stop : end) - s);
        if (len >= sizeof pgp - 1 && !memcmp(s, pgp, sizeof pgp - 1)) return true;
        if (len >= sizeof kind - 1 && !strncasecmp(s, kind, sizeof kind - 1)) {
            char line[400]; // with what stands on the lines after it
            snprintf(line, sizeof line, "%.*s", (int)MIN(end - s, (ptrdiff_t)sizeof line - 1), s);
            char *next = line;
            while ((next = strchr(next, '\n')) && (next[1] == ' ' || next[1] == '\t')) next++;
            if (next) *next = 0;
            if (strcasestr(line, "multipart/encrypted") || (strcasestr(line, "pkcs7-mime") && !strcasestr(line, "signed-data"))) return true;
        }
        if (!stop) break;
        s = stop + 1;
    }
    return false;
}
typedef struct { BlobFn fn; void *user; u64 key; } SealLook;
static void seal_look(const void *p, size_t n, const char *err, void *user) {
    SealLook k = *(SealLook *)user;
    free(user);
    bool known = false;
    for (int i = 0; i < sealed_files.n; i++) known |= sealed_files.v[i] == k.key;
    if (!known && !err && p && holds_sealed(p, n)) vec_push(&sealed_files, k.key);
    k.fn(p, n, err, k.user);
}

void file_data(int email, int i, BlobFn fn, void *user) {
    const Attachment *a = file_get(email, i);
    const Letter *l = letter_of_email(email);
    if (!a) { fn(NULL, 0, tr("The file is gone."), user); return; }
    if ((a->type && str_ieq(a->type, "message/rfc822")) || (a->name && strlen(a->name) > 4 && str_ieq(a->name + strlen(a->name) - 4, ".eml"))) {
        SealLook *k = xcalloc(1, sizeof *k);
        *k = (SealLook){fn, user, file_key(email, a)};
        fn = seal_look, user = k;
    }
    if (l && l->inner_mime && a->blob && str_starts(a->blob, "part:")) {
        const Mime *m = mime_part(l->inner_mime, atoi(a->blob + 5));
        if (m) fn(m->body.p ? m->body.p : "", m->body.n, NULL, user);
        else fn(NULL, 0, tr("The file is gone."), user);
        return;
    }
    if (!a->blob) { fn(NULL, 0, tr("The file is gone."), user); return; }
    mail_blob(email, a->blob, fn, user);
}

void file_safe_name(char *out, int n, const char *name) {
    int k = 0;
    const char *end = name ? name + strlen(name) : NULL;
    for (const char *p = name; p && p < end;) {
        u32 c = utf8_next(&p, end);
        if (unseen(c)) continue;
        if (c == '/' || c == '\\') c = '_';
        if (c == '.' && k == 0) c = '_';
        char u[4];
        int len = utf8_put(u, c);
        if (k + len >= MIN(n, 200)) break;
        memcpy(out + k, u, (size_t)len);
        k += len;
    }
    while (k && (out[k - 1] == ' ' || out[k - 1] == '.')) k--;
    out[k] = 0;
    if (!k) snprintf(out, (size_t)n, "%s", tr("Attachment"));
}

bool file_dangerous(const char *name, const char *type) {
    static const char *const bad[] = {".exe", ".msi", ".bat", ".cmd", ".com", ".scr", ".pif", ".js", ".jse", ".vbs", ".vbe", ".wsf", ".ps1", ".jar",
                                      ".desktop", ".sh", ".bash", ".run", ".bin", ".appimage", ".deb", ".rpm", ".flatpakref", ".py", ".pl", ".rb",
                                      ".hta", ".lnk", ".reg", ".iso", ".img", ".dmg", ".docm", ".xlsm", ".pptm", ".htm", ".html", ".svg", ".xhtml",
                                      ".xht", ".shtml", ".mht", ".mhtml", ".url", ".webloc", ".jnlp", ".wsh", ".sct", ".msc", ".cpl", ".inf", ".vhd", ".vhdx", ".snap", ".flatpak",
                                      ".zsh", ".fish", ".csh", ".ksh", ".pyw", ".pyz", ".php", ".lua", ".tcl", ".so", ".ko", ".elf", ".command", ".action", ".dotm", ".xltm", ".xlam", ".xll", ".ps"};
    char safe[256];
    file_safe_name(safe, sizeof safe, name); // the name it will be opened under: "a.html " loses its space there
    const char *dot = name ? strrchr(safe, '.') : NULL;
    for (int i = 0; dot && i < COUNT(bad); i++)
        if (str_ieq(dot, bad[i])) return true;
    return type && (str_ifind(type, "x-executable") || str_ifind(type, "x-sh") || str_ifind(type, "x-msdownload") || str_ifind(type, "x-desktop"));
}

// Files handed to other programs: in the user's own memory-backed directory. Each lies in a directory of its own, which
// goes when we end; what a run that crashed has left goes when the first letter is opened
void handed_dir(char *out, int n) {
    const char *run = getenv("XDG_RUNTIME_DIR");
    snprintf(out, (size_t)n, "%s/fosta-open", run && *run ? run : dir_cache());
}

static int handed_gone(const char *path, const struct stat *st, int kind, struct FTW *at) { (void)st, (void)kind, (void)at; return remove(path), 0; }
static void handed_sweep(bool ours) {
    char root[1000], path[2048];
    handed_dir(root, sizeof root);
    DIR *d = opendir(root);
    for (struct dirent *e; d && (e = readdir(d));) {
        int pid = 0, used = 0;
        if (sscanf(e->d_name, "%d-%*d%n", &pid, &used) != 1 || !used || e->d_name[used] || pid <= 0) continue;
        if (ours ? pid != getpid() : !kill(pid, 0) || errno != ESRCH) continue;
        snprintf(path, sizeof path, "%s/%s", root, e->d_name);
        nftw(path, handed_gone, 8, FTW_DEPTH | FTW_PHYS);
    }
    if (d) closedir(d);
}
static void handed_end(void) { handed_sweep(true); }
static void handed_begin(void) {
    static bool done;
    if (done) return;
    done = true;
    handed_sweep(false);
    atexit(handed_end);
}

// To be read only: what somebody wrote into it would be lost, so his program asks for another place
bool hand_file(const char *name, const void *p, size_t n, char *path, int max) {
    static int counter;
    char root[1000], dir[1024], safe[256];
    file_safe_name(safe, sizeof safe, name);
    handed_dir(root, sizeof root);
    snprintf(dir, sizeof dir, "%s/%d-%d", root, (int)getpid(), ++counter);
    if (!make_dirs(root) || chmod(root, 0700) || (mkdir(dir, 0700) && errno != EEXIST)) return false;
    if (snprintf(path, (size_t)max, "%s/%s", dir, safe) >= max) return false;
    return write_file(path, p, n, 0400);
}

typedef struct { int email, file; char *name; Id key; UI *ui; } FileJob; // ui: the window whose toast says that it loads
static FileJob *in_hand; // the one that waits for its data, so that it can say so
static FileJob *file_job(int email, int file, const char *name) {
    FileJob *j = xcalloc(1, sizeof *j);
    j->email = email; j->file = file; j->name = xstrdup(name ? name : "");
    return j;
}
static void file_job_free(FileJob *j) {
    if (j == in_hand) in_hand = NULL;
    if (j->key && window_there(j->ui)) ui_toast_progress(j->ui, j->key, NULL, 2); // loading was no end in itself: what follows speaks
    free(j->name);
    free(j);
}
// Asks for the data; when it has to come from the server first, a toast says so
static void file_fetch(int email, int file, BlobFn fn, FileJob *j) {
    static u64 counter;
    in_hand = j;
    file_data(email, file, fn, j);
    if (in_hand != j) return;
    j->key = hash_bytes(&(u64){++counter}, 8, 3);
    j->ui = app.ui; // a letter's own window, perhaps, and by the time it is here another one
    ui_toast_progress(app.ui, j->key, arena_printf(&app.ui->frame, tr("Loading %s"), j->name), -1);
}

static void toastf(const char *fmt, ...) PRINTF(1, 2);
static void toastf(const char *fmt, ...) {
    char s[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    ui_toast(app.ui, s, NULL, NULL, NULL);
}

static const char *disk_says(void) { // of errno
    static char why[256];
    file_unwritten(why);
    return why;
}

static void open_data(const void *data, size_t n, const char *err, void *user) {
    FileJob *j = user;
    char path[2048];
    if (err || !data) toastf(tr("%s could not be loaded. %s"), j->name, err ? err : "");
    else if (hand_file(j->name, data, n, path, sizeof path)) open_path(path);
    else toastf(tr("%s could not be opened: %s"), j->name, disk_says());
    file_job_free(j);
}

static struct { bool open; int email, file; char name[256]; } risky;

void file_open(int email, int i) {
    const Attachment *a = file_get(email, i);
    if (!a) return;
    if (file_dangerous(a->name, a->type)) {
        risky.open = true; risky.email = email; risky.file = i;
        file_safe_name(risky.name, sizeof risky.name, a->name);
        ui_repaint(app.ui);
        return;
    }
    file_fetch(email, i, open_data, file_job(email, i, a->name));
}

void files_dialogs(UI *ui) {
    if (!risky.open) return;
    int r = ui_confirm(ui, ID("risky-file"), &risky.open, tr("This file can run or change things on your computer"),
                       arena_printf(&ui->frame, tr("Open %s only if you know the sender and expected it."), risky.name), tr("Open anyway"), true);
    if (r) risky.open = false;
    if (r == 1) file_fetch(risky.email, risky.file, open_data, file_job(risky.email, risky.file, risky.name));
}

typedef struct { Buf data; char *name; } SaveJob;

static void saved_there(void *user, int why) {
    char *path = user;
    const char *base = strrchr(path, '/');
    if (!why) toastf(tr("Saved %s"), base ? base + 1 : path);
    else errno = why, toastf(tr("%s could not be saved: %s"), base ? base + 1 : path, disk_says());
    free(path);
}
static void save_path(const char *path, void *user) {
    SaveJob *j = user;
    if (path) loop_save(path, &j->data, 0644, saved_there, xstrdup(path)), saving_watch();
    buf_free(&j->data);
    free(j->name);
    free(j);
}

void save_bytes(const char *name, const void *p, size_t n) {
    char safe[256];
    file_safe_name(safe, sizeof safe, name);
    SaveJob *j = xcalloc(1, sizeof *j);
    buf_add(&j->data, p, n);
    j->name = xstrdup(safe);
    portal_save_file(j->name, save_path, j);
}

static void save_data(const void *data, size_t n, const char *err, void *user) {
    FileJob *j = user;
    if (err || !data) toastf(tr("%s could not be loaded. %s"), j->name, err ? err : "");
    else save_bytes(j->name, data, n);
    file_job_free(j);
}

void file_save(int email, int i) {
    const Attachment *a = file_get(email, i);
    if (a) file_fetch(email, i, save_data, file_job(email, i, a->name));
}

typedef struct { int saved, failed, refs; char *dir, name[256], why[256]; } SaveAll; // name: the last that failed
typedef struct { SaveAll *all; char *name, *dir, err[256]; Buf data; bool lost; int why; } SaveOne; // lost: it could not be fetched, err says why

static void all_release(SaveAll *s) {
    if (--s->refs) return;
    const char *base = strrchr(s->dir, '/');
    if (s->failed == 1) toastf(tr("%s could not be saved: %s"), s->name, s->why);
    else if (s->failed) toastf(tr("%d of %d files could not be saved. Check that there is room in the folder and that you may write to it."), s->failed, s->failed + s->saved);
    else toastf(tr("Saved %d files to %s"), s->saved, base && base[1] ? base + 1 : s->dir);
    free(s->dir);
    free(s);
}

// Never writes over what is there: "report (2).pdf"
static bool free_path(const char *dir, const char *name, char *out, int max) {
    const char *dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    for (int k = 1; k < 1000; k++) {
        int n = k == 1 ? snprintf(out, (size_t)max, "%s/%s", dir, name) : snprintf(out, (size_t)max, "%s/%.*s (%d)%s", dir, stem, name, k, name + stem);
        if (n >= max) return false;
        if (access(out, F_OK)) return true;
    }
    return false;
}

static void one_run(void *user) { // beside the loop
    SaveOne *o = user;
    char safe[256], path[2048];
    file_safe_name(safe, sizeof safe, o->name);
    errno = 0;
    if (!o->lost) o->why = free_path(o->dir, safe, path, sizeof path) && write_chosen(path, o->data.p ? o->data.p : "", o->data.n, 0644) ? 0 : errno ? errno : EIO;
}
static void one_ran(void *user) {
    SaveOne *o = user;
    char safe[256];
    file_safe_name(safe, sizeof safe, o->name);
    if (!o->lost && !o->why) o->all->saved++;
    else {
        o->all->failed++;
        errno = o->why;
        snprintf(o->all->why, sizeof o->all->why, "%s", *o->err ? o->err : disk_says());
        snprintf(o->all->name, sizeof o->all->name, "%s", safe);
    }
    all_release(o->all);
    free(o->name), free(o->dir), buf_free(&o->data);
    free(o);
}
static void all_data(const void *data, size_t n, const char *err, void *user) {
    SaveOne *o = user;
    o->lost = err || !data;
    if (err) snprintf(o->err, sizeof o->err, "%s", err);
    if (!o->lost) buf_add(&o->data, data, n);
    o->dir = xstrdup(o->all->dir);
    loop_aside(one_run, one_ran, o), saving_watch();
}

static void all_folder(const char *path, void *user) {
    int email = (int)(intptr_t)user;
    const Letter *l = letter_of_email(email);
    const Email *e = l ? letter_mail(l) : email_get(email);
    if (!path || !e) return;
    SaveAll *s = xcalloc(1, sizeof *s);
    s->dir = xstrdup(path);
    s->refs = 1;
    int n = e->files.n;
    for (int i = 0; i < n; i++) {
        const Attachment *a = file_get(email, i);
        if (!a || !file_shown(l ? letter_mail(l) : email_get(email), i)) continue;
        SaveOne *o = xcalloc(1, sizeof *o);
        o->all = s;
        o->name = xstrdup(a->name ? a->name : "");
        s->refs++;
        file_data(email, i, all_data, o);
    }
    all_release(s);
}

void file_save_all(int email) { portal_choose_folder(all_folder, (void *)(intptr_t)email); }

// ── Dragging a file out ─────────────────────────────────────────
static struct { Buf data; char name[256], type[128], path[2048]; } dragged;

static void drag_wants(const char *mime, Buf *out, void *user) {
    (void)user;
    if (!str_eq(mime, "text/uri-list")) { buf_add(out, dragged.data.p, dragged.data.n); return; }
    if (!dragged.path[0] && !hand_file(dragged.name, dragged.data.p, dragged.data.n, dragged.path, sizeof dragged.path)) return;
    buf_str(out, "file://");
    url_encode(out, dragged.path, "/");
    buf_str(out, "\r\n");
}

static void drag_data(const void *data, size_t n, const char *err, void *user) {
    FileJob *j = user;
    if (!err && data && n) {
        const Attachment *a = file_get(j->email, j->file);
        buf_free(&dragged.data);
        buf_add(&dragged.data, data, n);
        file_safe_name(dragged.name, sizeof dragged.name, j->name);
        snprintf(dragged.type, sizeof dragged.type, "%s", a && a->type ? a->type : "application/octet-stream");
        dragged.path[0] = 0;
        ClipItem items[] = {{.mime = "text/uri-list"}, {.mime = dragged.type}};
        Image *hangs = drag_image(dragged.name);
        // A page goes as a file only: put into another program's text it would fetch its pictures from the web
        bool bare = str_istarts(dragged.type, "image/") || str_ieq(dragged.type, "text/plain");
        drag_start(app.win, items, bare ? 2 : 1, hangs, drag_wants, NULL);
        image_free(hangs);
    }
    file_job_free(j);
}

void file_drag(int email, int i) {
    const Attachment *a = file_get(email, i);
    if (a) file_data(email, i, drag_data, file_job(email, i, a->name));
}

// ── Other programs ──────────────────────────────────────────────
bool in_path(const char *program) {
    const char *path = getenv("PATH");
    while (path && *path) {
        size_t n = strcspn(path, ":");
        char full[2048];
        if (n && snprintf(full, sizeof full, "%.*s/%s", (int)n, path, program) < (int)sizeof full && !access(full, X_OK)) return true;
        path += n + (path[n] == ':');
    }
    return false;
}

typedef struct { u32 serial; char *cmd; Buf in, out; bool ok; } AskJob;

typedef struct { pid_t pid; const posix_spawn_file_actions_t *fa; const posix_spawnattr_t *at; char **argv; int failed; } Start;
static void ask_start(void *user) { Start *s = user; s->failed = posix_spawn(&s->pid, "/bin/sh", s->fa, s->at, s->argv, environ); }

// Feeds the letter to the command and collects what it writes, for two minutes at most
static void ask_run(void *user) {
    AskJob *j = user;
    int in[2], out[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in)) return;
    if (pipe2(out, O_CLOEXEC)) { close(in[0]); close(in[1]); return; }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[1], 0);
    posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    posix_spawn_file_actions_addclosefrom_np(&fa, 3);
    // Signals as usual (we ignore SIGPIPE, which would keep its pipelines alive), and a session of its own to end all of it at once
    posix_spawnattr_t at;
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &all);
    char *argv[] = {"sh", "-c", j->cmd, NULL};
    Start start = {.fa = &fa, .at = &at, .argv = argv, .failed = 1};
    sys_outside(ask_start, &start); // it may do what this program has forbidden itself
    pid_t pid = start.pid;
    int r = start.failed;
    posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    close(in[1]);
    close(out[1]);
    if (r) { close(in[0]); close(out[0]); return; }
    dumps_as_before(pid);
    size_t sent = 0;
    double end = now_s() + 120;
    bool timed_out = true;
    while (now_s() < end) {
        if (in[0] >= 0 && sent >= j->in.n) { close(in[0]); in[0] = -1; }
        struct pollfd p[2] = {{out[0], POLLIN, 0}, {in[0], POLLOUT, 0}};
        if (poll(p, 2, 1000) < 0 && errno != EINTR) break;
        if (in[0] >= 0 && p[1].revents) {
            ssize_t k = send(in[0], j->in.p + sent, MIN(j->in.n - sent, 16384), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (k > 0) sent += (size_t)k;
            else if (k < 0 && errno != EAGAIN && errno != EINTR) sent = j->in.n;
        }
        if (p[0].revents) {
            char tmp[8192];
            ssize_t k = read(out[0], tmp, sizeof tmp);
            if (k <= 0) { timed_out = false; break; }
            if (j->out.n < 256 << 10) buf_add(&j->out, tmp, (size_t)k);
        }
    }
    if (in[0] >= 0) close(in[0]);
    close(out[0]);
    // It has said all it had to say, or its time is over: it gets a moment to end by itself
    int status = 1;
    pid_t gone = 0;
    if (timed_out) kill(-pid, SIGTERM);
    for (double late = now_s() + 2; !(gone = waitpid(pid, &status, WNOHANG)) && now_s() < late;) poll(NULL, 0, 10);
    if (!gone) { kill(-pid, SIGKILL); waitpid(pid, &status, 0); }
    j->ok = !timed_out && WIFEXITED(status) && !WEXITSTATUS(status) && j->out.n;
}

static void ask_done(void *user) {
    AskJob *j = user;
    Letter *l = letter_find(j->serial);
    if (l) {
        l->asked = j->ok ? 2 : 3;
        buf_free(&l->answer);
        while (j->out.n && (u8)j->out.p[j->out.n - 1] <= ' ') j->out.p[--j->out.n] = 0;
        l->answer = j->out;
        j->out = (Buf){0};
    }
    buf_free(&j->in); buf_free(&j->out);
    free(j->cmd);
    free(j);
    views_repaint();
}

void letter_ask(Letter *l, bool summary) {
    const char *cmd = summary ? cfg.summarize_cmd : cfg.translate_cmd;
    if (!*cmd || l->asked == 1 || (!l->doc && !l->words)) return;
    AskJob *j = xcalloc(1, sizeof *j);
    j->serial = l->serial;
    j->cmd = xstrdup(cmd);
    if (l->words && plain_marked(l->words)) plain_marked_text(l->words, &j->in);
    else if (l->words) buf_str(&j->in, plain_words(l->words));
    else if (doc_has_selection(l->doc)) doc_selection_text(l->doc, &j->in);
    else doc_plain(l->doc, &j->in);
    if (reader_later(l, summary ? LATER_SUMMARY : LATER_TRANSLATE)) { buf_free(&j->in); free(j->cmd); free(j); return; }
    l->asked = 1;
    l->asked_summary = summary;
    work_alone(ask_run, ask_done, j);
}

static void unsub_done(bool ok, const char *text, void *user) {
    Letter *l = letter_find((u32)(uintptr_t)user);
    if (!l) return;
    l->unsub = ok ? 2 : 3;
    snprintf(l->unsub_text, sizeof l->unsub_text, "%s", text ? text : "");
    views_repaint();
}

void letter_unsubscribe(Letter *l) {
    if (l->unsub == 1 || l->unsub == 2) return;
    l->unsub = 1;
    act_unsubscribe(l->email, unsub_done, (void *)(uintptr_t)l->serial);
    ui_repaint(app.ui);
}
