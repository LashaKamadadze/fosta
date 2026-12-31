// HTML from outside is turned into paragraphs in a box (docs/sandbox.md), by
// edit_html.c. This is what goes between: the box writes the paragraphs down,
// the program checks every number of it and takes over what is sound. A letter
// that breaks the parser breaks a process that has nothing.
#include "base/loop.h"
#include "sys/box.h"
#include "ui/edit_int.h"
#include "ui/ui_impl.h"
#include <math.h>
#include <pthread.h>
#include <time.h>

// The question: a byte of ASK_*, then the HTML.
// The answer, in words of 32 bits and strings (length, then the bytes):
//   WIRE, how many links, pictures, styles, paragraphs
//   a link: its address. A picture: src, alt, w, h. Number 0 of both means none and is not written
//   a style: flags, color, back, size, link, picture, width of the picture
//   a paragraph: kind, level, quote, align, start, how it counts, table, row, column, mirrored, goes on, ground, weight, style, how many spans, its text; then
//   the spans: end, style
#define WIRE 0x31454C50u
enum { ASK_PASTE = 1, ASK_RICH = 2 };
enum { ROWS_MOST = 1000, COLS_MOST = 32, LINK_MOST = 16000 };

// ── In the box ──────────────────────────────────────────────────
static void put32(Buf *b, u32 v) { buf_add(b, &v, sizeof v); }
static void put_float(Buf *b, float v) { buf_add(b, &v, sizeof v); }
static void put_string(Buf *b, const char *s) { // whole characters only, whatever the letter had
    Buf t = {0};
    for (const char *end = s + strlen(s); s < end;) buf_utf8(&t, utf8_next(&s, end));
    put32(b, (u32)t.n);
    buf_add(b, t.p, t.n);
    buf_free(&t);
}
void box_do_paste(const u8 *p, size_t n, Buf *out) {
    if (!n || n > INT32_MAX) return;
    char *html = xstrndup((const char *)p + 1, n - 1); // the parser may look at the byte behind the end
    Editor *e = editor_new(p[0] & ASK_RICH);
    bool whole;
    Paras v = html_parse(e, html, (int)(n - 1), p[0] & ASK_PASTE, &whole);
    free(html);
    if (!whole) { paras_free(&v), editor_free(e); return; } // no answer: all the words stand there then, and it is said that the looks are missing (850)
    int links = MAX(e->links.n - 1, 0), pics = MAX(e->pics.n - 1, 0);
    const u32 head[] = {WIRE, (u32)links, (u32)pics, (u32)e->stys.n, (u32)v.n};
    buf_add(out, head, sizeof head);
    for (int i = 1; i <= links; i++) put_string(out, e->links.v[i]);
    for (int i = 1; i <= pics; i++) {
        const Picture *q = &e->pics.v[i];
        put_string(out, q->src);
        put_string(out, q->alt);
        put_float(out, q->w);
        put_float(out, q->h);
    }
    for (int i = 0; i < e->stys.n; i++) {
        const Sty *s = &e->stys.v[i];
        put32(out, s->flags), put32(out, s->color), put32(out, s->back), put_float(out, s->size);
        put32(out, (u32)s->link), put32(out, (u32)s->pic), put_float(out, s->pic_w);
    }
    for (int i = 0; i < v.n; i++) {
        const Para *q = v.v[i];
        const u32 w[] = {q->kind, q->level, q->quote, (u32)q->align, (u32)q->start, (u32)q->count, (u32)q->tab, (u32)q->row, (u32)q->col, q->mirror, q->over, q->ground};
        buf_add(out, w, sizeof w);
        put_float(out, q->weight);
        put32(out, (u32)q->sty), put32(out, (u32)q->nspan), put32(out, (u32)q->n);
        buf_add(out, q->s, (size_t)q->n);
        for (int k = 0; k < q->nspan; k++) put32(out, (u32)q->span[k].end), put32(out, (u32)q->span[k].sty);
    }
    paras_free(&v);
    editor_free(e);
}

// ── In the program: nothing of it is believed ───────────────────
typedef struct { const u8 *p; size_t left; bool bad; } In;
static const u8 *bytes(In *in, size_t n) {
    if (in->bad || n > in->left) { in->bad = true; return NULL; }
    const u8 *p = in->p;
    in->p += n;
    in->left -= n;
    return p;
}
static u32 word(In *in) {
    u32 v = 0;
    const u8 *p = bytes(in, sizeof v);
    if (p) memcpy(&v, p, sizeof v);
    return v;
}
static int number(In *in, int lo, int hi) { // anything else spoils it all
    u32 w = word(in);
    int v;
    memcpy(&v, &w, sizeof v);
    if (v < lo || v > hi) { in->bad = true; return lo; }
    return v;
}
static float real(In *in, float hi) {
    u32 w = word(in);
    float v;
    memcpy(&v, &w, sizeof v);
    if (!(v >= 0 && v <= hi)) { in->bad = true; return 0; } // NaN is neither
    return v;
}
static int count(In *in, size_t least) { // of things that take at least so many bytes each: never more than there is room for
    u32 n = word(in);
    if (n > in->left / least || n > INT32_MAX) { in->bad = true; return 0; }
    return (int)n;
}
// Whole characters, no NUL. Of a text also no control characters but the end of a line and a tab
static bool sound(const char *s, size_t n, bool text) {
    for (const char *end = s + n; s < end;) {
        const char *was = s;
        u32 c = utf8_next(&s, end);
        if (!c || (c == 0xFFFD && s - was != 3)) return false;
        if (text && ((c < 32 && c != '\n' && c != '\t') || c == 127)) return false;
    }
    return true;
}
static char *string(In *in) { // malloc'd; NULL when it is bad
    int n = count(in, 1);
    const char *p = (const char *)bytes(in, (size_t)n);
    if (!p || !sound(p, (size_t)n, false)) { in->bad = true; return NULL; }
    return xstrndup(p, (size_t)n);
}
static bool picture_safe(const char *s) { return str_istarts(s, "cid:") || str_istarts(s, "data:image/") || str_istarts(s, "https://") || str_istarts(s, "http://"); }

// The text of a paragraph with its styles. A picture stands behind every OBJ and nowhere else
static void take_text(In *in, Para *p, const int *sty, const Sty *stys, int nsty, int nspan, int n) {
    const char *s = (const char *)bytes(in, (size_t)n);
    if (in->bad || !sound(s, (size_t)n, true) || (p->kind == P_RULE && n) || (nspan > 0) != (n > 0)) { in->bad = true; return; }
    for (int k = 0, from = 0, was = -1; k < nspan; k++) {
        int end = number(in, from + 1, n), q = number(in, 0, nsty - 1);
        if (in->bad || q == was || (end < n && ((u8)s[end] & 0xC0) == 0x80) || (k == nspan - 1 && end != n)) { in->bad = true; return; }
        for (const char *c = s + from, *to = s + end; c < to;)
            if ((utf8_next(&c, to) == 0xFFFC) != (stys[q].pic > 0)) { in->bad = true; return; }
        para_add(p, s + from, end - from, sty[q]);
        from = end;
        was = q;
    }
}
// Cells follow one another without a hole, and each table begins with its first and ends with its last
static bool tables_whole(const Paras *v) {
    for (int i = 0; i < v->n;) {
        if (!v->v[i]->tab) { i++; continue; }
        int id = v->v[i]->tab, row = 0, col = 0, cols = 0;
        if (v->v[i]->row || v->v[i]->col) return false;
        bool mirror = v->v[i]->mirror;
        for (i++; i < v->n && v->v[i]->tab == id; i++) {
            const Para *p = v->v[i];
            if (p->mirror != mirror) return false;
            if (p->row == row && p->col == col) continue;
            if (p->row == row + 1 && !p->col && (!cols || col == cols - 1)) cols = col + 1, row++, col = 0;
            else if (p->row == row && p->col == col + 1 && (!cols || p->col < cols)) col++;
            else return false;
        }
        if (cols && col != cols - 1) return false;
    }
    return true;
}
// false: something is wrong with it, and *v is empty. What it brings into e (links, styles) does no harm there
bool wire_take(Editor *e, const u8 *p, size_t size, Paras *v) {
    In in = {p, size, false};
    *v = (Paras){0};
    if (word(&in) != WIRE) return false;
    // The least that each of them takes: see above
    int nlink = count(&in, 4), npic = count(&in, 16), nsty = count(&in, 28), npara = count(&in, 64);
    int *link = xcalloc((size_t)nlink + 1, sizeof *link), *pic = xcalloc((size_t)npic + 1, sizeof *pic), *sty = xcalloc((size_t)nsty + 1, sizeof *sty);
    Sty *stys = xcalloc((size_t)nsty + 1, sizeof *stys);
    for (int i = 1; i <= nlink && !in.bad; i++) {
        char *s = string(&in);
        if (s && link_safe(s) && strlen(s) <= LINK_MOST) link[i] = link_of(e, s); // any other is no link here
        free(s);
    }
    for (int i = 1; i <= npic && !in.bad; i++) {
        char *src = string(&in), *alt = string(&in);
        float w = real(&in, 1e6f), h = real(&in, 1e6f);
        if (!in.bad && !picture_safe(src)) in.bad = true;
        if (!in.bad) pic[i] = pic_of(e, src, alt, w, h);
        free(src);
        free(alt);
    }
    for (int i = 0; i < nsty && !in.bad; i++) {
        Sty s = sty_plain();
        s.flags = word(&in); // sty_of keeps those it knows
        s.color = word(&in);
        s.back = word(&in);
        s.size = real(&in, 96);
        int l = number(&in, 0, nlink), q = number(&in, 0, npic);
        s.pic_w = real(&in, 4000);
        if (in.bad) break;
        s.link = link[l];
        s.pic = pic[q];
        stys[i] = s;
        sty[i] = sty_of(e, s);
    }
    for (int i = 0, was = 0, tab = 0; i < npara && !in.bad; i++) {
        int kind = number(&in, 0, P_RULE);
        if (kind == P_QUOTE || kind == P_TABLE || kind == P_IMAGE) in.bad = true;
        Para *q = para_new((ParaKind)kind);
        q->level = (u8)number(&in, 0, 8);
        q->quote = (u8)number(&in, 0, 8);
        q->align = (i8)number(&in, -1, 1);
        q->start = number(&in, 0, JUMP | START_MOST);
        q->count = (char)number(&in, 0, 'z');
        if ((q->start & ~JUMP) > START_MOST || (q->count && !strchr("aAiI", q->count))) in.bad = true;
        int id = number(&in, 0, INT32_MAX);
        if (id && id != was) tab = ++e->next_tab;
        was = id;
        q->tab = id ? tab : 0;
        q->row = number(&in, 0, ROWS_MOST);
        q->col = number(&in, 0, COLS_MOST - 1);
        q->mirror = number(&in, 0, 1);
        q->over = (u8)number(&in, 0, 3);
        q->ground = word(&in);
        if ((q->over && !id) || (q->ground && q->ground >> 24 != 255)) in.bad = true;
        q->weight = real(&in, 100);
        int z = number(&in, 0, MAX(nsty - 1, 0)), nspan = count(&in, 8), n = count(&in, 1);
        if (!nsty) in.bad = true;
        if (!in.bad) q->sty = sty[z], take_text(&in, q, sty, stys, nsty, nspan, n);
        vec_push(v, q);
    }
    free(link), free(pic), free(sty), free(stys);
    if (!in.bad && !in.left && tables_whole(v)) return true;
    paras_free(v);
    return false;
}

// ── Without the box ─────────────────────────────────────────────
// It died, or took too long: the words alone, by something too simple to go wrong. Tags go, blocks begin a line
static Paras words_only(Editor *e, const char *s, size_t n) {
    static const char *const lines[] = {"p", "div", "br", "li", "tr", "table", "blockquote", "h1", "h2", "h3", "h4", "h5", "h6", "pre", "hr", "ul", "ol"};
    static const char *const unseen[] = {"style", "script", "head", "title"};
    static const struct { const char *name; char is[4]; } signs[] = {{"amp;", "&"}, {"lt;", "<"}, {"gt;", ">"}, {"quot;", "\""}, {"#39;", "'"}, {"apos;", "'"}, {"nbsp;", " "}};
    Buf b = {0};
    const char *end = s + n, *skip = NULL;
    buf_str(&b, "");
    while (s < end) {
        if (*s == '<' && s + 1 < end && (s[1] == '/' || s[1] == '!' || (s[1] | 32) >= 'a')) {
            bool closes = s[1] == '/';
            const char *name = s + 1 + closes, *to = memchr(s, '>', (size_t)(end - s));
            size_t k = 0;
            while (name + k < end && ((name[k] | 32) >= 'a' && (name[k] | 32) <= 'z' ? true : name[k] >= '1' && name[k] <= '6')) k++;
            char tag[12] = "";
            if (k < sizeof tag) memcpy(tag, name, k), tag[k] = 0;
            if (skip && closes && str_ieq(tag, skip)) skip = NULL;
            else for (int i = 0; !skip && !closes && i < COUNT(unseen); i++) if (str_ieq(tag, unseen[i])) skip = unseen[i];
            if (!skip && (str_ieq(tag, "td") || str_ieq(tag, "th")) && b.n && b.p[b.n - 1] != '\n' && b.p[b.n - 1] != ' ') buf_ch(&b, ' '); // 10 and 20 are not 1020
            for (int i = 0; !skip && i < COUNT(lines); i++) if (str_ieq(tag, lines[i]) && b.n && b.p[b.n - 1] != '\n') { buf_ch(&b, '\n'); break; }
            s = to ? to + 1 : end;
            continue;
        }
        if (skip) { s++; continue; }
        if (*s == '&') {
            bool known = false;
            for (int i = 0; i < COUNT(signs) && !known; i++) {
                size_t k = strlen(signs[i].name);
                known = (size_t)(end - s) > k && !memcmp(s + 1, signs[i].name, k);
                if (known) buf_str(&b, signs[i].is), s += k + 1;
            }
            if (known) continue;
        }
        bool space = strchr(" \t\r\n", *s) != NULL;
        if (!space) buf_ch(&b, *s);
        else if (b.n && b.p[b.n - 1] != ' ' && b.p[b.n - 1] != '\n') buf_ch(&b, ' ');
        s++;
    }
    while (b.n && strchr(" \n", b.p[b.n - 1])) b.p[--b.n] = 0;
    Paras v = text_paras(e, b.p, (int)b.n, &(Para){.kind = P_BODY, .align = -1}, sty_of(e, sty_plain()));
    buf_free(&b);
    return v;
}
Paras html_paras(Editor *e, const char *s, int n, bool paste) { // where only the text counts
    size_t size = n < 0 ? s ? strlen(s) : 0 : (size_t)n;
    Paras v = {0};
    if (!size) return v;
    Buf ask = {0}, got = {0};
    buf_ch(&ask, (char)((paste ? ASK_PASTE : 0) | (e->rich ? ASK_RICH : 0)));
    buf_add(&ask, s, size);
    // For what is pasted. Letters of 20 KB take 3 ms, of 2 MB 0.2 s; three times as many busy programs as processors make that
    // 60 ms and 1 s. One that hangs may not hold the window for long, whatever its size
    bool ok = box_job(JOB_PASTE, ask.p, ask.n, NULL, MIN(1, .25 + (double)size / 4e6), &got, NULL) && wire_take(e, (const u8 *)got.p, got.n, &v);
    buf_free(&ask);
    buf_free(&got);
    if (ok) return v;
    log_msg("HTML of %zu bytes could not be read in the box: only its words are kept", size);
    return words_only(e, s, size);
}

// ── A box that is late ──────────────────────────────────────────
// A letter, a signature, a template that somebody has written, and that is to be written on. The window waits a moment for the box, then
// the words alone are shown and the box goes on. Until it is done nothing can be changed, so nothing is lost: see Late
typedef struct HtmlJob {
    pthread_mutex_t lock; pthread_cond_t done;
    Buf ask, got;
    double seconds;
    u64 editor;
    bool ok, over, left; // left: nobody waits any more, the answer comes by the loop
    bool stop;           // nobody wants it any more
} HtmlJob;
double html_patience = .1;

static void job_free(HtmlJob *j) {
    pthread_mutex_destroy(&j->lock), pthread_cond_destroy(&j->done);
    buf_free(&j->ask), buf_free(&j->got);
    free(j);
}
static int text_end(const Editor *e) { return offset_of(e, (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n}); }
// Where the words of a part stand now: what is written since stands behind them, or before them, or both, but not among them. -1: nobody knows; -2: they were taken back
static int part_at(Editor *e, const Late *l) {
    Buf b = {0};
    buf_str(&b, "");
    editor_text(e, &b);
    int n = l->to - l->from, tail = l->size - l->from, found = -1;
    if ((int)b.n >= l->to && !memcmp(b.p, l->text, (size_t)l->to)) found = l->from;
    else if ((int)b.n >= tail && !memcmp(b.p + b.n - tail, l->text + l->from, (size_t)tail)) found = (int)b.n - tail;
    else if (n >= 4) {
        const char *one = memmem(b.p, b.n, l->text + l->from, (size_t)n);
        if (one && !memmem(one + 1, b.n - (size_t)(one + 1 - b.p), l->text + l->from, (size_t)n)) found = (int)(one - b.p);
    }
    if (found < 0 && (int)b.n == l->size - n && !memcmp(b.p, l->text, (size_t)l->from) && !memcmp(b.p + l->from, l->text + l->to, (size_t)(l->size - l->to))) found = -2;
    buf_free(&b);
    return found;
}
static void only_told(Editor *e) { // that words are left without their looks, until the next change
    late_end(e);
    e->late = xcalloc(1, sizeof *e->late);
    e->late->insert = true;
    e->late->version = e->version;
}
static void part_done(Editor *e, Paras *v) {
    Late *l = e->late;
    bool left = l->left, last = l->stepped && l->version == e->version;
    int size = l->to - l->from, at_ = last ? l->from : part_at(e, l);
    if (!v->n && size) at_ = -1; // it has nothing to say about these words
    if (at_ < 0) { paras_free(v); if (at_ == -2 && !left) late_end(e); else only_told(e); return; }
    int from = offset_of(e, e->a), to = offset_of(e, e->c), all = text_end(e);
    bool ended = l->to == l->size || l->text[l->to] == '\n'; // what was typed behind them goes on in the last paragraph of what comes, an item of a list say
    late_end(e);
    e->mode = M_NONE, e->busy = (Pos){-1, 0};
    if (last) editor_undo(e); // as if it had been in time
    step_begin(e, STEP_OTHER);
    if (!last) {
        Pos a = pos_of(e, at_), b = pos_of(e, at_ + size), end = {b.p, at(e, b.p)->n};
        Paras tail = {0};
        if (ended && !pos_eq(b, end)) tail = doc_copy(e, b, end);
        set_sel(e, a, tail.n ? end : b);
        put_paras(e, v);
        if (tail.n) cmd_replace(e, &tail);
    } else put_paras(e, v);
    step_end(e);
    step_close(e);
    int more = text_end(e) - all; // the cursor stays where it was among the words written since
    from = from >= at_ + size ? from + more : MIN(from, at_), to = to >= at_ + size ? to + more : MIN(to, at_);
    set_sel(e, pos_of(e, from), pos_of(e, to));
    pictures_load(e);
    if (left) only_told(e);
}
static void job_done(void *user) {
    HtmlJob *j = user;
    Editor *e = editor_by_serial((void *)(uintptr_t)j->editor);
    if (e && e->late && e->late->job == j) {
        Late *l = e->late;
        Paras v = {0};
        l->job = NULL;
        bool good = j->ok && wire_take(e, (const u8 *)j->got.p, j->got.n, &v);
        if (good && l->insert) part_done(e, &v);
        else if (good) { // for everybody else it is the text that was set all the time
            u64 version = e->version;
            int from = offset_of(e, e->a), to = offset_of(e, e->c), all = offset_of(e, (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n});
            fresh(e, &v);
            e->version = e->seen = version;
            buf_free(&e->plain);
            e->told = 0;
            int now = offset_of(e, (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n});
            set_sel(e, pos_of(e, from == all ? now : from), pos_of(e, to == all ? now : to));
            pictures_load(e);
        } else {
            log_msg("HTML of %zu bytes could not be read in the box: it is kept, and its words are shown", l->n);
            if (l->empty) { // now they are needed
                u64 version = e->version;
                Paras w = words_only(e, l->html, l->n);
                fresh(e, &w);
                e->version = e->seen = version, l->empty = false;
            }
            if (l->insert && l->version != e->version) { // one has gone on writing since: it has to be said all the same, unless it was taken back
                if (part_at(e, l) == -2) late_end(e);
                else l->version = e->version, l->stepped = false;
            }
        }
        if (e->ui) ui_repaint(e->ui);
    }
    job_free(j);
}
static void *job_run(void *user) {
    HtmlJob *j = user;
    bool ok = box_job(JOB_PASTE, j->ask.p, j->ask.n, &j->stop, j->seconds, &j->got, NULL);
    pthread_mutex_lock(&j->lock);
    j->ok = ok, j->over = true;
    bool post = j->left;
    pthread_cond_signal(&j->done);
    pthread_mutex_unlock(&j->lock);
    if (post) loop_post(job_done, j);
    return NULL;
}
static HtmlJob *job_start(Editor *e, const char *s, size_t n, bool paste) {
    HtmlJob *j = xcalloc(1, sizeof *j);
    pthread_mutex_init(&j->lock, NULL), pthread_cond_init(&j->done, NULL);
    j->editor = e->serial;
    j->seconds = MIN(15, 10 + (double)n / 1e6);
    buf_ch(&j->ask, (char)((paste ? ASK_PASTE : 0) | (e->rich ? ASK_RICH : 0)));
    buf_add(&j->ask, s, n);
    pthread_t t;
    if (!pthread_create(&t, NULL, job_run, j)) pthread_detach(t);
    else j->over = true;
    return j;
}
static bool job_wait(HtmlJob *j, double seconds) { // false: it goes on by itself
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    i64 ns = until.tv_nsec + (i64)(seconds * 1e9);
    until.tv_sec += ns / 1000000000, until.tv_nsec = ns % 1000000000;
    pthread_mutex_lock(&j->lock);
    while (!j->over && !pthread_cond_timedwait(&j->done, &j->lock, &until)) {}
    bool over = j->over;
    j->left = !over;
    pthread_mutex_unlock(&j->lock);
    return over;
}
void late_end(Editor *e) {
    if (!e->late) return;
    if (e->late->job) __atomic_store_n(&e->late->job->stop, true, __ATOMIC_RELAXED); // it ends within milliseconds, and is freed by the loop
    free(e->late->html), free(e->late->text), free(e->late);
    e->late = NULL;
}
// Asks the box and waits a moment. NULL: it is over, *whole says whether v is all of it or the words; else v is the words, and the job goes on
static HtmlJob *read_html(Editor *e, const char *html, size_t n, bool paste, Paras *v, bool *whole) {
    static double was_late; // the letter was: its signature need not hold the window as long again
    HtmlJob *j = job_start(e, html, n, paste);
    bool over = job_wait(j, was_late && now_s() - was_late < 2 ? html_patience / 5 : html_patience);
    *whole = over && j->ok && wire_take(e, (const u8 *)j->got.p, j->got.n, v);
    if (over) job_free(j), j = NULL;
    else was_late = now_s();
    if (!*whole) *v = words_only(e, html, n);
    if (over && !*whole) log_msg("HTML of %zu bytes could not be read in the box: it is kept, and its words are shown", n);
    return j;
}
static void late_begin(Editor *e, Late l) {
    l.left = l.insert && e->late && e->late->insert && (e->late->job || e->late->left);
    late_end(e);
    l.html = xstrndup(l.html, l.n), l.since = now_s(), l.version = e->version;
    e->late = xcalloc(1, sizeof *e->late);
    *e->late = l;
}
void editor_set_html_late(Editor *e, const char *html, int n) {
    size_t size = n < 0 ? html ? strlen(html) : 0 : (size_t)n;
    if (!size || !e->rich) { editor_set_html(e, html, n); return; }
    Paras v = words_only(e, "", 0);
    fresh(e, &v);
    late_begin(e, (Late){.html = (char *)html, .n = size, .job = job_start(e, html, size, false), .empty = true});
    if (job_wait(e->late->job, 0)) loop_post(job_done, e->late->job);
}
bool editor_set_html(Editor *e, const char *html, int n) {
    size_t size = n < 0 ? html ? strlen(html) : 0 : (size_t)n;
    Paras v = {0};
    bool whole = true;
    HtmlJob *j = size ? read_html(e, html, size, false, &v, &whole) : NULL;
    if (!e->rich) { // only the words were wanted
        Buf b = {0};
        paras_plain(e, &v, 0, v.n, &b);
        paras_free(&v);
        editor_set_text(e, b.p ? b.p : "", (int)b.n);
        buf_free(&b);
        if (j) __atomic_store_n(&j->stop, true, __ATOMIC_RELAXED);
        return true;
    }
    fresh(e, &v);
    if (!whole) late_begin(e, (Late){.html = (char *)html, .n = size, .job = j});
    pictures_load(e);
    return true;
}
void put_html(Editor *e, const char *s, int n, bool paste) {
    size_t size = n < 0 ? strlen(s) : (size_t)n;
    if (locked(e) || !size) return;
    Paras v = {0};
    if (!e->rich || at(e, sel_from(e).p)->kind == P_CODE || e->opt.single_line) { v = html_paras(e, s, n, paste); put_paras(e, &v); return; }
    bool whole;
    HtmlJob *j = read_html(e, s, size, paste, &v, &whole);
    u64 version = e->version;
    int from = offset_of(e, sel_from(e));
    put_paras(e, &v);
    if (!whole) {
        Buf b = {0};
        buf_str(&b, "");
        editor_text(e, &b);
        late_begin(e, (Late){.html = (char *)s, .n = size, .job = j, .insert = true, .paste = paste, .stepped = e->version != version,
                             .text = b.p, .size = (int)b.n, .from = from, .to = MAX(from, offset_of(e, e->c))});
    }
    pictures_load(e);
}
bool editor_part_coming(const Editor *e) { return e->late && e->late->insert && e->late->job; }
bool editor_part_lost(Editor *e) {
    if (!e->late || !e->late->insert || e->late->job || e->late->said) return false;
    return e->late->said = true;
}
bool late_shown(const Editor *e) { return e->late && !e->late->open && !(e->late->insert && !e->late->job && e->late->closed); }
float editor_late_bar(UI *ui, Id id, Id text, Editor *const *v, int n, Rect r, bool letter, bool draw) {
    bool reads = false, kept = false, lost = false, again = false;
    double wait = 99;
    for (int i = 0; i < n; i++) {
        // Whoever pastes types on: the line stays until it is closed, or the words have been taken back
        if (v[i] && v[i]->late && v[i]->late->insert && !v[i]->late->job && v[i]->late->n && v[i]->late->looked != v[i]->version) {
            v[i]->late->looked = v[i]->version;
            if (part_at(v[i], v[i]->late) == -2) late_end(v[i]);
        }
        const Late *l = v[i] && late_shown(v[i]) ? v[i]->late : NULL;
        if (!l) continue;
        if (l->job) reads = true, wait = MIN(wait, l->since + .4 - now_s()); // what comes at once is not worth a word
        else if (l->insert) lost = true, again |= l->n > 0;
        else kept = again = true;
    }
    if (reads && !kept && !lost && letter) return 0;
    if (reads && !kept && !lost && wait > 0) { if (draw) ui_repaint_in(ui, wait + .01); return 0; }
    if (!reads && !kept && !lost) return 0;
    const Theme *t = ui->t;
    const char *say = kept ? letter ? ui_tr("The formatting and the pictures could not be loaded here. They are still in the letter.")
                                    : ui_tr("The formatting and the pictures could not be loaded here. They are kept as they were.")
                    : lost ? ui_tr("Only the words were put in. The formatting and the pictures are missing.") : ui_tr("The formatting and the pictures are still being loaded.");
    TextStyle st = ui_type(ui, T_SMALL);
    Rect words = {r.x + 24, r.y, MAX(r.w - 24 - 32, 40), 0};
    words.h = dl_paragraph(NULL, st, words, 18, 5, 0, say, -1);
    float h = words.h + 10;
    if (draw) {
        dl_icon(ui->d, kept || lost ? IC_WARNING : IC_INFO, r.x, r.y + 1, 16, kept || lost ? t->warn : t->text2);
        dl_paragraph(ui->d, st, words, 18, 5, kept || lost ? t->text : t->text2, say, -1);
        ui_access(ui, ui_sub(id, 'l'), words, "status", say, NULL);
        if (lost && !kept && ui_icon_button(ui, ui_sub(id, 'x'), (Rect){r.x + r.w - 28, r.y - 5, 28, 28}, IC_CLOSE, ui_tr("Close"), BTN_SMALL)) {
            for (int i = 0; i < n; i++) if (v[i] && v[i]->late && v[i]->late->insert && !v[i]->late->job) v[i]->late->closed = true;
            ui_focus(ui, text), ui_repaint(ui);
        }
    }
    if (!again) return h;
    const char *retry = ui_tr("Try again"), *take = ui_tr("Remove them and edit");
    float a = ui_button_width(ui, IC_NONE, retry, 0), b = ui_button_width(ui, IC_NONE, take, BTN_QUIET);
    bool wraps = kept && a + 8 + b > words.w;
    if (draw) {
        Rect one = {words.x, r.y + words.h + 8, a, 28}, two = wraps ? (Rect){words.x, one.y + 34, b, 28} : (Rect){words.x + a + 8, one.y, b, 28};
        bool go = ui_button(ui, ui_sub(id, 'r'), one, IC_NONE, retry, 0), enough = kept && ui_button(ui, ui_sub(id, 'w'), two, IC_NONE, take, BTN_QUIET);
        for (int i = 0; (go || enough) && i < n; i++) {
            Late *l = v[i] && late_shown(v[i]) ? v[i]->late : NULL;
            if (!l || l->job || !l->n) continue;
            if (enough) { l->open = !l->insert; continue; }
            l->job = job_start(v[i], l->html, l->n, l->paste);
            l->since = now_s();
            l->said = false;
            if (job_wait(l->job, 0)) loop_post(job_done, l->job);
        }
        if (go || enough) ui_focus(ui, text), ui_repaint(ui);
    }
    return h + 8 + 28 + (wraps ? 34 : 0) + 4;
}
float late_bar(UI *ui, Id id, Editor *e, Rect r, bool act) { return e->opt.late_elsewhere ? 0 : editor_late_bar(ui, id, id, &e, 1, r, false, act); }
void editor_late_foot(UI *ui, Id id, Editor *const *v, int n, Rect r) {
    double wait = 99;
    for (int i = 0; i < n; i++) if (v[i] && v[i]->late && v[i]->late->job && !v[i]->late->open) wait = MIN(wait, v[i]->late->since + .4 - now_s());
    if (wait > 90) return;
    if (wait > 0) { ui_repaint_in(ui, wait + .01); return; } // what comes at once is not worth a word
    const char *say = ui_tr("The formatting and the pictures are still being loaded.");
    Rect at = cut_bottom(&r, ui_line(ui, 18) + 8), words = {at.x + 24, at.y, at.w - 24, at.h};
    dl_rect(ui->d, at, ui->t->sheet, 0);
    dl_icon(ui->d, IC_INFO, at.x, at.y + at.h / 2 - 8, 16, ui->t->text2);
    ui_text(ui, words, T_SMALL, ui->t->text2, -1, say);
    ui_access(ui, id, words, "status", say, NULL);
}
