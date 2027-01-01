#include "base/loop.h"
#include "crypto/crypto.h"
#include "draw/image_box.h"
#include "ui/edit_int.h"
#include <math.h>
#include <pthread.h>

// ── Life ────────────────────────────────────────────────────────
static Vec(Editor *) live; // answers from the clipboard may come when an editor is gone
static u64 serials;

Editor *editor_new(bool rich) {
    Editor *e = xcalloc(1, sizeof *e);
    e->rich = rich;
    e->markdown = rich;
    e->typing = -1;
    e->goal = -1;
    e->serial = ++serials;
    e->pre.secret = e->plain.secret = true; // it may be the editor of a password: see para_unref
    sty_of(e, sty_plain()); // number 0
    doc_reset(e, &(Paras){0});
    e->seen = e->version;
    vec_push(&live, e);
    return e;
}
static void pics_stop(u64 editor);
static void forget_pictures(Editor *e) {
    pics_stop(e->serial);
    for (int i = 1; i < e->pics.n; i++) {
        free(e->pics.v[i].src);
        free(e->pics.v[i].alt);
        image_free(e->pics.v[i].own);
    }
    vec_free(&e->pics);
}
void editor_free(Editor *e) {
    if (!e) return;
    for (int i = 0; i < live.n; i++) if (live.v[i] == e) { vec_del(&live, i); break; }
    if (!live.n) vec_free(&live);
    doc_reset(e, &(Paras){0});
    paras_free(&e->doc);
    para_unref(e->shown);
    vec_free(&e->steps);
    vec_free(&e->stys);
    free(e->sty_hash);
    for (int i = 0; i < e->links.n; i++) free(e->links.v[i]);
    vec_free(&e->links);
    forget_pictures(e);
    late_end(e);
    for (int i = 0; i < e->grid.n; i++) { free(e->grid.v[i].x); free(e->grid.v[i].y); free(e->grid.v[i].of); }
    vec_free(&e->grid);
    vec_free(&e->box);
    vec_free(&e->number);
    free(e->words);
    buf_free(&e->pre);
    buf_free(&e->link);
    buf_free(&e->plain);
    free(e);
}
void editors_leave(UI *ui) {
    for (int i = 0; i < live.n; i++) if (live.v[i]->ui == ui) live.v[i]->ui = NULL;
}
void fresh(Editor *e, Paras *v) {
    late_end(e);
    doc_reset(e, v);
    e->seen = e->version; // nobody has to be told what they have just said
    e->mode = M_NONE;
    if (e->pre.n) buf_free(&e->pre);
    e->busy = (Pos){-1, 0};
}
void editor_set_text(Editor *e, const char *text, int n) {
    Paras v = text_paras(e, text, n, &(Para){.kind = P_BODY, .align = -1}, 0);
    fresh(e, &v);
}
void editor_set_markdown(Editor *e, bool on) { e->markdown = on; }
void editor_set_open_link(Editor *e, void (*open)(const char *, void *), void *user) { e->open = open; e->open_user = user; }
void editor_set_spell(Editor *e, bool (*ok)(const char *, int, void *), void *user) {
    static int run; // paragraphs remember by which one they were checked
    e->ok = ok;
    e->ok_user = user;
    e->spell_run = ++run;
    if (e->words) memset(e->words, 0, (size_t)e->capwords * sizeof *e->words);
    e->nwords = 0;
}

// ── Pictures ────────────────────────────────────────────────────
// The ones that carry their own bytes are read by a thread that asks a box, one after the other. A letter from anybody can bring many that
// are small as files and huge as pictures, or that take long: each editor has one on its way at a time, two seconds and a
// second more for every 15 MB, and room for a few hundred megabytes. The others stay the frames they are until then
enum { PIC_WIDE = 1600, PIC_AREA = 4 << 20, PIC_ROOM = 384 << 20, PIC_FILE = 200 << 20 };
#define PIC_WORK 2000000000
typedef struct {
    u64 editor;
    int pic;           // 0: pasted, to be put in when it can be read
    char *src;         // the address with the bytes in it
    Buf data;          // of a pasted one, src is made of it
    char mime[32];
    Image *im;
    float w, h;        // before it was scaled down
    i64 worked;
    bool stop;         // the editor is gone
    bool lost; int tries; // the box gave no answer, which says nothing about the picture
} PicJob;
static struct { pthread_mutex_t lock; pthread_cond_t more; Vec(PicJob *) jobs; PicJob *now; bool running; } pw =
    {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER};

static void job_free(PicJob *j) {
    image_free(j->im);
    buf_free(&j->data);
    free(j->src);
    free(j);
}
static void pic_arrived(void *user);
static void *pic_thread(void *unused) {
    for (;;) {
        pthread_mutex_lock(&pw.lock);
        while (!pw.jobs.n) pthread_cond_wait(&pw.more, &pw.lock);
        PicJob *j = pw.now = pw.jobs.v[0];
        vec_del(&pw.jobs, 0);
        pthread_mutex_unlock(&pw.lock);
        if (j->pic) {
            char type[48];
            data_url(j->src, strlen(j->src), type, &j->data);
        }
        // To what a letter can show: one frame, no wider than its text ever is
        ImageGot got = {0};
        if (j->data.n) j->im = image_foreign(j->data.p, j->data.n, &(ImageAsk){.most_w = PIC_WIDE, .most_area = PIC_AREA, .first = true, .stop = &j->stop}, &got);
        j->w = (float)got.w, j->h = (float)got.h, j->lost = got.lost;
        if (!j->pic && j->im) {
            Buf src = {0};
            buf_fmt(&src, "data:%s;base64,", j->mime);
            base64_encode(j->data.p, j->data.n, false, &src);
            j->src = src.p;
        }
        j->worked = MAX((i64)(got.cpu * 1e9) - 65 * (i64)j->data.n, 0);
        if (j->pic || !j->lost) buf_free(&j->data);
        pthread_mutex_lock(&pw.lock);
        pw.now = NULL;
        pthread_mutex_unlock(&pw.lock);
        loop_post(pic_arrived, j);
    }
    return unused;
}
static void pic_push(PicJob *j) {
    pthread_mutex_lock(&pw.lock);
    if (!pw.running) {
        pthread_t t;
        pw.running = pthread_create(&t, NULL, pic_thread, NULL) == 0;
        if (pw.running) pthread_detach(t);
    }
    vec_push(&pw.jobs, j);
    pthread_cond_signal(&pw.more);
    pthread_mutex_unlock(&pw.lock);
}
static void pics_stop(u64 editor) { // what is being read stops within milliseconds, what waits never begins
    pthread_mutex_lock(&pw.lock);
    if (pw.now && pw.now->editor == editor) __atomic_store_n(&pw.now->stop, true, __ATOMIC_RELAXED);
    for (int i = pw.jobs.n - 1; i >= 0; i--) if (pw.jobs.v[i]->editor == editor) { job_free(pw.jobs.v[i]); vec_del(&pw.jobs, i); }
    if (!pw.jobs.n) vec_free(&pw.jobs);
    pthread_mutex_unlock(&pw.lock);
}
void pictures_load(Editor *e) {
    size_t held = 0;
    for (int i = 1; i < e->pics.n; i++) {
        const Picture *p = &e->pics.v[i];
        if (p->state == PIC_WAIT) return;
        if (p->own) held += (size_t)p->own->w * (size_t)p->own->h * 4;
    }
    for (int i = 1; i < e->pics.n; i++) {
        Picture *p = &e->pics.v[i];
        if (p->state != PIC_NEW || p->im || !str_istarts(p->src, "data:image/")) continue;
        size_t n = strlen(p->src);
        if (e->pic_worked > PIC_WORK || held > PIC_ROOM || n > PIC_FILE) { p->state = PIC_BAD; continue; }
        p->state = PIC_WAIT;
        PicJob *j = xcalloc(1, sizeof *j);
        *j = (PicJob){.editor = e->serial, .pic = i, .src = xstrndup(p->src, n)};
        pic_push(j);
        return;
    }
}
void editor_set_image(Editor *e, const char *cid, const Image *im) {
    for (int i = 1; i < e->pics.n; i++) {
        const char *src = e->pics.v[i].src;
        if (strcmp(src, cid) && !(str_istarts(src, "cid:") && !strcmp(src + 4, cid))) continue;
        if (e->pics.v[i].im == im) return;
        e->pics.v[i].im = im;
        e->pic_serial++;
        e->key = 0;
        if (e->ui) ui_repaint(e->ui);
        return;
    }
    if (!e->late || !im) return;
    Buf src = {0}; // it is ready before the letter that it stands in
    buf_fmt(&src, "%s%s", str_istarts(cid, "cid:") ? "" : "cid:", cid);
    int k = pic_of(e, src.p, "", 0, 0);
    e->pics.v[k].im = im;
    buf_free(&src);
}
void editor_pictures_out(Editor *e, void (*take)(const char *mime, const void *p, size_t n, char cid[64], void *user), void *user) {
    for (int i = 1; i < e->pics.n; i++) {
        const char *src = e->pics.v[i].src;
        const bool bytes = str_istarts(src, "data:"); // of whatever type it calls itself: only its bytes say what it is
        bool stands = false;
        for (int p = 0; bytes && p < e->doc.n && !stands; p++) for (int k = 0; k < at(e, p)->nspan; k++) stands |= STY(e, at(e, p)->span[k].sty).pic == i;
        if (!stands) continue;
        char mime[48], cid[64] = "";
        Buf data = {0}, now = {0};
        if (data_url(src, strlen(src), mime, &data)) take(mime, data.p, data.n, cid, user);
        buf_free(&data);
        if (!*cid) continue;
        buf_fmt(&now, "cid:%s", cid);
        free(e->pics.v[i].src);
        e->pics.v[i].src = now.p;
    }
}
static void insert_picture(Editor *e, const char *src, const Image *im, Image *own, int width) {
    if (locked(e)) { image_free(own); return; }
    int k = pic_of(e, src, "", 0, 0);
    if (own && !e->pics.v[k].im) e->pics.v[k].own = own, own = NULL, im = e->pics.v[k].own;
    if (im && !e->pics.v[k].im) e->pics.v[k].im = im;
    image_free(own);
    e->pic_serial++;
    Sty s = sty_plain();
    s.pic = k;
    s.pic_w = width > 0 ? (float)width : im ? (float)MIN(im->w, 600) : 0;
    Paras v = {0};
    vec_push(&v, para_new(P_BODY));
    para_add(v.v[0], OBJ, 3, sty_of(e, s));
    cmd_replace(e, &v);
}
void editor_insert_image(Editor *e, const char *cid, const Image *im, int width) {
    if (!e->rich) return;
    Buf src = {0};
    if (cid && *cid) {
        if (!strchr(cid, ':')) buf_str(&src, "cid:");
        buf_str(&src, cid);
        insert_picture(e, src.p, im, NULL, width);
    } else if (im) {
        Buf png = {0};
        Image *own = im->w > 1600 ? image_scale(im, 1600, MAX(1, im->h * 1600 / im->w)) : image_scale(im, im->w, im->h);
        png_encode(own->px, own->w, own->h, own->w, &png);
        buf_str(&src, "data:image/png;base64,");
        base64_encode(png.p, png.n, false, &src);
        insert_picture(e, src.p, NULL, own, width);
        buf_free(&png);
    }
    buf_free(&src);
}

// ── HTML from outside ───────────────────────────────────────────
void put_paras(Editor *e, Paras *v) {
    const Para *t = at(e, sel_from(e).p);
    if (!v->n) { paras_free(v); return; }
    if (!e->rich || t->kind == P_CODE || e->opt.single_line) { // only its text fits here
        Buf b = {0};
        paras_text(v, 0, v->n, &b);
        paras_free(v);
        editor_insert_text(e, b.p ? b.p : "", (int)b.n);
        buf_free(&b);
        return;
    }
    for (int i = 0; i < v->n; i++) v->v[i]->quote = (u8)MIN(8, v->v[i]->quote + t->quote);
    if (t->quote && t->n) v->v[0]->quote = t->quote;
    cmd_replace(e, v);
}
void editor_insert_html(Editor *e, const char *s, int n) { put_html(e, s, n, false); }

// ── Clipboard ───────────────────────────────────────────────────
#define OURS "<meta charset=\"utf-8\"><meta name=\"generator\" content=\"" APP_NAME "\">"
Editor *editor_by_serial(void *user) {
    for (int i = 0; i < live.n; i++) if (live.v[i]->serial == (u64)(uintptr_t)user) return live.v[i];
    return NULL;
}
u64 editor_number(const Editor *e) { return e ? e->serial : 0; }
Editor *editor_numbered(u64 number) { return number ? editor_by_serial((void *)(uintptr_t)number) : NULL; }
static void said(Editor *e) { if (e->ui) ui_repaint(e->ui); }
enum { PIC_TRIES = 4 }; // one that kills every box is given up: 1, 4 and 16 seconds after the time before
static double pic_pause(int tries) { return pow(4, tries - 1); }
static void pics_again(void *user) {
    Editor *e = editor_by_serial(user);
    for (int i = 1; e && i < e->pics.n; i++) if (e->pics.v[i].state == PIC_LOST) e->pics.v[i].state = PIC_NEW;
    if (e) pictures_load(e);
}
static void pasted_again(void *user) {
    PicJob *j = user;
    if (editor_by_serial((void *)(uintptr_t)j->editor)) pic_push(j); else job_free(j);
}
static void pic_arrived(void *user) {
    PicJob *j = user;
    Editor *e = editor_by_serial((void *)(uintptr_t)j->editor);
    if (e && j->pic) {
        Picture *p = &e->pics.v[j->pic];
        e->pic_worked += j->worked;
        p->state = PIC_BAD;
        if (j->lost && ++p->tries < PIC_TRIES) p->state = PIC_LOST, loop_timer(pic_pause(p->tries), pics_again, (void *)(uintptr_t)e->serial);
        if (j->im && !p->im) {
            int first = -1;
            float was = e->ui ? lay_place(e, &first) : 0;
            p->im = p->own = j->im;
            p->nw = j->w;
            p->nh = j->h;
            j->im = NULL;
            e->pic_serial++;
            if (e->ui) e->moved += lay_place(e, &first) - was;
        }
        pictures_load(e);
        said(e);
    } else if (e && j->im && !e->opt.readonly) {
        insert_picture(e, j->src, NULL, j->im, (int)MIN(j->w, 600));
        j->im = NULL;
        said(e);
    } else if (e && j->lost && ++j->tries < PIC_TRIES) { loop_timer(pic_pause(j->tries), pasted_again, j); return; }
    else if (e && e->ui && !j->pic && !j->im) ui_toast(e->ui, ui_tr("This file could not be read."), NULL, NULL, NULL);
    job_free(j);
}
static void paste_text(Editor *e, const char *s, int n, bool links) {
    Pos a = sel_from(e), b = sel_to(e);
    if (e->rich && links && a.p == b.p && a.b < b.b && !memchr(s, '\n', (size_t)n) && link_scan(s, n) == n) { // an address on chosen words: a link
        char *url = xstrndup(s, (size_t)n);
        editor_set_link(e, url);
        free(url);
        return;
    }
    Paras v = text_paras(e, s, n, at(e, a.p), 0);
    if (e->rich && links) link_paras(e, &v);
    cmd_replace(e, &v);
}
static void on_paste(const char *mime, const void *data, size_t size, void *user) {
    Editor *e = editor_by_serial(user);
    if (e && e->ui) ui_hold(e->ui, false);
    if (!e || !data || e->opt.readonly || !mime) return;
    int n = (int)MIN(size, (size_t)64 << 20);
    if (str_starts(mime, "image/")) {
        if (size > PIC_FILE) return;
        PicJob *j = xcalloc(1, sizeof *j);
        *j = (PicJob){.editor = e->serial};
        snprintf(j->mime, sizeof j->mime, "%s", mime);
        buf_add(&j->data, data, size);
        pic_push(j);
        return; // it goes in where the cursor is then
    } else if (str_istarts(mime, "text/html")) put_html(e, data, n, !str_starts(data, OURS));
    else paste_text(e, data, n, true);
    said(e);
}
static void on_paste_plain(const char *mime, const void *data, size_t size, void *user) {
    Editor *e = editor_by_serial(user);
    if (e && e->ui) ui_hold(e->ui, false);
    if (!e || !data || e->opt.readonly) return;
    if (mime && str_istarts(mime, "text/html")) { // nothing else was offered
        Paras v = html_paras(e, data, (int)MIN(size, (size_t)64 << 20), true);
        Buf b = {.secret = true};
        paras_text(&v, 0, v.n, &b);
        paras_free(&v);
        paste_text(e, b.p ? b.p : "", (int)b.n, false);
        buf_free(&b);
    } else paste_text(e, data, (int)MIN(size, (size_t)64 << 20), false);
    said(e);
}
static void paste(Editor *e, bool plain) {
    static const char *const rich[] = {"text/html", "text/plain", "image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp", NULL};
    static const char *const picture[] = {"image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp", "text/html", NULL};
    static const char *const text[] = {"text/plain", "text/html", NULL};
    void *user = (void *)(uintptr_t)e->serial;
    if (e->ui) ui_hold(e->ui, true); // what is typed next comes after it
    if (plain || !e->rich || at(e, e->c.p)->kind == P_CODE) clip_get(text, on_paste_plain, user);
    else clip_get(clip_has("image/*") && !clip_has("text/plain") ? picture : rich, on_paste, user); // browsers copy a picture with HTML around it
}
static void copy(Editor *e) {
    if (!has_sel(e) || e->opt.password) return;
    Buf html = {0}, text = {.secret = e->opt.secret};
    editor_selected_text(e, &text);
    ClipItem items[3];
    int n = 0;
    if (e->opt.secret) items[n++] = CLIP_SECRET;
    if (e->rich) {
        buf_str(&html, OURS);
        editor_selected_html(e, &html);
        items[n++] = (ClipItem){"text/html", html.p, html.n};
    }
    items[n++] = (ClipItem){"text/plain", text.p, text.n};
    clip_set(items, n);
    buf_free(&html);
    buf_free(&text);
}
static void set_primary(Editor *e) {
    if (!has_sel(e) || e->opt.password || e->opt.secret) return;
    Buf t = {0};
    editor_selected_text(e, &t);
    clip_set_primary(t.p ? t.p : "");
    buf_free(&t);
}
static void cut_out(Editor *e) {
    if (!has_sel(e) || e->opt.password) return;
    copy(e);
    if (!e->opt.readonly) cmd_backspace(e, false);
}

// ── Moving the cursor ───────────────────────────────────────────
static Pos over_covered(Editor *e, Pos p) { // on to the next cell that is seen, in the direction in which one goes
    const bool back = p.p < e->c.p;
    int i = p.p;
    while (i >= 0 && i < e->doc.n && lay_covered(e, i)) i += back ? -1 : 1;
    return i == p.p ? p : i < 0 || i >= e->doc.n ? e->c : (Pos){i, back ? at(e, i)->n : 0};
}
static void go(Editor *e, Pos p, bool extend, bool eol) {
    p = over_covered(e, p);
    set_sel(e, extend ? e->a : p, p);
    e->eol = eol;
    e->busy = (Pos){-1, 0};
    step_close(e);
}
static void go_line(Editor *e, int dir, bool extend) {
    bool eol = e->eol;
    float goal = e->goal >= 0 ? e->goal : lay_caret(e, e->c, eol).x;
    Pos p = lay_vertical(e, e->c, &eol, goal, dir);
    go(e, p, extend, eol);
    e->goal = goal;
}
static void go_page(Editor *e, int dir, bool extend) {
    bool eol = e->eol;
    Rect c = lay_caret(e, e->c, eol);
    float goal = e->goal >= 0 ? e->goal : c.x;
    Pos p = lay_hit(e, goal, c.y + c.h / 2 + (float)dir * MAX(100, MIN(e->ui->h * .7f, e->height)), &eol);
    go(e, p, extend, eol);
    e->goal = goal;
}
static bool arrows(Editor *e, int key, int mods) {
    bool shift = mods & MOD_SHIFT, ctrl = mods & MOD_CTRL, eol = e->eol;
    Pos end = {e->doc.n - 1, at(e, e->doc.n - 1)->n}, p = e->c;
    if (mods & ~(MOD_SHIFT | MOD_CTRL)) return false;
    switch (key) {
    case KEY_LEFT: case KEY_RIGHT: {
        bool left = key == KEY_LEFT;
        const Para *q = at(e, p.p);
        if (!ctrl && text_base_dir(q->s, q->n) > 0) left = !left; // where the letters run the other way, so do the arrows
        if (!shift && !ctrl && has_sel(e)) p = left ? sel_from(e) : sel_to(e);
        else p = ctrl ? (left ? word_left(e, p) : word_right(e, p)) : left ? char_left(e, p) : char_right(e, p);
        go(e, p, shift, false);
        return true;
    }
    case KEY_UP: case KEY_DOWN:
        if (e->opt.single_line) return false;
        if (ctrl && key == KEY_UP) go(e, (Pos){p.b ? p.p : MAX(0, p.p - 1), 0}, shift, false);
        else if (ctrl) go(e, p.p + 1 < e->doc.n ? (Pos){p.p + 1, 0} : end, shift, false);
        else go_line(e, key == KEY_UP ? -1 : 1, shift);
        return true;
    case KEY_PGUP: case KEY_PGDN:
        if (ctrl || e->opt.single_line) return false;
        go_page(e, key == KEY_PGUP ? -1 : 1, shift);
        return true;
    case KEY_HOME: case KEY_END:
        if (ctrl) go(e, key == KEY_HOME ? (Pos){0, 0} : end, shift, false);
        else { p = lay_edge(e, p, &eol, key == KEY_END); go(e, p, shift, eol); }
        return true;
    default: return false;
    }
}
static void open_link_box(Editor *e, Id id);
static bool key_taken(Editor *e, Id id, int key, int mods) {
    bool ctrl = mods & MOD_CTRL, shift = mods & MOD_SHIFT, edit = !e->opt.readonly, rich = edit && e->rich;
    if (arrows(e, key, mods)) return true;
    if (mods == MOD_CTRL && key == 'a') { go(e, (Pos){0, 0}, false, false); go(e, (Pos){e->doc.n - 1, at(e, e->doc.n - 1)->n}, true, false); e->reveal = false; return true; }
    if (mods == MOD_CTRL && (key == 'c' || key == KEY_INSERT)) { copy(e); return true; }
    if (!edit) return locked(e) && (key == KEY_BACKSPACE || key == KEY_DELETE || key == KEY_ENTER); // it is a text that is written on, only not yet
    if ((mods == MOD_CTRL && key == 'x') || (mods == MOD_SHIFT && key == KEY_DELETE)) { cut_out(e); return true; }
    if ((mods == MOD_CTRL && key == 'v') || (mods == MOD_SHIFT && key == KEY_INSERT)) { paste(e, false); return true; }
    if (ctrl && shift && key == 'v') { paste(e, true); return true; }
    if (mods == MOD_CTRL && key == 'z') { editor_undo(e); return true; }
    if ((ctrl && shift && key == 'z') || (mods == MOD_CTRL && key == 'y')) { editor_redo(e); return true; }
    if (key == KEY_BACKSPACE && !(mods & ~(MOD_CTRL | MOD_SHIFT))) { cmd_backspace(e, ctrl); return true; }
    if (key == KEY_DELETE && !(mods & ~MOD_CTRL)) { cmd_delete(e, ctrl); return true; }
    if (key == KEY_ENTER && !(mods & ~MOD_SHIFT) && !e->opt.single_line) { cmd_enter(e, shift); return true; }
    if (key == KEY_TAB && !(mods & ~MOD_SHIFT)) return cmd_tab(e, shift);
    if (!rich) return false;
    if (mods == MOD_CTRL) switch (key) {
        case 'b': editor_toggle(e, ST_BOLD); return true;
        case 'i': editor_toggle(e, ST_ITALIC); return true;
        case 'u': editor_toggle(e, ST_UNDERLINE); return true;
        case 'k': open_link_box(e, id); return true;
        case '\\': editor_clear_format(e); return true;
        case '[': editor_indent(e, -1); return true;
        case ']': editor_indent(e, 1); return true;
        default: return false;
    }
    if (ctrl && shift && !(mods & MOD_ALT)) switch (key) {
        case '7': editor_set_para(e, P_NUMBER); return true;
        case '8': editor_set_para(e, P_BULLET); return true;
        case '9': editor_set_para(e, P_QUOTE); return true;
        case 'x': editor_toggle(e, ST_STRIKE); return true;
        case 'l': editor_align(e, -1); return true;
        case 'e': editor_align(e, 0); return true;
        case 'r': editor_align(e, 1); return true;
        default: return false;
    }
    if (mods == (MOD_CTRL | MOD_ALT) && key >= '0' && key <= '3') { editor_set_para(e, key == '0' ? P_BODY : (ParaKind)(P_H1 + key - '1')); return true; }
    return false;
}

static void uncover(Editor *e) { // whatever was done, the cursor stands where one sees it
    if (e->ui && (lay_covered(e, e->a.p) || lay_covered(e, e->c.p))) set_sel(e, lay_shown(e, e->a), lay_shown(e, e->c));
}
static bool press_key(Editor *e, Id id, int key, int mods) { // true: taken
    const bool taken = key_taken(e, id, key, mods);
    uncover(e);
    return taken;
}

// ── The menu ────────────────────────────────────────────────────
int editor_table_menu(Editor *e, MenuItem *out, int max) {
    if (!editor_in_table(e) || e->opt.readonly) return 0;
    const MenuItem items[] = {
        {.label = ui_tr("Insert row above"), .id = TB_ROW_ABOVE}, {.label = ui_tr("Insert row below"), .id = TB_ROW_BELOW},
        {.label = ui_tr("Insert column left"), .id = TB_COL_LEFT}, {.label = ui_tr("Insert column right"), .id = TB_COL_RIGHT}, {0},
        {.label = ui_tr("Delete row"), .id = TB_DEL_ROW}, {.label = ui_tr("Delete column"), .id = TB_DEL_COL},
        {.label = ui_tr("Delete table"), .icon = IC_TRASH, .id = TB_DEL, .danger = true},
    };
    int n = MIN(max, COUNT(items));
    memcpy(out, items, (size_t)MAX(0, n) * sizeof *items);
    return MAX(0, n);
}
bool editor_menu_run(UI *ui, Editor *e, int id) {
    if (id < TB_ROW_ABOVE || id > TB_ALL) return false;
    if (id <= TB_DEL && !locked(e)) cmd_table(e, id), uncover(e);
    if (id == TB_CUT) cut_out(e);
    if (id == TB_COPY) copy(e);
    if (id == TB_PASTE || id == TB_PASTE_PLAIN) paste(e, id == TB_PASTE_PLAIN);
    if (id == TB_ALL) press_key(e, 0, 'a', MOD_CTRL);
    ui_repaint(ui);
    return true;
}
static void menu_view(UI *ui, Id id, Editor *e) {
    Id owner = ui_sub(id, 'M');
    if (!ui_menu_is_open(ui, owner)) return;
    bool no_sel = !has_sel(e) || e->opt.password, fixed = e->opt.readonly;
    MenuItem items[24] = {
        {.label = ui_tr("Cut"), .shortcut = "ctrl+x", .icon = IC_CUT, .id = TB_CUT, .disabled = no_sel || fixed},
        {.label = ui_tr("Copy"), .shortcut = "ctrl+c", .icon = IC_COPY, .id = TB_COPY, .disabled = no_sel},
        {.label = ui_tr("Paste"), .shortcut = "ctrl+v", .icon = IC_PASTE, .id = TB_PASTE, .disabled = fixed},
    };
    int n = 3;
    if (e->rich) items[n++] = (MenuItem){.label = ui_tr("Paste as plain text"), .shortcut = "ctrl+shift+v", .id = TB_PASTE_PLAIN, .disabled = fixed};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = ui_tr("Select all"), .shortcut = "ctrl+a", .id = TB_ALL};
    if (editor_in_table(e)) {
        items[n++] = (MenuItem){0};
        n += editor_table_menu(e, items + n, COUNT(items) - n);
    }
    int got = ui_menu(ui, owner, items, n, false);
    if (got) { editor_menu_run(ui, e, got); ui_focus(ui, id); }
}

// ── The link box ────────────────────────────────────────────────
static void open_link_box(Editor *e, Id id) {
    CharStyle s = editor_style(e);
    e->link.n = 0;
    buf_str(&e->link, s.link ? s.link : "");
    Id box = ui_sub(id, 'L');
    ui_popup_open(e->ui, box, e->caret);
    ui_focus(e->ui, ui_sub(box, 'f'));
}
static void link_view(UI *ui, Id id, Editor *e) {
    Id box = ui_sub(id, 'L');
    Rect r;
    if (!ui_popup_is_open(ui, box)) return;
    bool had = editor_style(e).link != NULL, done = false;
    float ok = ui_button_width(ui, IC_NONE, ui_tr("Apply"), BTN_PRIMARY), off = had ? ui_button_width(ui, IC_NONE, ui_tr("Remove"), BTN_QUIET) + 8 : 0;
    if (!ui_popup_begin(ui, box, 300 + ok + off, 48, &r)) return;
    r = inset(r, 8, 8);
    Rect apply = cut_right(&r, ok);
    cut_right(&r, 8);
    if (had) {
        if (ui_button(ui, ui_sub(box, 'r'), cut_right(&r, off - 8), IC_NONE, ui_tr("Remove"), BTN_QUIET)) { editor_set_link(e, NULL); done = true; }
        cut_right(&r, 8);
    }
    int f = ui_field(ui, ui_sub(box, 'f'), r, &e->link, (FieldOpt){.placeholder = ui_tr("Type or paste an address"), .icon = IC_LINK, .select_all_on_focus = true});
    if (ui_button(ui, ui_sub(box, 'a'), apply, IC_NONE, ui_tr("Apply"), BTN_PRIMARY) || f & FIELD_ENTER) {
        editor_set_link(e, e->link.p);
        done = true;
    }
    ui_popup_end(ui);
    if (done || f & FIELD_ESC) { ui_popup_close(ui, box); ui_focus(ui, id); }
}

// ── The pointer ─────────────────────────────────────────────────
static bool in_sel(const Editor *e, Pos p) { return has_sel(e) && pos_cmp(sel_from(e), p) <= 0 && pos_cmp(p, sel_to(e)) < 0; }
static void unit_at(const Editor *e, Pos p, int clicks, Pos *a, Pos *b) { // what 1, 2 or 3 clicks take
    *a = *b = p;
    const Para *q = at(e, p.p);
    if (clicks == 2) word_around(q, p.b, &a->b, &b->b);
    if (clicks >= 3) a->b = 0, b->b = q->n;
}
static bool picture_chosen(const Editor *e, Pos *p) {
    Pos a = sel_from(e), b = sel_to(e);
    if (a.p != b.p || b.b != a.b + 3 || memcmp(at(e, a.p)->s + a.b, OBJ, 3)) return false;
    *p = a;
    return true;
}
static int corner_at(const Editor *e, Rect r, float x, float y) { // 0..3 from the top left, clockwise; -1: none
    for (int i = 0; i < 4 && !e->opt.readonly; i++)
        if (fabsf(x - (r.x + (i == 1 || i == 2 ? r.w : 0))) <= 7 && fabsf(y - (r.y + (i >= 2 ? r.h : 0))) <= 7) return i;
    return -1;
}
static int column_at(const Editor *e, float x, float y, int *grid) { // the line between two columns under the pointer
    for (int g = 0; g < e->grid.n && !e->opt.readonly; g++) {
        const Grid *t = &e->grid.v[g];
        if (y < t->y[0] || y > t->y[t->rows]) continue;
        int r = 0;
        while (r + 1 < t->rows && y >= t->y[r + 1]) r++;
        for (int c = 1; c < t->cols; c++) if (fabsf(x - t->x[c]) <= 4 && !grid_one(t, r, grid_place(t, c - 1), r, grid_place(t, c))) { *grid = g; return c; }
    }
    return -1;
}
static const char *link_at_point(Editor *e, float x, float y) {
    bool eol;
    if (y < 0 || y > e->height) return NULL;
    Pos p = lay_hit(e, x, y, &eol);
    Rect c = lay_caret(e, p, eol);
    const Para *q = at(e, p.p);
    int b = x < c.x && p.b ? utf8_prev(q->s, p.b) : p.b;
    if (b >= q->n || fabsf(x - c.x) > 40 || y < c.y - 4 || y > c.y + c.h + 4) return NULL;
    int link = STY(e, para_sty(q, b)).link;
    return link ? e->links.v[link] : NULL;
}
static void press(Editor *e, UI *ui, Id id, const Event *ev, Rect r, int clicks) {
    float x = ev->x - r.x + e->sx, y = ev->y - r.y;
    bool eol, shift = ev->mods & MOD_SHIFT, was = e->focused;
    Pos p, pic;
    ui_focus(ui, id);
    e->mode = M_NONE;
    e->leave = false;
    e->clicks = clicks;
    e->px = ev->x;
    e->py = ev->y;
    if (picture_chosen(e, &pic)) {
        Rect b = lay_picture_rect(e, pic);
        int k = corner_at(e, b, x, y);
        if (k >= 0) { e->mode = M_RESIZE; e->corner = k; e->pic_at = pic; e->pic_from = b.w; step_close(e); return; }
    }
    int grid, col = column_at(e, x, y, &grid);
    if (col > 0) { e->mode = M_COLUMN; e->col_grid = grid; e->col_i = col; step_close(e); return; }
    if (e->open && (ev->mods & MOD_CTRL || e->opt.readonly) && clicks == 1) {
        const char *url = link_at_point(e, x, y);
        if (url) { e->open(url, e->open_user); return; }
    }
    if (clicks == 1 && !shift && lay_picture(e, x, y, &pic)) {
        go(e, pic, false, false);
        go(e, (Pos){pic.p, pic.b + 3}, true, false);
        e->reveal = false;
        e->mode = M_MAYBE;
        return;
    }
    p = lay_hit(e, x, y, &eol);
    if (clicks == 1 && !shift && was && in_sel(e, p) && !e->opt.password) { e->mode = M_MAYBE; return; } // to drag it, or to put the cursor here
    Pos a, b;
    unit_at(e, p, clicks, &a, &b);
    e->mode = M_SELECT;
    if (shift) { e->m0 = e->m1 = e->a; go(e, p, true, eol); }
    else {
        e->m0 = a;
        e->m1 = b;
        go(e, a, false, eol);
        if (!pos_eq(a, b)) go(e, b, true, false);
    }
    e->reveal = false;
}
static void drag_select(Editor *e, UI *ui, Rect r) {
    bool eol;
    Pos p = lay_hit(e, ui->mx - r.x + e->sx, ui->my - r.y, &eol), a, b;
    unit_at(e, p, e->clicks, &a, &b);
    bool back = pos_cmp(a, e->m0) < 0;
    Pos from = back ? e->m1 : e->m0, to = back ? a : b;
    if (e->clicks == 1) to = p;
    if (pos_cmp(to, e->m1) < 0 && !back) to = e->m1;
    if (pos_eq(from, e->a) && pos_eq(to, e->c)) return;
    set_sel(e, from, to);
    e->eol = e->clicks == 1 && eol;
}
static void drag_size(Editor *e, UI *ui) {
    float dx = ui->mx - e->px, dy = ui->my - e->py;
    Rect now = lay_picture_rect(e, e->pic_at);
    const Para *p = at(e, e->pic_at.p);
    if (now.w <= 0) return;
    if (e->corner == 0 || e->corner == 3) dx = -dx;
    if (e->corner < 2) dy = -dy;
    float w = e->pic_from + MAX(dx, dy * now.w / now.h); // keeps its shape, follows whichever way it is pulled more
    w = roundf(CLAMP(w, 24, e->box.v[e->pic_at.p].w));
    if (fabsf(w - now.w) < .5f) return;
    Sty s = STY(e, para_sty(p, e->pic_at.b));
    s.pic_w = w;
    Para *q = para_like(p);
    q->start = p->start;
    para_append(q, p, 0, e->pic_at.b);
    para_add(q, OBJ, 3, sty_of(e, s));
    para_append(q, p, e->pic_at.b + 3, p->n);
    Pos a = e->a, c = e->c;
    step_begin(e, STEP_SIZE);
    doc_splice(e, e->pic_at.p, 1, &q, 1);
    e->a = a;
    e->c = c;
    step_end(e);
    e->reveal = false;
}
static void drag_column(Editor *e, float x) {
    if (e->col_grid >= e->grid.n || e->col_i >= e->grid.v[e->col_grid].cols) return;
    const Grid *g = &e->grid.v[e->col_grid];
    int c = e->col_i, first = g->first;
    x = roundf(CLAMP(x, g->x[c - 1] + 40, MAX(g->x[c - 1] + 40, g->x[c + 1] - 40)));
    if (fabsf(x - g->x[c]) < .5f) return;
    Paras v = {0};
    int end = first;
    while (end < g->end && !at(e, end)->row) end++;
    for (int i = first; i < end; i++) {
        const Para *p = at(e, i);
        Para *q = para_cut(p, 0, p->n);
        int k = grid_place(g, p->col);
        q->start = p->start;
        q->weight = (k == c ? g->x[k + 1] - x : k == c - 1 ? x - g->x[k] : g->x[k + 1] - g->x[k]) * 100 / (g->x[g->cols] - g->x[0]);
        q->weight = roundf(q->weight * 10) / 10;
        vec_push(&v, q);
    }
    Pos a = e->a, k = e->c;
    step_begin(e, STEP_SIZE);
    doc_splice(e, first, end - first, v.v, v.n);
    e->a = a;
    e->c = k;
    step_end(e);
    e->reveal = false;
    vec_free(&v);
}
// A picture on its way to another program: its bytes are made when that asks for them
static struct { u64 editor; int pic; } carried;
static void give_picture(const char *mime, Buf *out, void *user) {
    (void)user;
    const Editor *e = editor_by_serial((void *)(uintptr_t)carried.editor);
    if (!e || carried.pic >= e->pics.n) return;
    const Picture *p = &e->pics.v[carried.pic];
    char type[48];
    if (str_istarts(p->src, "data:") && str_istarts(p->src + 5, mime)) data_url(p->src, strlen(p->src), type, out); // as it came
    else if (p->im && str_eq(mime, "image/png")) png_encode(p->im->px, p->im->w, p->im->h, p->im->w, out);
}
static void offer_picture(Editor *e, UI *ui, Pos at_) {
    carried.editor = e->serial;
    carried.pic = STY(e, para_sty(at(e, at_.p), at_.b)).pic;
    const Picture *p = &e->pics.v[carried.pic];
    if (!p->im) return;
    char own[32] = "";
    if (str_istarts(p->src, "data:image/")) snprintf(own, sizeof own, "%.*s", (int)strcspn(p->src + 5, ";,"), p->src + 5);
    if (own[0] && !str_eq(own, "image/png")) ui_drag_offer(ui, own, NULL, 0);
    ui_drag_offer(ui, "image/png", NULL, 0);
    ui_drag_lazy(ui, give_picture, NULL);
}
static void drag_begin(Editor *e, UI *ui) {
    Buf t = {0}, plain = {0};
    Pos pic;
    editor_selected_text(e, &t);
    buf_add(&plain, t.p ? t.p : "", t.n);
    char label[64];
    snprintf(label, sizeof label, "%.*s", (int)strcspn(t.p ? t.p : "", "\n"), t.p ? t.p : "");
    if (str_starts(label, OBJ)) snprintf(label, sizeof label, "%s", ui_tr("Picture"));
    if (e->rich) {
        t.n = 0;
        buf_str(&t, OURS);
        editor_selected_html(e, &t);
    }
    ui_drag_begin(ui, e->rich ? "text/html" : "text/plain", t.p ? t.p : "", t.n, label, 0);
    if (picture_chosen(e, &pic)) offer_picture(e, ui, pic);
    else ui_drag_offer(ui, "text/plain", plain.p, plain.n); // for programs that know nothing better, and it lets the drag leave the window
    buf_free(&plain);
    buf_free(&t);
    e->mode = M_DRAG;
}
static void drops_here(Editor *e, UI *ui, Id id, Rect r) { // text dragged here, from this editor or from anywhere
    static const char *const kinds[] = {"text/html", "text/plain"};
    e->drop_on = false;
    if (e->opt.readonly || ui_dragging(ui, "text/uri-list") || ui_dragging(ui, "image/*")) return;
    for (int i = 0; i < COUNT(kinds); i++) {
        if (!ui_drag_over(ui, r, kinds[i])) continue;
        bool eol;
        size_t n;
        e->drop = lay_hit(e, ui->mx - r.x + e->sx, ui->my - r.y, &eol);
        e->drop_on = true;
        const char *s = ui_drop(ui, r, kinds[i], &n);
        if (!s) return;
        e->drop_on = false;
        ui_focus(ui, id);
        Pos to = e->drop, a = sel_from(e), b = sel_to(e);
        bool own = e->mode == M_DRAG, inside_it = own && pos_cmp(a, to) <= 0 && pos_cmp(to, b) <= 0;
        e->mode = M_NONE;
        if (inside_it) return;
        Paras mine = {0}; // it has not left this text: nothing to be read again
        if (own && !i) {
            mine = doc_copy(e, a, b);
            for (int k = 0, was = 0; k < mine.n; k++) if (mine.v[k]->tab) { if (mine.v[k]->tab != was) was = mine.v[k]->tab, e->next_tab++; mine.v[k]->tab = e->next_tab; }
        }
        if (own) step_begin(e, STEP_OTHER);
        if (own && !(ui->mods & MOD_CTRL)) { // moved: what stood there goes, and the place may move with it
            int was = e->doc.n, tail = to.p == b.p ? to.b - b.b : -1;
            bool behind = pos_cmp(b, to) <= 0;
            Pos left = doc_delete(e, a, b);
            if (behind && tail >= 0) to = (Pos){left.p, left.b + tail};
            else if (behind) to.p -= was - e->doc.n;
            to = pos_clamp(e, to);
        }
        set_sel(e, to, to);
        int from = offset_of(e, to);
        if (own && !i) put_paras(e, &mine);
        else if (!i) put_html(e, s, (int)n, !str_starts(s, OURS));
        else paste_text(e, s, (int)n, true);
        set_sel(e, pos_of(e, from), e->c); // what came stays chosen
        if (own) step_end(e);
        step_close(e);
        return;
    }
}
static void drops(Editor *e, UI *ui, Id id, Rect r) { // it is for this text, and not for another one that stands here when it comes
    const u64 around = ui_drop_for(ui, 0), what[] = {around, e->serial};
    ui_drop_for(ui, hash_bytes(what, sizeof what, 5) | 1);
    drops_here(e, ui, id, r);
    ui_drop_for(ui, around);
}

// ── Input ───────────────────────────────────────────────────────
static void end_preedit(Editor *e) { if (e->pre.n) buf_free(&e->pre); e->pre_cursor = 0; }
static void take_events(Editor *e, UI *ui, Id id, Rect r, Hit h) {
    int n;
    Event *ev = ui_events(ui, &n);
    for (int i = 0; i < n; i++, ev++) {
        bool focus = ui_has_focus(ui, id), edit = !e->opt.readonly;
        lay_again(e);
        switch (ev->type) {
        case EV_SCROLL: e->chase = false; break; // somebody wants to look elsewhere
        case EV_BUTTON:
            e->chase = false;
            if (ev->down && ev->button == BTN_LEFT && h.pressed) { end_preedit(e); press(e, ui, id, ev, r, MAX(1, h.clicks)); }
            else if (ev->down && ev->button == BTN_RIGHT && h.right_clicked) {
                bool eol;
                Pos p = lay_hit(e, ev->x - r.x + e->sx, ev->y - r.y, &eol), pic;
                end_preedit(e);
                ui_focus(ui, id);
                if (lay_picture(e, ev->x - r.x + e->sx, ev->y - r.y, &pic)) { go(e, pic, false, false); go(e, (Pos){pic.p, pic.b + 3}, true, false); }
                else if (!in_sel(e, p)) go(e, p, false, eol);
                e->reveal = false;
                if (e->opt.menu) ui_menu_open(ui, ui_sub(id, 'M'), ev->x, ev->y);
            } else if (!ev->down && ev->button == BTN_MIDDLE && h.middle_clicked && edit) {
                bool eol;
                Pos p = lay_hit(e, ev->x - r.x + e->sx, ev->y - r.y, &eol);
                end_preedit(e);
                ui_focus(ui, id);
                go(e, p, false, eol);
                ui_hold(ui, true);
                clip_get_primary(on_paste_plain, (void *)(uintptr_t)e->serial);
            }
            break;
        case EV_KEY:
            if (!focus || !ev->down || ev->key == KEY_NONE) break;
            if (e->mode == M_RESIZE && ev->key == KEY_ESC) { // as it was
                e->mode = M_NONE;
                if (e->done && e->step_open && e->steps.v[e->done - 1].kind == STEP_SIZE) editor_undo(e);
                ev->key = KEY_NONE;
                break;
            }
            if ((ev->key == KEY_MENU || (ev->key == KEY_F10 && ev->mods == MOD_SHIFT)) && e->opt.menu) {
                ui_menu_open(ui, ui_sub(id, 'M'), e->caret.x, e->caret.y + e->caret.h);
                ev->key = KEY_NONE;
                break;
            }
            // Where Tab belongs to the text there has to be another way out: Escape first, then Tab leaves
            if (ev->key == KEY_ESC && !ev->mods && !e->leave && cmd_tab_here(e)) { e->leave = true; ev->key = KEY_NONE; break; }
            if (ev->key == KEY_TAB && e->leave) break;
            e->leave = false;
            if (press_key(e, id, ev->key, ev->mods)) {
                end_preedit(e);
                if (ev->mods & MOD_SHIFT && !(ev->mods & MOD_ALT) && ev->key >= KEY_LEFT && ev->key <= KEY_PGDN) set_primary(e);
                ev->key = KEY_NONE;
            } else if (!(ev->mods & ~MOD_SHIFT) && ev->key >= 32 && ev->key < KEY_LEFT && ev->key != KEY_DELETE) ev->key = KEY_NONE; // it types
            e->active = ui->now;
            break;
        case EV_TEXT:
            if (!focus || !ev->text || !*ev->text || !edit) break;
            end_preedit(e);
            cmd_type(e, ev->text, -1);
            ev->text = "";
            e->active = ui->now;
            break;
        case EV_PREEDIT:
            if (!focus || !edit) break;
            if (ev->text && *ev->text && has_sel(e)) cmd_backspace(e, false);
            end_preedit(e);
            for (const char *s = ev->text, *end = s ? s + strlen(s) : s; s && s < end;) { u32 c = utf8_next(&s, end); if (c >= 32 && c != 0xFFFC) buf_utf8(&e->pre, c); }
            e->pre_cursor = CLAMP(ev->cursor < 0 ? (int)e->pre.n : ev->cursor, 0, (int)e->pre.n);
            while (e->pre_cursor > 0 && e->pre_cursor < (int)e->pre.n && ((u8)e->pre.p[e->pre_cursor] & 0xC0) == 0x80) e->pre_cursor--;
            e->active = ui->now;
            e->reveal = true;
            break;
        case EV_DELETE_AROUND: {
            if (!focus || !edit) break;
            const Para *p = at(e, e->c.p);
            Pos a = pos_clamp(e, (Pos){e->c.p, e->c.b - CLAMP(ev->before, 0, e->c.b)});
            Pos b = pos_clamp(e, (Pos){e->c.p, e->c.b + CLAMP(ev->after, 0, p->n - e->c.b)});
            step_begin(e, STEP_OTHER);
            Pos to = doc_delete(e, a, b);
            set_sel(e, to, to);
            step_end(e);
            break;
        }
        default: break;
        }
    }
}
static void pointer(Editor *e, UI *ui, Rect r, Hit h) { // what goes on while the button is held
    float x = ui->mx - r.x + e->sx, y = ui->my - r.y;
    Pos pic;
    int grid;
    lay_again(e);
    if (e->mode != M_NONE && !h.held) {
        if (e->mode == M_SELECT) set_primary(e);
        if (e->mode == M_MAYBE && !picture_chosen(e, &pic)) { // it was only a click
            bool eol;
            Pos p = lay_hit(e, x, y, &eol);
            go(e, p, false, eol);
        }
        if (e->mode == M_RESIZE || e->mode == M_COLUMN) step_close(e);
        if (e->mode != M_DRAG || !(ui_dragging(ui, "text/html") || ui_dragging(ui, "text/plain"))) e->mode = M_NONE;
    }
    if (h.held && e->mode == M_SELECT && h.dragging) {
        drag_select(e, ui, r);
        if (e->opt.single_line ? ui->mx < r.x || ui->mx > r.x + r.w : ui->my < 0 || ui->my > ui->h) ui_repaint(ui); // scrolls on while the pointer rests outside
    }
    if (h.held && e->mode == M_MAYBE && hypotf(ui->mx - e->px, ui->my - e->py) > 5) drag_begin(e, ui);
    if (h.held && e->mode == M_RESIZE) drag_size(e, ui);
    if (h.held && e->mode == M_COLUMN) drag_column(e, x);
    if (!h.hover && !h.held) return;
    int k = picture_chosen(e, &pic) ? corner_at(e, lay_picture_rect(e, pic), x, y) : -1;
    if (e->mode == M_RESIZE) k = e->corner;
    if (e->mode == M_DRAG) ui_cursor(ui, ui->mods & MOD_CTRL ? CUR_COPY : CUR_GRABBING);
    else if (k >= 0) ui_cursor(ui, (Cursor[]){CUR_NW, CUR_NE, CUR_SE, CUR_SW}[k]);
    else if (e->mode == M_COLUMN || (e->mode == M_NONE && column_at(e, x, y, &grid) > 0)) ui_cursor(ui, CUR_COL_RESIZE);
    else if (e->mode == M_NONE && e->pics.n > 1 && lay_picture(e, x, y, &pic)) ui_cursor(ui, CUR_DEFAULT);
    else if (e->open && (ui->mods & MOD_CTRL || e->opt.readonly) && link_at_point(e, x, y)) ui_cursor(ui, CUR_POINTER);
    else ui_cursor(ui, CUR_TEXT);
}
static void tell_input_method(Editor *e, UI *ui) {
    const Para *p = at(e, e->c.p);
    char around[2048] = "";
    int c = 0, a = 0;
    const bool secret = e->opt.password || e->opt.secret;
    if (!secret) {
        int from = MAX(0, e->c.b - 1000), to = MIN(p->n, e->c.b + 1000);
        while (from > 0 && ((u8)p->s[from] & 0xC0) == 0x80) from--;
        while (to < p->n && to > 0 && ((u8)p->s[to] & 0xC0) == 0x80) to--;
        memcpy(around, p->s + from, (size_t)(to - from));
        c = e->c.b - from;
        a = e->a.p == e->c.p ? CLAMP(e->a.b - from, 0, to - from) : c;
    }
    int k[] = {(int)e->caret.x, (int)e->caret.y, (int)e->caret.h, a, c};
    u64 told = hash_bytes(k, sizeof k, hash_str(around)) | 1;
    if (told == e->told) return;
    e->told = told;
    win_text_input(ui->win, true, e->caret, secret ? NULL : around, c, a);
}

// ── Spelling ────────────────────────────────────────────────────
static bool word_ok(Editor *e, const char *s, int n) {
    if (e->nwords * 2 >= e->capwords) {
        u64 *old = e->words;
        int had = e->capwords;
        e->capwords = MAX(1024, had * 2);
        e->words = xcalloc((size_t)e->capwords, sizeof *e->words);
        for (int i = 0; i < had; i++) {
            if (!old[i]) continue;
            u32 h = (u32)(old[i] >> 8) & (u32)(e->capwords - 1);
            while (e->words[h]) h = (h + 1) & (u32)(e->capwords - 1);
            e->words[h] = old[i];
        }
        free(old);
    }
    u64 key = hash_bytes(s, (size_t)n, 17) | 2;
    u32 h = (u32)(key >> 8) & (u32)(e->capwords - 1);
    for (; e->words[h]; h = (h + 1) & (u32)(e->capwords - 1)) if ((e->words[h] | 1) == (key | 1)) return e->words[h] & 1;
    bool ok = e->ok(s, n, e->ok_user);
    e->words[h] = (key & ~(u64)1) | ok;
    e->nwords++;
    return ok;
}
static void spell(Editor *e, Para *p) {
    if (p->spelled == e->spell_run) return;
    p->spelled = e->spell_run;
    Vec(Bad) v = {0};
    for (int b = 0; b < p->n && p->kind != P_CODE;) {
        int from, to;
        word_around(p, b, &from, &to);
        from = MAX(from, b);
        to = MAX(to, text_next_cluster(p->s, p->n, b));
        const char *s = p->s + from;
        bool look = to - from > 1 && to - from < 64, big = true;
        for (const char *q = s; look && q < s + to - from;) {
            u32 c = utf8_next(&q, s + to - from);
            if (!cp_is_word(c) ? c != '\'' && c != 0x2019 : c < 'A') look = false; // digits: a name of a thing
            if (c == '_') look = false;
            if (c >= 'a' || c == '\'') big = false;
        }
        Sty st = STY(e, para_sty(p, from));
        if (st.link || st.pic || st.flags & ST_CODE) look = false;
        if (look && !big && !(from && strchr("@/.\\", p->s[from - 1])) && p->s[to] != '@' && !(p->s[to] == '.' && cp_is_word((u8)p->s[to + 1])) &&
            !word_ok(e, s, to - from)) vec_push(&v, ((Bad){from, to}));
        b = to;
    }
    free(p->bad);
    p->bad = v.v;
    p->nbad = v.n;
}
static void squiggle(DrawList *d, float x0, float x1, float y, Color c) {
    for (float x = x0, up = 0; x < x1; x += 2, up = 1 - up) dl_line(d, x, y + (up > 0 ? 0 : 2), MIN(x + 2, x1), y + (up > 0 ? 2 : 0), 1.1f, c);
}

// ── Drawing ─────────────────────────────────────────────────────
// The colour of some words. On a ground of their own they are shown as others get them. Colours without one are chosen for white paper: on a
// dark sheet they are lifted until they can be read, which hides nothing, for ink_out has seen to it that they can be read on white
static Color ink_here(const Para *p, const Sty *s, const Theme *t, Color plain) {
    Color ground = s->back ? s->back : p->kind == P_CODE ? 0 : p->ground, ink = ink_out(p, s);
    if (ground) return ink ? ink : s->link ? ink_readable(t->link, ground, 4) : 0xFF17202C;
    return s->link ? t->link : ink ? ink_readable(ink, t->sheet, 4) : plain;
}
typedef struct { Editor *e; UI *ui; const Theme *t; float x, y, top, low; } Look; // the editor's corner, and what can be seen
static void draw_marker(const Look *k, int i, const Lay *l, Color c) {
    Editor *e = k->e;
    const Para *p = at(e, i);
    const ParaBox *b = &e->box.v[i];
    DrawList *d = k->ui->d;
    TextStyle st = lay_style(e, p, p->nspan ? p->span[0].sty : p->sty);
    if (st.family == FAM_MONO || (p->nspan && STY(e, p->span[0].sty).pic)) st = e->base;
    float base = k->y + b->y + l->line[0].base, side = k->x + (l->rtl ? b->x + b->w : b->x), size = st.size;
    if (p->kind == P_NUMBER) {
        char no[40];
        text_count(p->count, e->number.v[i], no);
        strcat(no, ".");
        int n = (int)strlen(no);
        st.tabular = true;
        float w = text_width_l(d, st, no, n);
        dl_text(d, st, l->rtl ? side + 8 : side - 7 - w, base, c, no, n);
        return;
    }
    float r = roundf(size * .17f * 2) / 2, cx = roundf(side + (l->rtl ? 13 : -13)), cy = roundf(base - size * .34f);
    if (p->level % 3 == 0) dl_circle(d, cx, cy, r, c);
    else if (p->level % 3 == 1) dl_arc(d, cx, cy, r, 1.2f, 0, 1, c);
    else dl_rect(d, rect(cx - r, cy - r, 2 * r, 2 * r), c, .5f);
}
static void draw_picture(const Look *k, const Sty *s, Rect r) {
    const Picture *p = &k->e->pics.v[s->pic];
    DrawList *d = k->ui->d;
    if (p->im) { dl_image(d, p->im, 0, r, 4, 1); return; }
    dl_rect(d, r, k->t->hover, 6);
    dl_border(d, r, k->t->line, 6, 1);
    float ic = MIN(20, MIN(r.w, r.h) - 4);
    bool say = p->alt[0] && r.h > 56 && r.w > 80;
    if (ic > 6) dl_icon(d, IC_IMAGE, r.x + (r.w - ic) / 2, r.y + (r.h - ic) / 2 - (say ? 10 : 0), ic, k->t->text3);
    if (say) dl_label(d, ui_type(k->ui, T_SMALL), rect(r.x + 8, r.y + r.h / 2 + 6, r.w - 16, 16), 0, k->t->text2, p->alt, -1);
}
static void draw_para(const Look *k, int i) {
    Editor *e = k->e;
    if (lay_covered(e, i)) return;
    const Theme *t = k->t;
    const Para *p = shown_para(e, i);
    const ParaBox *b = &e->box.v[i];
    DrawList *d = k->ui->d;
    float x = k->x + b->x, y = k->y + b->y, spans[64][2];
    Color plain = e->opt.color ? e->opt.color : t->text;
    if (p->quote && p->kind != P_CODE) plain = with_alpha(plain, .72f);
    Pos a = sel_from(e), z = sel_to(e);
    bool sel = has_sel(e) && a.p <= i && i <= z.p && !(e->focused && picture_chosen(e, &(Pos){0})); // that one gets a frame instead
    Color wash = e->focused ? t->accent_soft : t->press;
    if (p->kind == P_RULE) {
        if (sel) dl_rect(d, rect(x, y - 6, b->w, 13), wash, 3);
        dl_rect(d, rect(x, y, b->w, 1), t->dark ? 0x40FFFFFF : 0x4017202C, 0);
        return;
    }
    const Lay *l = lay_of(e, i);
    int from = !sel ? 0 : i == a.p ? to_shown(e, a) : 0, to = !sel ? 0 : i == z.p ? to_shown(e, z) : p->n;
    for (int n = 0; n < l->n; n++) {
        const Line *q = &l->line[n];
        float ly = y + q->y, base = ly + q->base;
        if (ly > k->low || ly + q->h < k->top) continue;
        for (int m = l->first[n]; m < l->first[n + 1]; m++) { // colour behind the text
            const Piece *c = &l->piece[m];
            const Sty *s = &STY(e, c->sty);
            float size = lay_style(e, p, c->sty).size;
            if (s->pic) continue;
            if (s->back) dl_rect(d, rect(x + c->x, base - size * 1.02f, c->w, size * 1.32f), s->back, 2);
            else if (s->flags & ST_CODE && p->kind != P_CODE) dl_rect(d, rect(x + c->x - 1, base - size * 1.08f, c->w + 2, size * 1.45f), with_alpha(t->text, .08f), 3);
        }
        if (sel && from <= q->to && to >= q->from) {
            int c = lay_spans(e, i, n, MAX(from, q->from), MIN(to, q->to), spans, COUNT(spans));
            for (int m = 0; m < c; m++) dl_rect(d, rect(x + spans[m][0], ly, spans[m][1] - spans[m][0], q->h), wash, 0);
            bool ends = i < z.p && n == l->n - 1 && same_cell(at(e, i), at(e, i + 1)), broken = q->to > q->from && p->s[q->to - 1] == '\n' && to >= q->to;
            if (ends || broken) { // the line end is chosen too
                Rect at_end = lay_caret(e, (Pos){i, 0}, false);
                float right = c ? spans[c - 1][1] : at_end.x - b->x;
                dl_rect(d, rect(x + right, ly, 5, q->h), wash, 0);
            }
        }
        for (int m = l->first[n]; m < l->first[n + 1]; m++) {
            const Piece *c = &l->piece[m];
            const Sty *s = &STY(e, c->sty);
            if (s->pic) {
                float w = c->w, h = q->base; // it stands on the baseline
                Rect r = lay_picture_rect(e, (Pos){i, c->from});
                if (r.h > 0) h = r.h, w = r.w;
                draw_picture(k, s, rect(x + c->x, base - h, w, h));
                continue;
            }
            const Color col = ink_here(p, s, t, plain);
            TextStyle st = lay_style(e, p, c->sty), dev = st;
            dev.size *= e->scale;
            dev.track *= e->scale;
            Run run = *text_run_in(dev, p->s, p->n, c->from, c->to, c->rtl);
            const float line = base;
            if (s->flags & (ST_SUP | ST_SUB)) base = roundf(base + st.size * (s->flags & ST_SUP ? -.5f : .2f));
            dl_run(d, st, &run, x + c->x, base, col);
            float thick = MAX(1, roundf(st.size / 15 * e->scale)) / e->scale, w = c->w;
            if (m == l->first[n + 1] - 1) w = MIN(w, MAX(q->w - (c->x - l->piece[l->first[n]].x), 0)); // not under spaces that hang over the end
            if (s->flags & ST_UNDERLINE || s->link) dl_rect(d, rect(x + c->x, base + roundf(st.size * .13f), w, thick), s->link ? with_alpha(col, .6f) : col, 0);
            if (s->flags & ST_STRIKE) dl_rect(d, rect(x + c->x, base - roundf(st.size * .3f), w, thick), col, 0);
            base = line;
        }
    }
    if (is_list(p) && y + l->line[0].h > k->top) draw_marker(k, i, l, with_alpha(plain, .7f));
    if (!e->ok || e->opt.readonly || p != at(e, i)) return;
    spell(e, at(e, i));
    for (int w = 0; w < p->nbad; w++) {
        Bad bad = p->bad[w];
        if (e->busy.p == i && e->busy.b == bad.to && pos_eq(e->busy, e->c)) continue; // still being typed
        for (int n = 0; n < l->n; n++) {
            const Line *q = &l->line[n];
            if (bad.from >= q->to || bad.to <= q->from || y + q->y > k->low || y + q->y + q->h < k->top) continue;
            int c = lay_spans(e, i, n, bad.from, bad.to, spans, COUNT(spans));
            for (int m = 0; m < c; m++) squiggle(d, x + spans[m][0], x + spans[m][1], y + q->y + q->base + 2.5f, t->danger);
        }
    }
}
static void draw_grounds(const Look *k) { // quote bars, code, tables: what lies under the text
    Editor *e = k->e;
    DrawList *d = k->ui->d;
    Color line = k->t->dark ? 0x38FFFFFF : 0x3817202C;
    for (int i = 0, j; i < e->doc.n; i = j) { // paragraphs with a ground, those in a row as one
        const Para *p = at(e, i);
        for (j = i + 1; p->ground && j < e->doc.n && at(e, j)->ground == p->ground && same_cell(p, at(e, j));) j++;
        if (!p->ground || p->kind == P_CODE || lay_covered(e, i)) continue;
        const ParaBox *a = &e->box.v[i], *z = &e->box.v[j - 1];
        Rect r = rect(k->x + a->x - 6, k->y + a->y - 1, a->w + 12, z->y + z->h - a->y + 2);
        for (int g = 0; p->tab && g < e->grid.n; g++) { // all of a cell
            const Grid *q = &e->grid.v[g];
            if (i < q->first || i >= q->end || i != cell_first(e, i) || j != cell_end(e, i)) continue;
            int right = 1, down = 1;
            while (p->col + right < q->cols && grid_one(q, p->row, p->col, p->row, p->col + right)) right++;
            while (p->row + down < q->rows && grid_one(q, p->row, p->col, p->row + down, p->col)) down++;
            const int c = MIN(grid_place(q, p->col), grid_place(q, p->col + right - 1));
            r = rect(k->x + q->x[c], k->y + q->y[p->row], q->x[c + right] - q->x[c], q->y[p->row + down] - q->y[p->row]);
        }
        if (r.y < k->low && r.y + r.h > k->top) dl_rect(d, r, p->ground, p->tab ? 0 : 3);
    }
    for (int i = 0; i < e->doc.n;) {
        const Para *p = at(e, i);
        int j = i + 1;
        if (p->quote && !p->tab) { // one bar for paragraphs in a row
            while (j < e->doc.n && at(e, j)->quote && !at(e, j)->tab) j++;
            for (int lv = 1; lv <= 8; lv++)
                for (int f = i; f < j; f++) {
                    if (at(e, f)->quote < lv) continue;
                    int to = f;
                    while (to + 1 < j && at(e, to + 1)->quote >= lv) to++;
                    const ParaBox *a = &e->box.v[f], *z = &e->box.v[to];
                    float pad = at(e, f)->kind == P_CODE ? CODE_Y : 0, pad2 = at(e, to)->kind == P_CODE ? CODE_Y : 0;
                    float top = MAX(k->y + a->y - pad, k->top - 20), low = MIN(k->y + z->y + z->h + pad2, k->low + 20);
                    if (low > top) dl_rect(d, rect(k->x + (float)(lv - 1) * QUOTE_IN, top, 2, low - top), line, 1);
                    f = to;
                }
        }
        i = j;
    }
    for (int i = 0; i < e->doc.n; i++) {
        const Para *p = at(e, i);
        if (p->kind != P_CODE) continue;
        int j = i;
        while (j + 1 < e->doc.n && at(e, j + 1)->kind == P_CODE && at(e, j + 1)->quote == p->quote && same_cell(at(e, j + 1), p)) j++;
        const ParaBox *a = &e->box.v[i], *z = &e->box.v[j];
        Rect r = rect(k->x + a->x - CODE_X, k->y + a->y - CODE_Y, a->w + 2 * CODE_X, z->y + z->h - a->y + 2 * CODE_Y);
        if (r.y < k->low && r.y + r.h > k->top) dl_rect(d, r, with_alpha(k->t->text, .055f), 6);
        i = j;
    }
    float px = 1 / MAX(1, roundf(e->scale)) * (e->scale >= 2 ? 2 : 1);
    for (int i = 0; i < e->grid.n; i++) {
        const Grid *g = &e->grid.v[i];
        float x = k->x + g->x[0], y = k->y + g->y[0], w = g->x[g->cols] - g->x[0], h = g->y[g->rows] - g->y[0];
        if (y > k->low || y + h < k->top) continue;
        dl_border(d, rect(x, y, w + px, h + px), line, 0, px);
        for (int r = 1; r < g->rows; r++) for (int a = 0, b; a < g->cols; a = b + 1) { // not through a cell that goes on
            for (b = a; b < g->cols && !grid_one(g, r - 1, grid_place(g, b), r, grid_place(g, b));) b++;
            const float from = g->x[a] + (a ? 0 : px), to = g->x[b];
            if (b > a) dl_rect(d, rect(k->x + from, k->y + g->y[r], to - from, px), line, 0);
        }
        for (int c = 1; c < g->cols; c++) for (int a = 0, b; a < g->rows; a = b + 1) {
            for (b = a; b < g->rows && !grid_one(g, b, grid_place(g, c - 1), b, grid_place(g, c));) b++;
            const float from = g->y[a] + (a ? 0 : px);
            if (b > a) dl_rect(d, rect(k->x + g->x[c], k->y + from, px, g->y[b] - from), line, 0);
        }
    }
}
static void draw_chosen_picture(const Look *k) {
    Pos p;
    if (!picture_chosen(k->e, &p) || !k->e->focused) return;
    DrawList *d = k->ui->d;
    Rect r = lay_picture_rect(k->e, p);
    r.x += k->x;
    r.y += k->y;
    ui_frame(k->ui, inset(r, -2, -2), 5, 2);
    for (int i = 0; i < 4 && !k->e->opt.readonly; i++) {
        float x = r.x + (i == 1 || i == 2 ? r.w : 0), y = r.y + (i >= 2 ? r.h : 0);
        dl_circle(d, x, y, 6, k->t->on_accent);
        dl_circle(d, x, y, 4.5f, k->t->accent);
    }
}
static void draw(Editor *e, UI *ui, Rect r) {
    Look k = {e, ui, ui->t, r.x - e->sx, r.y, MAX(0, r.y), MIN(ui->h, r.y + MAX(r.h, e->height))};
    const Theme *t = ui->t;
    if (!e->opt.single_line) draw_grounds(&k);
    for (int i = 0; i < e->doc.n; i++) {
        const ParaBox *b = &e->box.v[i];
        if (k.y + b->y - 20 < k.low && k.y + b->y + b->h + 20 > k.top) draw_para(&k, i);
    }
    if (editor_empty(e) && !e->pre.n && e->opt.placeholder && at(e, 0)->kind == P_BODY && !at(e, 0)->quote && !at(e, 0)->level) {
        const Line *q = &lay_of(e, 0)->line[0];
        dl_text(ui->d, e->base, r.x + 3, r.y + e->box.v[0].y + q->base, t->text3, e->opt.placeholder, -1);
    }
    draw_chosen_picture(&k);
    if (e->drop_on) {
        Rect c = lay_caret(e, e->drop, false);
        dl_rect(ui->d, rect(k.x + c.x - .5f, k.y + c.y, 2, c.h), t->accent_line, 1);
    }
    if (!e->focused || e->opt.readonly || (has_sel(e) && picture_chosen(e, &(Pos){0}))) return;
    // Lit for half a second, dark for half a second; after ten seconds of rest it stays
    double since = ui->now - e->active, half = .53;
    int beat = (int)(since / half);
    bool rests = since > 10 || since < 0 || ui->reduce_motion;
    if (!rests) ui_repaint_in(ui, (beat + 1) * half - since + .001);
    if (!rests && beat % 2) return;
    dl_rect(ui->d, e->caret, t->accent_line, 0);
}

// ── Screen readers ──────────────────────────────────────────────
static void tell_reader(Editor *e, UI *ui, Id id, Rect r) {
    const bool secret = e->opt.password || e->opt.secret;
    const char *name = e->opt.placeholder ? e->opt.placeholder : "", *text = secret ? "" : at(e, e->c.p)->s;
    bool wanted = ui_access_wanted(ui) && !secret;
    if (wanted && (e->plain_version != e->version || !e->plain.p)) {
        e->plain.n = 0;
        buf_add(&e->plain, "", 0);
        editor_text(e, &e->plain);
        e->plain_version = e->version;
    }
    if (wanted) text = e->plain.p;
    ui_access(ui, id, r, "text", name, text);
    if (!wanted) return;
    int from, to;
    editor_selection(e, &from, &to);
    ui_access_caret(ui, id, pos_cmp(e->a, e->c) <= 0 ? to : from, from, to, (e->opt.single_line ? 0 : TEXT_MULTILINE) | (e->opt.readonly ? TEXT_READONLY : 0));
    if (e->rich && !e->opt.readonly && !e->opt.single_line) ui_access_hint(ui, id, ui_tr("Escape, then Tab, leaves the text"));
}

// ── The view ────────────────────────────────────────────────────
// What can be seen has to be laid out. That may show that what lies above is taller than it was thought to be:
// then the text is drawn so much higher, and the view scrolls along
static float settle(Editor *e, UI *ui, Rect r) {
    if (e->opt.single_line) return 0;
    float by = e->moved;
    e->moved = 0;
    by += lay_seen(e, by - r.y, by + ui->h - r.y);
    if (by != 0) ui_scroll_shift(ui, by);
    return by;
}
float editor_view(UI *ui, Id id, Editor *e, Rect r, EditOpt opt, bool *changed) {
    bool was = e->focused;
    e->now = ui->now;
    e->opt.late_elsewhere = opt.late_elsewhere;
    float bar = late_bar(ui, id, e, r, true);
    r.y += bar, r.h -= bar;
    lay_doc(e, ui, r.w, opt);
    float height = e->height;
    r.y -= settle(e, ui, r);
    ui_text_target(ui, id);
    ui_focusable(ui, id, r);
    Hit h = ui_hit(ui, id, r);
    e->focused = ui_has_focus(ui, id);
    if (e->focused != was) e->active = ui->now, e->told = 0, e->leave = false;
    if (!e->focused && was) { end_preedit(e); step_close(e); e->busy = (Pos){-1, 0}; }
    take_events(e, ui, id, r, h);
    pointer(e, ui, r, h);
    drops(e, ui, id, r);
    menu_view(ui, id, e);
    link_view(ui, id, e);
    e->focused = ui_has_focus(ui, id);
    ui_text_target(ui, id);
    int from, to;
    if (ui_access_select(ui, id, &from, &to)) { editor_select(e, from, to); e->reveal = true; }
    lay_doc(e, ui, r.w, opt); // links and menus may have changed something
    r.y -= settle(e, ui, r);

    Rect c = lay_caret(e, e->c, e->eol);
    if (e->opt.single_line) { // the cursor stays in sight
        const Lay *l = lay_of(e, 0);
        float most = l->npiece ? l->piece[l->npiece - 1].x + l->piece[l->npiece - 1].w : 0, pad = MIN(24, r.w / 4);
        if (e->reveal || e->mode == M_SELECT) {
            if (c.x < e->sx + (e->sx > 0 ? pad : 0)) e->sx = c.x - pad;
            if (c.x + c.w > e->sx + r.w) e->sx = c.x + c.w - r.w + pad;
        }
        e->sx = CLAMP(e->sx, 0, MAX(0, most + 2 - r.w));
        if (!e->focused) e->sx = 0;
        e->sx = roundf(e->sx);
    }
    c.x += r.x - e->sx;
    c.y += r.y;
    c.x = roundf(c.x * e->scale) / e->scale;
    e->caret = c;
    if (e->reveal) {
        e->active = ui->now;
        e->chase = e->focused && !opt.single_line;
        e->reveal = false;
    }
    if (e->chase) { // again as long as heights on the way are guesses
        ui_scroll_to(ui, 0, c.y - 8, c.h + 16);
        e->chase = e->pending > 0;
    }
    if (e->focused && !e->opt.readonly) tell_input_method(e, ui);
    draw(e, ui, r);
    tell_reader(e, ui, id, r);
    float shown = e->height;
    if (e->pending) { // the next slice, for the next frame
        ui_scroll_shift(ui, lay_more(e));
        ui_repaint(ui);
    }
    if (e->height != height || (bar > 0) != (late_bar(ui, id, e, r, false) > 0)) ui_repaint(ui); // whoever asked for the height has to ask again
    if (changed) *changed = e->version != e->seen;
    e->seen = e->version;
    return shown + bar;
}
