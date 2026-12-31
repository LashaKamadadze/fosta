// The open conversation: its toolbar, the letters in their order, scrolling,
// finding, keys, menus and the answer at the end.
#include "app/reader.h"
#include "app/shell.h"
#include "app/compose.h"
#include <math.h>

#define SHEET_W 760.0f     // a letter of text
#define SHEET_WIDE 1040.0f // for one that its sender made wider
#define FOLD_H 44.0f
#define GAP 12.0f

typedef struct {
    int thread;
    int chosen;                // the letter that was clicked, where the list shows single letters; 0: the newest one is meant
    UI *ui;
    u64 used;
    Vec(Letter *) letters;     // oldest first, as the thread has them
    DocBox *box;               // they are read in it together; only while this conversation is the one that stands in its window
    int lost_times;            // see letters_rescue
    bool all_folded_shown;     // the run of old letters is written out
    float sheet_w;
    // Scrolling
    bool moved;                // somebody scrolled: from then on the text stays where it is
    u32 anchor;
    float anchor_y, page_h, view_h;
    Id scroll;
    int current;               // the letter that keys go from, -1: none yet
    bool marked;               // it was reached with a key: shown
    // Quick answer. Once there is a word in it, it is a letter that the composer keeps, without a sheet (compose_under):
    // here is only the field, and it is filled from there when this conversation or this window was away
    bool answering, everyone, kept;
    u64 kept_version;          // of that letter's text when it was last written or read here
    u32 answer_to;             // stays the same when another letter comes in meanwhile
    int answer_show;           // frames until it is brought into view: it has to be laid out first
    Buf answer;
    // Find
    bool finding, find_fresh, find_waits; // find_waits: not every letter has answered yet
    Buf needle;
    int hits, hit;
    u64 find_key;
    double since;
    u32 hit_letter;            // where the chosen one is, to ring it: which one it is in that letter. Its place is asked anew in every frame
    int hit_there;
    u64 find_word;
} Conv;

static Vec(Conv *) convs;      // the last few of each window
static u64 frame_no;
static Conv *cur;              // the one that was drawn last
static float zoom = 1;
static float scroll_by;        // asked for by a letter while it is being drawn
static struct { char url[512]; bool deceptive; double at; } status;
static struct { Cmd cmd; Rect r; u64 frame; } anchor;

float reader_zoom(void) { return zoom; }
void reader_auto_scroll(float dy) { scroll_by += dy; }
void reader_status(const char *url, bool deceptive) {
    snprintf(status.url, sizeof status.url, "%s", url);
    status.deceptive = deceptive;
}
#define BODY_ID hash_str("reader body") // the same in every scope
void reader_focus(void) { ui_focus(app.ui, BODY_ID); }

// The toolbar button that ran a command in this frame: its picker opens there
Rect reader_anchor(Cmd c);
Rect reader_anchor(Cmd c) { return anchor.cmd == c && anchor.frame == frame_no ? anchor.r : (Rect){0}; }

// ── Conversations ───────────────────────────────────────────────
static void conv_rest(Conv *c) {
    for (int i = 0; i < c->letters.n; i++) letter_rest(c->letters.v[i]), c->letters.v[i]->box = NULL;
    doc_box_free(c->box);
    c->box = NULL;
    c->find_key = 0;
    c->lost_times = 0;
}
static void conv_free(Conv *c) {
    conv_rest(c);
    for (int i = 0; i < c->letters.n; i++) letter_free(c->letters.v[i]);
    vec_free(&c->letters);
    buf_free(&c->answer);
    buf_free(&c->needle);
    if (cur == c) cur = NULL;
    free(c);
}

static int newest_real(const Thread *t) {
    for (int i = t->emails.n - 1; i >= 0; i--) {
        const Email *e = email_get(t->emails.v[i]);
        if (e && !(e->flags & F_DRAFT)) return t->emails.v[i];
    }
    return t->emails.n ? t->emails.v[t->emails.n - 1] : 0;
}

// Where the list shows single letters, a conversation is about the one that the cursor is on, as for the commands.
// A window of its own knows itself which one it was opened for, if it was one
static int chosen_in(int thread) {
    const Email *e = email_get(app_lent() ? window_letter() : !app.query.threads ? app.cursor : 0);
    return e && e->thread == thread ? e->id : 0;
}
int reader_meant(int thread) {
    const Thread *t = thread_get(thread);
    int id = chosen_in(thread);
    return id ? id : t ? newest_real(t) : 0;
}

// Takes over what changed in the thread; letters that stay keep their state
static void conv_sync(Conv *c, const Thread *t) {
    // What is being typed below is a draft on the server by now, but it stands in its field already
    const Composer *q = compose_under_of(c->thread);
    int below = q ? q->d.draft_email : 0, n = 0;
    bool same = true;
    for (int i = 0; i < t->emails.n; i++)
        if (t->emails.v[i] != below) { same = same && n < c->letters.n && c->letters.v[n]->email == t->emails.v[i]; n++; }
    if (same && n == c->letters.n) return;
    int main = c->chosen ? c->chosen : newest_real(t);
    Vec(Letter *) now = {0};
    for (int i = 0; i < t->emails.n; i++) {
        Letter *l = NULL;
        if (t->emails.v[i] == below) continue;
        for (int k = 0; k < c->letters.n && !l; k++)
            if (c->letters.v[k] && c->letters.v[k]->email == t->emails.v[i]) { l = c->letters.v[k]; c->letters.v[k] = NULL; }
        if (!l) {
            const Email *e = email_get(t->emails.v[i]);
            if (!e) continue;
            l = letter_new(t->emails.v[i]);
            l->open = t->emails.v[i] == main || !(e->flags & (F_SEEN | F_DRAFT));
        }
        vec_push(&now, l);
    }
    for (int k = 0; k < c->letters.n; k++) letter_free(c->letters.v[k]);
    free(c->letters.v);
    c->letters.v = now.v; c->letters.n = now.n; c->letters.cap = now.cap;
    if (c->current >= c->letters.n) c->current = -1;
}

// What did not go, or not to everybody, is unfolded when that is new: else it says so where nobody sees it, and the bar has gone, for the conversation lies open (593). Whoever
// folds it afterwards has it folded
static void conv_stuck(Conv *c) {
    for (int i = 0; i < c->letters.n; i++) {
        Letter *l = c->letters.v[i];
        const bool stuck = outbox_for(l->email).state == 2 || outbox_copies(l->email).state == 2;
        if (stuck && !l->stuck) l->open = true;
        l->stuck = stuck;
    }
}

// Opened from a search: what it has found is unfolded as well, not only the newest
static void conv_found(Conv *c) {
    if (!app.search[0] || !app.query.threads || app_lent()) return;
    Query q = app.query;
    q.threads = false, q.search = app.search;
    List l = mail_list(&q);
    for (int i = 0; i < c->letters.n; i++) for (int k = 0; k < l.n && !c->letters.v[i]->open; k++) c->letters.v[i]->open = l.v[k] == c->letters.v[i]->email;
    mail_list(&app.query); // the one that is showing stays the one that was asked for last
}

bool window_there(const UI *ui) {
    Window *w;
    UI *each;
    for (int i = 0; letter_window(i, &w, &each); i++) if (each == ui) return true;
    return ui == main_ui();
}
static Conv *conv_get(UI *ui, int thread) {
    enum { KEEP = 3 }; // so that going back and forth finds everything as it was
    int mine = 0, old = -1;
    for (int i = convs.n - 1; i >= 0; i--) {
        Conv *c = convs.v[i];
        if (c->thread == thread && c->ui == ui) { c->used = frame_no; return c; }
        if (c->ui == ui) { mine++; if (old < 0 || c->used < convs.v[old]->used) old = i; }
        else if (!window_there(c->ui)) { conv_free(c); vec_del(&convs, i); if (old > i) old--; }
    }
    if (mine >= KEEP) { conv_free(convs.v[old]); vec_del(&convs, old); }
    Conv *c = xcalloc(1, sizeof *c);
    vec_push(&convs, c);
    c->thread = thread;
    c->ui = ui;
    c->used = frame_no;
    c->current = -1;
    c->since = ui->now;
    return c;
}

// Another letter of the same conversation was chosen in the list: it opens as if one came from elsewhere
static void conv_choose(Conv *c, int id) {
    if (c->chosen == id) return;
    c->chosen = id;
    if (!c->letters.n) return;
    const Thread *t = thread_get(c->thread);
    int main = id ? id : t ? newest_real(t) : 0;
    for (int i = 0; i < c->letters.n; i++) {
        const Email *e = email_get(c->letters.v[i]->email);
        c->letters.v[i]->open = c->letters.v[i]->email == main || (e && !(e->flags & (F_SEEN | F_DRAFT)));
        c->letters.v[i]->stuck = false;
    }
    c->current = -1;
    c->marked = c->moved = false;
}

static Letter *conv_letter(const Conv *c, int email) {
    for (int i = 0; email && i < c->letters.n; i++)
        if (c->letters.v[i]->email == email) return c->letters.v[i];
    return NULL;
}
// The letter it is about, and the one that an answer goes to: never a draft
static Letter *conv_answered(const Conv *c) {
    const Thread *t = c ? thread_get(c->thread) : NULL;
    const Email *e = c && c->chosen ? email_get(c->chosen) : NULL;
    Letter *l = e && !(e->flags & F_DRAFT) ? conv_letter(c, c->chosen) : NULL;
    return l ? l : t ? conv_letter(c, newest_real(t)) : NULL;
}
static Letter *conv_main(const Conv *c) {
    Letter *l = c ? conv_letter(c, c->chosen) : NULL;
    return l ? l : conv_answered(c);
}

static Letter *conv_current(const Conv *c) { return c && c->current >= 0 && c->current < c->letters.n ? c->letters.v[c->current] : conv_main(c); }

void reader_fold(Letter *l, bool open) {
    l->open = open;
    if (cur) {
        cur->moved = true;
        for (int i = 0; i < cur->letters.n; i++) if (cur->letters.v[i] == l) cur->current = i;
        cur->marked = false;
    }
    reader_focus();
    ui_repaint(app.ui);
}

// What is marked in a letter, be it as its sender made it or its bare words
static bool letter_marked(const Letter *l) { return l->doc ? doc_has_selection(l->doc) : l->lost == LOST_WORDS && l->words && plain_marked(l->words); }
static void letter_marked_text(const Letter *l, Buf *out) { if (l->doc) doc_selection_text(l->doc, out); else if (l->words) plain_marked_text(l->words, out); }
static void letter_mark(Letter *l, bool all) {
    if (l->words) plain_mark(l->words, all);
    if (l->doc && all) doc_select_all(l->doc);
    else if (l->doc) doc_select_clear(l->doc);
}

void reader_select_only(Letter *l) {
    for (int i = 0; cur && i < cur->letters.n; i++) {
        Letter *o = cur->letters.v[i];
        if (o != l) letter_mark(o, false);
        if (o == l) { cur->current = i; cur->marked = false; }
    }
}

static Letter *selected_letter(const Conv *c) {
    for (int i = 0; c && i < c->letters.n; i++)
        if (letter_marked(c->letters.v[i])) return c->letters.v[i];
    return NULL;
}

static struct { u32 letter; Later what; } later;
bool reader_later(const Letter *l, Later what) {
    if (!l->doc || !doc_waits(l->doc)) return false;
    later.letter = l->serial, later.what = what;
    return true;
}
void reader_marked(Letter *l) {
    Buf b = {0};
    letter_marked_text(l, &b);
    if (!reader_later(l, LATER_MARKED) && b.n) clip_set_primary(b.p);
    buf_free(&b);
}
void reader_copy(Letter *l) {
    if (!l || !letter_marked(l)) return;
    Buf text = {0}, html = {0};
    letter_marked_text(l, &text);
    if (l->doc) doc_selection_clip(l->doc, &html); // with its own pictures in it, and without the address of any that is kept back
    if (reader_later(l, LATER_COPY)) { buf_free(&text); buf_free(&html); return; }
    ClipItem items[] = {
        {"text/html", html.p ? html.p : "", html.n},
        {"text/plain;charset=utf-8", text.p ? text.p : "", text.n},
        {"text/plain", text.p ? text.p : "", text.n},
    };
    if (html.n) clip_set(items, 3);
    else clip_set(items + 1, 2);
    buf_free(&text);
    buf_free(&html);
}

static void copy_text(const char *s) {
    clip_set((ClipItem[]){{"text/plain;charset=utf-8", s, strlen(s)}, {"text/plain", s, strlen(s)}}, 2);
    ui_toast(app.ui, tr("Copied"), NULL, NULL, NULL);
}

// ── Links ───────────────────────────────────────────────────────
static struct { bool open; char href[4096], says[256], goes[256]; } trap;

static void link_go(const char *href) {
    if (str_istarts(href, "mailto:")) {
        Draft d = {0};
        draft_mailto(href, &d);
        const Letter *in = conv_current(cur);
        const Email *e = in ? email_get(in->email) : NULL;
        if (e) draft_writes_as(e, &d); // the letter came to one of ours, and that one writes (661)
        compose_open(&d);
    } else if (str_istarts(href, "http://") || str_istarts(href, "https://") || str_istarts(href, "tel:")) open_uri(href, NULL);
    else if (href[0] != '#') ui_toast(app.ui, tr("This kind of link cannot be opened from a letter"), NULL, NULL, NULL);
}

void reader_follow(const DocHit *h) {
    if (!h->href) return;
    if (!h->deceptive || strlen(h->href) >= sizeof trap.href) { link_go(h->href); return; }
    trap.open = true;
    snprintf(trap.href, sizeof trap.href, "%s", h->href);
    if (!host_of(h->text ? h->text : "", trap.says, sizeof trap.says)) snprintf(trap.says, sizeof trap.says, "%s", h->text ? h->text : "");
    if (!host_of(h->href, trap.goes, sizeof trap.goes)) snprintf(trap.goes, sizeof trap.goes, "%s", h->href);
    ui_repaint(app.ui);
}

static void trap_dialog(UI *ui) {
    if (!trap.open) return;
    Rect b;
    const Choice v[] = {{ID("stay"), tr("Stay here"), BTN_PRIMARY}, {ID("go"), tr("Open it anyway"), BTN_DANGER}};
    const char *title = tr("This link goes somewhere else");
    float w = MIN(MAX(480, 48 + ui_answers_width(ui, v, 2)), ui->w - 32), ah = ui_answers_height(ui, v, 2, w - 48, 32), line = ui_line(ui, 24), label = ui_line(ui, 96);
    float th = dl_paragraph(NULL, ui_type(ui, T_TITLE), rect(0, 0, w - 48, 0), 28, 0, 0, title, -1), url_h = dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, w - 48, 0), 18, 3, 0, trap.href, -1);
    if (!ui_modal_begin(ui, ID("trap"), &trap.open, w, 24 + th + 16 + 2 * line + 8 + url_h + 24 + ah + 24, &b)) return;
    const Theme *t = ui->t;
    b = inset(b, 24, 24);
    dl_paragraph(ui->d, ui_type(ui, T_TITLE), cut_top(&b, th), 28, 0, t->text, title, -1);
    cut_top(&b, 16);
    Rect row = cut_top(&b, line);
    ui_text(ui, cut_left(&row, label), T_BODY, t->text2, -1, tr("It says"));
    ui_text(ui, row, T_BODY_MED, t->text, -1, trap.says);
    row = cut_top(&b, line);
    ui_text(ui, cut_left(&row, label), T_BODY, t->text2, -1, tr("It goes to"));
    ui_text(ui, row, T_BODY_BOLD, t->danger, -1, address_fit(ui, ui_type(ui, T_BODY_BOLD), trap.goes, row.w));
    cut_top(&b, 8);
    dl_paragraph(ui->d, ui_type(ui, T_SMALL), rect(b.x, b.y, b.w, url_h), 18, 3, t->text2, trap.href, -1);
    int said = ui_answers(ui, v, 2, cut_bottom(&b, ah), 32);
    if (said >= 0) trap.open = false;
    if (said == 1) link_go(trap.href);
    ui_modal_end(ui);
}

// ── Menus ───────────────────────────────────────────────────────
static struct { MenuKind kind; u32 letter; char *a, *b; int index; } menu;

void reader_menu(Letter *l, MenuKind kind, const char *a, const char *b, int index) {
    UI *ui = app.ui;
    char *na = xstrdup(arena_printf(&ui->frame, "%s%s", kind == MENU_IMAGE && a && str_starts(a, "//") ? "https:" : "", a ? a : "")), *nb = xstrdup(b ? b : ""); // as it was asked for
    free(menu.a);
    free(menu.b);
    menu.a = na; menu.b = nb;
    menu.kind = kind; menu.letter = l->serial; menu.index = index;
    ui_menu_open(ui, hash_str("reader menu"), ui->mx, ui->my);
}

enum { M_OPEN = 1, M_COPY, M_COPY_TEXT, M_WRITE, M_CARD, M_FIND_FROM, M_BLOCK, M_QUOTE, M_SEARCH, M_ALL, M_SAVE, M_SAVE_ALL, M_REPLY, M_REPLY_ALL,
       M_FORWARD, M_FORWARD_FILE, M_STAR, M_UNREAD, M_COLOURS, M_FOLD, M_DETAILS, M_SOURCE, M_EML, M_TRANSLATE, M_SUMMARY, M_PICTURES, M_PREVIEW, M_TRASH };

bool reader_sealed(int email) {
    for (int i = 0; cur && i < cur->letters.n; i++) if (cur->letters.v[i]->email == email && letter_sealed(cur->letters.v[i])) return true;
    return email_sealed(email_get(email));
}
enum { ANSWER_ALL = 1, ANSWER_FORWARD = 2, ANSWER_FILE = 4 };
static void answer_open(int email, int what, const char *quote, bool beside) {
    Draft d = {0};
    if (what & ANSWER_FORWARD) draft_forward(email, what & ANSWER_FILE, &d);
    else draft_reply(email, what & ANSWER_ALL, quote, &d);
    d.encrypt = reader_sealed(email); // from the first word on, or it would lie among the drafts in the clear
    int before = app.composers.n;
    compose_there(&d, beside);
    if (quote && *quote && app.composers.n > before) app.composers.v[app.composers.n - 1]->shut = SHUT_NOT; // these words were chosen
}
static void answer_here(int email, bool ok, int what, bool beside) {
    if (!email_get(email)) return;
    if (!ok && what & ANSWER_FORWARD) { shell_error(tr("This letter could not be loaded, so it cannot be forwarded now.")); return; } // cut short it would not be the letter
    if (!ok) shell_error(tr("The letter could not be loaded, so it is not quoted."));
    answer_open(email, what, ok ? NULL : "", beside);
}
void reader_answer(int email, bool all, bool forward, bool file, const char *quote) {
    int what = (all ? ANSWER_ALL : 0) | (forward ? ANSWER_FORWARD : 0) | (file ? ANSWER_FILE : 0);
    if (quote) answer_open(email, what, quote, app_lent()); // these words are here
    else when_here(email, what, answer_here);
}

// Only the marked words are quoted
static bool answer_selection(const Letter *l) {
    Buf html = {0};
    if (l && l->doc && doc_has_selection(l->doc)) doc_selection_html(l->doc, &html);
    else if (l && letter_marked(l)) {
        Buf text = {0};
        letter_marked_text(l, &text);
        for (const char *s = text.p; s && *s;) {
            int n = (int)strcspn(s, "\n");
            html_escape(&html, s, n);
            if (*(s += n)) buf_str(&html, "<br>"), s++;
        }
        buf_free(&text);
    } // neither: it may have been locked or taken apart meanwhile
    if (l && reader_later(l, LATER_QUOTE)) { buf_free(&html); return true; }
    bool some = html.n;
    if (some) reader_answer(l->email, false, false, false, html.p);
    buf_free(&html);
    return some;
}
// What Reply means in the open conversation: with words marked in it, these
bool reader_has_selection(void) { return cur && cur->ui == app.ui && app.thread && cur->thread == app.thread && !app.selected.n && selected_letter(cur); }

static void search_marked(UI *ui, const Letter *l) {
    Buf text = {0};
    letter_marked_text(l, &text);
    if (reader_later(l, LATER_SEARCH)) { buf_free(&text); return; }
    for (size_t i = 0; i < text.n; i++) if ((u8)text.p[i] < 32 || text.p[i] == '"') text.p[i] = ' ';
    if (text.p) do_search(arena_printf(&ui->frame, "\"%.*s\"", (int)utf8_after(text.p, (int)text.n, (int)MIN(text.n, 120) - 1), text.p));
    buf_free(&text);
}
static void later_now(UI *ui) {
    Letter *l = later.what ? letter_find(later.letter) : NULL;
    if (l && l->doc && doc_waits(l->doc)) return;
    Later what = later.what;
    later.what = 0;
    if (!l) return;
    switch (what) { // each may put itself off once more
    case LATER_COPY: reader_copy(l); break;
    case LATER_MARKED: reader_marked(l); break;
    case LATER_QUOTE: answer_selection(l); break;
    case LATER_SEARCH: search_marked(ui, l); break;
    case LATER_TRANSLATE: letter_ask(l, false); break;
    case LATER_SUMMARY: letter_ask(l, true); break;
    }
}
static void search_from(const char *email) {
    char q[400];
    snprintf(q, sizeof q, "from:%s", email);
    do_search(q);
}

static void picture_bytes(const void *data, size_t n, const char *err, void *user) {
    char *name = user;
    if (err || !data) ui_toast(app.ui, tr("The picture could not be loaded"), NULL, NULL, NULL);
    else save_bytes(name, data, n);
    free(name);
}

static void picture_save(Letter *l, const char *src) {
    if (str_istarts(src, "http")) {
        if (!letter_picture_may(l, src)) return; // the menu does not offer it
        const char *base = strrchr(src, '/');
        char name[120];
        snprintf(name, sizeof name, "%.*s", base ? (int)MIN(strcspn(base + 1, "?#"), 100) : 0, base ? base + 1 : "");
        mail_remote(src, picture_bytes, xstrdup(*name ? name : tr("Picture")));
        return;
    }
    const Email *e = letter_mail(l);
    for (int i = 0; e && str_istarts(src, "cid:") && i < e->files.n; i++) {
        const char *c = e->files.v[i].cid;
        if (c && *c == '<') c++;
        if (c && !strncasecmp(c, src + 4, strcspn(c, ">"))) { file_save(l->email, i); return; }
    }
}

static void picture_copy(Letter *l, const char *src) {
    for (LetterPic *p = l->pics; p; p = p->next)
        if (p->im && str_eq(p->url, src)) {
            Buf png = {0};
            png_encode(p->im->px, p->im->w, p->im->h, p->im->w, &png);
            clip_set(&(ClipItem){"image/png", png.p, png.n}, 1);
            buf_free(&png);
            return;
        }
}

static void letter_file(const void *data, size_t n, const char *err, void *user) {
    char *name = user;
    if (err || !data) ui_toast(app.ui, tr("The letter could not be loaded"), NULL, NULL, NULL);
    else save_bytes(name, data, n);
    free(name);
}
static char *letter_file_name(const Email *e) {
    char s[160], name[200];
    subject_text(e, s, sizeof s - 4);
    snprintf(name, sizeof name, "%.*s.eml", (int)strlen(s), s);
    return xstrdup(name);
}

#define ITEM(...) (m[n++] = (MenuItem){__VA_ARGS__})
static void menus(UI *ui) {
    Id owner = hash_str("reader menu");
    Letter *l = letter_find(menu.letter);
    const Email *e = l ? email_get(l->email) : NULL;
    if (!e || menu.kind == MENU_NONE) return;
    MenuItem m[28];
    int n = 0;
    bool web = str_istarts(menu.a, "http");
    switch (menu.kind) {
    case MENU_LINK:
        if (str_istarts(menu.a, "mailto:")) ITEM(tr("Write to this address"), .icon = IC_COMPOSE, .id = M_OPEN);
        else ITEM(tr("Open the link"), .icon = IC_EXTERNAL, .id = M_OPEN);
        ITEM(str_istarts(menu.a, "mailto:") ? tr("Copy the address") : tr("Copy the link"), .icon = IC_COPY, .id = M_COPY);
        if (*menu.b) ITEM(tr("Copy its text"), .id = M_COPY_TEXT);
        break;
    case MENU_ADDR:
        ITEM(tr("Write to this address"), .icon = IC_COMPOSE, .id = M_WRITE);
        ITEM(tr("Copy the address"), .icon = IC_COPY, .id = M_COPY);
        ITEM(tr("Show the contact"), .icon = IC_PERSON, .id = M_CARD);
        ITEM(tr("Find letters from here"), .icon = IC_SEARCH, .id = M_FIND_FROM);
        if (!reader_is_me(menu.a)) { ITEM(0); ITEM(is_blocked(menu.a) ? tr("Unblock") : tr("Block"), .icon = IC_BLOCK, .id = M_BLOCK, .danger = !is_blocked(menu.a)); }
        break;
    case MENU_IMAGE:
        if (letter_picture_may(l, menu.a)) ITEM(tr("Save the picture"), .icon = IC_DOWNLOAD, .id = M_SAVE);
        ITEM(tr("Copy the picture"), .icon = IC_COPY, .id = M_COPY);
        if (web) ITEM(tr("Copy its address"), .icon = IC_LINK, .id = M_COPY_TEXT);
        break;
    case MENU_TEXT:
        ITEM(tr("Copy"), .icon = IC_COPY, .shortcut = "ctrl+c", .id = M_COPY);
        ITEM(tr("Reply to the selection"), .icon = IC_REPLY, .id = M_QUOTE);
        ITEM(tr("Search mail for this"), .icon = IC_SEARCH, .id = M_SEARCH);
        if (*cfg.translate_cmd) ITEM(tr("Translate"), .icon = IC_TRANSLATE, .id = M_TRANSLATE);
        ITEM(0);
        ITEM(tr("Select all"), .shortcut = "ctrl+a", .id = M_ALL);
        break;
    case MENU_FILE:
        ITEM(tr("Preview"), .icon = IC_EYE, .id = M_PREVIEW);
        ITEM(tr("Open"), .icon = IC_EXTERNAL, .id = M_OPEN);
        ITEM(tr("Save"), .icon = IC_DOWNLOAD, .id = M_SAVE);
        if (letter_mail(l) && file_count(letter_mail(l)) > 1) ITEM(tr("Save all"), .id = M_SAVE_ALL);
        break;
    case MENU_LETTER:
        if (!(e->flags & F_DRAFT)) {
            ITEM(tr("Reply"), .icon = IC_REPLY, .id = M_REPLY);
            ITEM(tr("Reply to all"), .icon = IC_REPLY_ALL, .id = M_REPLY_ALL);
            ITEM(tr("Forward"), .icon = IC_FORWARD, .id = M_FORWARD);
            ITEM(tr("Forward as attachment"), .icon = IC_ATTACH, .id = M_FORWARD_FILE);
            ITEM(0);
        }
        ITEM(e->flags & F_STAR ? tr("Remove star") : tr("Star"), .icon = e->flags & F_STAR ? IC_STAR_FILL : IC_STAR, .id = M_STAR, .disabled = !letter_may(CMD_STAR, l->email));
        ITEM(tr("Unread from here"), .icon = IC_UNREAD, .id = M_UNREAD, .disabled = !letter_may(CMD_UNREAD, l->email));
        if (cur && cur->letters.n > 1) ITEM(tr("Fold"), .icon = IC_COLLAPSE, .id = M_FOLD);
        if (l->doc && l->blocked && !letter_sealed(l)) ITEM(tr("Show pictures"), .icon = IC_IMAGE, .id = M_PICTURES);
        if (ui->t->dark && l->doc && letter_mail(l)->html) ITEM(tr("Original colours"), .icon = IC_PALETTE, .id = M_COLOURS, .checked = l->original);
        if (*cfg.translate_cmd) ITEM(tr("Translate"), .icon = IC_TRANSLATE, .id = M_TRANSLATE);
        if (*cfg.summarize_cmd) ITEM(tr("Summarise"), .icon = IC_SPARK, .id = M_SUMMARY);
        ITEM(0);
        ITEM(tr("Checks and headers"), .icon = IC_SHIELD, .id = M_DETAILS);
        ITEM(tr("Source"), .icon = IC_CODE, .id = M_SOURCE);
        ITEM(tr("Save this letter"), .icon = IC_DOWNLOAD, .id = M_EML);
        ITEM(letters_doomed(&l->email, 1) ? tr("Delete for good") : tr("Delete this letter"), .icon = IC_TRASH, .id = M_TRASH, .danger = true, .disabled = outbox_for(e->id).id || !(letters_doomed(&l->email, 1) || letter_may(CMD_TRASH, l->email)));
        const char *why = letter_why(CMD_STAR, l->email);
        if (!why) why = letter_why(CMD_UNREAD, l->email);
        if (!why && !letters_doomed(&l->email, 1)) why = letter_why(CMD_TRASH, l->email);
        if (why) { ITEM(0); ITEM(why); } // what is grey above
        break;
    default: return;
    }
    int id = ui_menu(ui, owner, m, n, false);
    if (!id) return;
    const char *a = menu.a;
    switch (id) {
    case M_OPEN:
        if (menu.kind == MENU_FILE) file_open(l->email, menu.index);
        else reader_follow(&(DocHit){.href = a, .text = menu.b, .deceptive = menu.index});
        break;
    case M_COPY:
        if (menu.kind == MENU_TEXT) reader_copy(l);
        else if (menu.kind == MENU_IMAGE) picture_copy(l, a);
        else copy_text(str_istarts(a, "mailto:") ? arena_printf(&ui->frame, "%.*s", (int)strcspn(a + 7, "?"), a + 7) : a);
        break;
    case M_COPY_TEXT: copy_text(menu.kind == MENU_IMAGE ? a : menu.b); break;
    case M_WRITE: {
        Draft d = {.account = e->account};
        vec_push(&d.to, ((Addr){xstrdup(menu.b), xstrdup(a)}));
        compose_open(&d);
        break;
    }
    case M_CARD: contact_card_open(a, menu.b, rect(ui->mx, ui->my, 1, 1)); break;
    case M_FIND_FROM: search_from(a); break;
    case M_BLOCK: {
        bool on = !is_blocked(a);
        act_block(a, on);
        ui_toast(ui, arena_printf(&ui->frame, on ? tr("Blocked %s") : tr("Unblocked %s"), a), NULL, NULL, NULL);
        break;
    }
    case M_QUOTE: answer_selection(l); break;
    case M_SEARCH: search_marked(ui, l); break;
    case M_ALL: reader_select_only(l); letter_mark(l, true); break;
    case M_SAVE: if (menu.kind == MENU_FILE) file_save(l->email, menu.index); else picture_save(l, a); break;
    case M_SAVE_ALL: file_save_all(l->email); break;
    case M_PREVIEW: preview_open(l->email, menu.index); break;
    case M_REPLY: reader_answer(l->email, false, false, false, NULL); break;
    case M_REPLY_ALL: reader_answer(l->email, true, false, false, NULL); break;
    case M_FORWARD: reader_answer(l->email, false, true, false, NULL); break;
    case M_FORWARD_FILE: reader_answer(l->email, false, true, true, NULL); break;
    case M_STAR: act_flag(&l->email, 1, F_STAR, !(e->flags & F_STAR)); deed_refused(); break;
    case M_UNREAD: {
        int from[256], k = 0;
        for (int i = 0; cur && i < cur->letters.n && k < 256; i++)
            if (k || cur->letters.v[i] == l) from[k++] = cur->letters.v[i]->email;
        act_flag(from, k, F_SEEN, false);
        deed_refused();
        app.thread = 0;
        break;
    }
    case M_COLOURS: l->original = !l->original; break;
    case M_FOLD: reader_fold(l, false); break;
    case M_DETAILS: reader_details(l, 0); break;
    case M_SOURCE: reader_details(l, 2); break;
    case M_EML: mail_source(l->email, letter_file, letter_file_name(e)); break;
    case M_TRANSLATE: letter_ask(l, false); break;
    case M_SUMMARY: letter_ask(l, true); break;
    case M_PICTURES: letter_allow_pictures(l, false); break;
    case M_TRASH:
        if (letters_doomed(&l->email, 1)) { letters_destroy(&l->email, 1); break; }
        letter_trash(l->email); // what also lies in another mailbox only leaves the one that is looked at
        break;
    default: break;
    }
}

// ── Details: checks, headers, source ────────────────────────────
static struct { bool open; u32 letter; int page; Doc *doc; int doc_page; Buf source; bool loading, failed, lost, copying; const char *why; float width, tall; } details;

static void details_drop(void) {
    doc_free(details.doc);
    details.doc = NULL;
    details.lost = details.copying = false;
}

void reader_details(Letter *l, int page) {
    details_drop();
    buf_free(&details.source);
    details.open = true;
    details.failed = details.loading = false;
    details.letter = l->serial;
    details.page = page;
    ui_repaint(app.ui);
}

static void source_there(const void *data, size_t n, const char *err, void *user) {
    if (details.letter != (u32)(uintptr_t)user) return;
    details.loading = false;
    details.failed = err || !data;
    if (!details.failed) { buf_free(&details.source); buf_add(&details.source, data, n); }
    details_drop();
    views_repaint();
}

// A row: its name on the left, what is to be said beside it, in as many lines as it takes: half a warning is none (450)
static float label_w(UI *ui, float w) { // so that no word of a name is broken
    const char *all[] = {tr("Signature"), tr("Signed by"), tr("Fingerprint"), tr("Certificate"), tr("Kind"), tr("Encryption"), tr("Remark"), tr("Arrived"), tr("Sent on"), tr("Size"), tr("Mailing list"), tr("Letter id")};
    float need = 0;
    for (int i = 0; i < COUNT(all); i++)
        for (const char *s = all[i]; *s; s += strspn(s, " ")) { int n = (int)strcspn(s, " "); need = MAX(need, text_width_l(ui->d, ui_type(ui, T_BODY), s, n)); s += n; }
    return ceilf(CLAMP(need + 12, 108, MAX(108, w * .5f)));
}
static float said(UI *ui, Rect *b, float x, Type type, float line, Color c, const char *s) {
    float h = dl_paragraph(ui->d, ui_type(ui, type), rect(b->x + x, b->y, b->w - x, 0), line, 0, c, s, -1);
    cut_top(b, h);
    return h;
}
static void check_row(UI *ui, Rect *b, const char *name, bool judged, int state, const char *yes, const char *no) {
    const Theme *t = ui->t;
    Color c = state == 1 ? t->ok : state == 2 ? t->danger : t->text3;
    float line = ui_line(ui, 20), x = label_w(ui, b->w);
    dl_icon(ui->d, state == 1 ? IC_CHECK : state == 2 ? IC_CLOSE : IC_MINUS, b->x, b->y + roundf((line - 16) / 2) + 2, 16, c);
    ui_text(ui, rect(b->x + 28, b->y + 2, x - 32, line), T_BODY_MED, t->text, -1, name);
    cut_top(b, 2);
    said(ui, b, x, T_BODY, 20, t->text, state == 1 ? tr("Passed") : state == 2 ? tr("Failed") : judged ? tr("No result") : tr("Not checked by your mail server"));
    if (state || judged) said(ui, b, x, T_SMALL, 18, t->text2, state == 1 ? yes : state == 2 ? no : tr("It says nothing about this sender"));
    cut_top(b, 6);
}
static void fact(UI *ui, Rect *b, const char *name, const char *value) {
    if (!value || !*value) return;
    float x = label_w(ui, b->w), top = b->y + 2;
    cut_top(b, 2);
    float h = dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(b->x, top, x - 8, 0), 20, 0, ui->t->text2, name, -1), v = said(ui, b, x, T_BODY, 20, ui->t->text, value);
    ui_access(ui, ID("fact-%s", name), rect(b->x, top, b->w, MAX(h, v)), "label", arena_printf(&ui->frame, "%s: %s", name, value), NULL);
    cut_top(b, MAX(0, h - v) + 2);
}

// What its issuer says of the certificate, and of which day that is
static const char *list_words(UI *ui, const Withdrawn *w) {
    char day[60];
    switch (w->is) {
    case LIST_NONE: break;
    case LIST_NOWHERE: return tr("Its issuer does not say whether it was withdrawn");
    case LIST_OFF: return tr("Not checked whether it was withdrawn: this is off in the settings");
    case LIST_COMING: return tr("Loading the list of withdrawn certificates");
    case LIST_UNSURE: return arena_printf(&ui->frame, "%s %s", tr("Not known whether it was withdrawn."), smime_list_why(w));
    case LIST_OVER: return tr("Expired since, and issuers no longer say whether such a one was withdrawn");
    case LIST_GOOD: cert_show_day(day, w->of); return arena_printf(&ui->frame, tr("Not withdrawn, says the issuer’s list of %s"), day);
    case LIST_WITHDRAWN: cert_show_day(day, w->when); return arena_printf(&ui->frame, tr("Withdrawn on %s"), day);
    }
    return NULL;
}

static float checks_page(UI *ui, Letter *l, const Email *e, Rect b) { // returns how tall it is
    float top = b.y;
    const Theme *t = ui->t;
    if (l->warning >= WARN_LINKS) {
        float h = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, b.w - 52, 0), 20, 0, 0, l->warn_text, -1) + 20;
        Rect r = cut_top(&b, h);
        Color c = l->warning == WARN_LINKS ? t->warn : t->danger;
        dl_rect(ui->d, r, with_alpha(c, t->dark ? 0.14f : 0.1f), 6);
        dl_icon(ui->d, IC_WARNING, r.x + 12, r.y + 12, 16, c);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(r.x + 40, r.y + 10, r.w - 52, h), 20, 0, t->text, l->warn_text, -1);
        cut_top(&b, 16);
    }
    check_row(ui, &b, "DMARC", e->judged, e->dmarc, tr("The address you see is the one that was checked"), tr("The address you see is not the one that sent this"));
    check_row(ui, &b, "DKIM", e->judged, e->dkim, tr("Signed by the sender's server, and not changed on the way"), tr("The server's signature does not match the letter"));
    check_row(ui, &b, "SPF", e->judged, e->spf, tr("Came from a server that may send for this address"), tr("Came from a server that may not send for this address"));
    const CryptoResult *s = l->sec;
    if (s) {
        static const char *const words[] = {[SEAL_NONE] = "Not signed", [SEAL_GOOD] = "Good", [SEAL_UNCHECKED] = "Could not be checked", [SEAL_DOUBTFUL] = "Proves nothing",
                                            [SEAL_STRANGER] = "Made by someone other than the sender", [SEAL_BROKEN] = "Broken"};
        cut_top(&b, 8);
        ui_separator(ui, cut_top(&b, 1));
        cut_top(&b, 12);
        fact(ui, &b, tr("Signature"), tr(words[seal_of(s)]));
        fact(ui, &b, tr("Signed by"), s->signer);
        fact(ui, &b, tr("Fingerprint"), s->fingerprint);
        fact(ui, &b, tr("Certificate"), list_words(ui, &s->list));
        fact(ui, &b, tr("Kind"), l->sec_smime ? "S/MIME" : "OpenPGP");
        fact(ui, &b, tr("Encryption"), !s->encrypted ? tr("Not encrypted") : s->decrypted ? tr("Encrypted; opened with your key") : tr("Encrypted; not opened"));
        fact(ui, &b, tr("Remark"), *s->error ? tr(s->error) : NULL);
    }
    cut_top(&b, 8);
    ui_separator(ui, cut_top(&b, 1));
    cut_top(&b, 12);
    char when[80], size[32];
    time_exact(when, sizeof when, e->date);
    size_text(size, sizeof size, e->size);
    fact(ui, &b, tr("Arrived"), when);
    if (e->sent) { time_exact(when, sizeof when, e->sent); fact(ui, &b, tr("Sent on"), when); }
    fact(ui, &b, tr("Size"), size);
    fact(ui, &b, tr("Mailing list"), e->list_id);
    fact(ui, &b, tr("Letter id"), e->message_id);
    return b.y - top;
}

// Tabs as wide as their words, or a menu where even that has no room
static float tabs_width(UI *ui, const char *const *items, int n) {
    float w = 0;
    for (int i = 0; i < n; i++) w = MAX(w, text_width_l(ui->d, ui_type(ui, T_BODY_MED), items[i], -1));
    return ceilf((w + 28) * (float)n + 4);
}

static void details_dialog(UI *ui) {
    if (!details.open) { if (details.doc) details_drop(); return; }
    Letter *l = letter_find(details.letter);
    const Email *e = l ? email_get(l->email) : NULL;
    if (!e) { details.open = false; return; }
    Rect b;
    if (!ui_modal_begin(ui, ID("details"), &details.open, 800, MIN(580, ui->h - 48), &b)) return;
    const Theme *t = ui->t;
    static const char *const names[] = {"Checks", "Headers", "Source"};
    const char *items[] = {tr(names[0]), tr(names[1]), tr(names[2])};
    b = inset(b, 24, 24);
    Rect top = cut_top(&b, 32);
    Rect close = cut_right(&top, 32);
    if (ui_icon_button(ui, ID("close"), close, IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close")), BTN_QUIET)) details.open = false;
    float copy_w = ui_button_width(ui, IC_COPY, tr("Copy"), BTN_QUIET), tabs_w = MAX(300, tabs_width(ui, items, 3)), room = top.w - copy_w - 16;
    Rect tabs = rect(top.x, top.y, MIN(tabs_w, room), 32);
    if (tabs_w <= room) ui_segmented(ui, ID("pages"), tabs, items, 3, &details.page);
    else {
        tabs.w = 0;
        for (int i = 0; i < 3; i++) tabs.w = MAX(tabs.w, text_width_l(ui->d, ui_type(ui, T_BODY_MED), items[i], -1) + 52);
        tabs.w = MIN(tabs.w, details.page ? room : top.w - 8);
        ui_select(ui, ID("pages menu"), tabs, items, 3, &details.page);
    }
    ui_access(ui, tabs_w <= room ? ID("pages") : ID("pages menu"), tabs, tabs_w <= room ? "tablist" : "combobox", tr("What to show"), items[details.page]);
    if (details.page) {
        cut_right(&top, 8);
        if (ui_button(ui, ID("copy"), cut_right(&top, copy_w), IC_COPY, tr("Copy"), BTN_QUIET)) copy_text(details.page == 1 ? (e->headers ? e->headers : "") : details.source.p ? details.source.p : "");
    }
    cut_top(&b, 20);
    if (details.page == 0) { // as tall as the last frame has found it
        bool longer = details.tall > b.h;
        Scroll sc = ui_scroll_begin(ui, ID("checks"), b, details.tall);
        float tall = checks_page(ui, l, e, rect(b.x, roundf(b.y - *sc.offset), b.w - (longer ? 14 : 0), 1e5f));
        ui_scroll_end(ui, &sc);
        if (fabsf(tall - details.tall) > .5f) details.tall = tall, ui_repaint(ui);
    }
    else {
        if (details.page == 2 && !details.source.n && !details.loading && !details.failed) {
            details.loading = true;
            mail_source(l->email, source_there, (void *)(uintptr_t)l->serial);
        }
        if (details.doc_page != details.page) details_drop();
        const char *s = details.page == 1 ? e->headers : details.source.p;
        size_t n = s ? details.page == 1 ? strlen(s) : details.source.n : 0;
        if (!details.doc && n && !details.lost) {
            DocOptions o = l->opt;
            o.box = NULL; // its own, so that it takes no letter along
            o.dark = t->dark; o.keep_colors = false; o.image = NULL; o.begin = NULL; o.frame = NULL; o.user = NULL; // the letter may go before this does
            o.text = t->text; o.link = t->text; o.quote = t->text; o.sheet = t->raised;
            o.select = with_alpha(t->link, 0.28f); o.find = t->find;
            o.body = ui_type(ui, T_MONO);
            details.doc = doc_lines(s, MIN(n, 512u << 10), &o);
            details.doc_page = details.page;
        }
        float h = details.doc ? doc_layout(details.doc, b.w - 16, 1) : 0;
        if (details.doc && doc_lost(details.doc)) details_drop(), details.lost = true, details.why = lost_letter();
        if (!h && details.doc && doc_waits(details.doc)) ui_spinner(ui, b.x + 10, b.y + 12, 8, t->text3);
        else if (details.lost) {
            if (lost_view(ui, b, details.why, false, false) == LOST_AGAIN) details.lost = false;
        } else if (details.failed && details.page == 2) ui_text(ui, cut_top(&b, 24), T_BODY, t->text2, -1, tr("The source could not be loaded. Try again when you are online."));
        else if (!details.doc) {
            if (details.loading) ui_spinner(ui, b.x + 10, b.y + 12, 8, t->text3);
            else ui_text(ui, cut_top(&b, 24), T_BODY, t->text2, -1, tr("There is nothing to show."));
        } else {
            Scroll sc = ui_scroll_begin(ui, ID("source %d", details.page), b, h);
            Rect r = rect(b.x, roundf(b.y - *sc.offset), b.w - 16, h);
            Hit hit = ui_hit(ui, ID("source text"), rect_and(r, b));
            if (hit.hover) ui_cursor(ui, CUR_TEXT);
            if (hit.pressed) doc_select_start(details.doc, ui->mx - r.x, ui->my - r.y, hit.clicks);
            else if (hit.held) { doc_select_to(details.doc, ui->mx - r.x, ui->my - r.y); ui_track(ui); }
            doc_draw(details.doc, ui->d, r.x, r.y, rect_and(r, b));
            ui_scroll_end(ui, &sc);
            details.copying |= doc_has_selection(details.doc) && ui_shortcut(ui, "ctrl+c");
            if (details.copying) {
                Buf text = {0};
                doc_selection_text(details.doc, &text);
                details.copying = doc_waits(details.doc);
                if (text.p && !details.copying) copy_text(text.p);
                buf_free(&text);
            }
        }
    }
    ui_modal_end(ui);
}

// ── Find ────────────────────────────────────────────────────────
// What is quoted is looked through as well, folded or not. It stays unfolded only where that finds more, and folds again
// with the next word; when the search ends, everywhere but where one has come to
// Each step may have to wait for its answer. false: it goes on from there when that is here
enum { FIND_NEW, FIND_AS_IT_IS, FIND_TURNED, FIND_BACK, FIND_DONE };
static bool find_in(Letter *l, const char *needle, bool here) {
    if (l->find_step == FIND_NEW) {
        if (l->dug && !(here && !*needle)) doc_toggle_quote(l->doc);
        l->dug = false;
        l->find_step = FIND_AS_IT_IS;
    }
    while (l->find_step != FIND_DONE) {
        int hits = doc_find(l->doc, needle);
        bool quote = doc_has_quote(l->doc);
        if (doc_waits(l->doc)) return false;
        if (l->find_step == FIND_TURNED && hits <= l->hits) { doc_toggle_quote(l->doc); l->find_step = FIND_BACK; continue; }
        l->dug = l->find_step == FIND_TURNED;
        l->hits = hits;
        if (l->find_step == FIND_AS_IT_IS && *needle && quote && !l->turned) { doc_toggle_quote(l->doc); l->find_step = FIND_TURNED; } // whoever folds it himself has the last word
        else l->find_step = FIND_DONE;
    }
    return true;
}

static void find_run(UI *ui, Conv *c) {
    const char *needle = c->finding && c->needle.p ? c->needle.p : "";
    u64 word = hash_str(needle), key = word;
    for (int i = 0; i < c->letters.n; i++) {
        if (word != c->find_word) c->letters.v[i]->turned = 0;
        key = hash_bytes(&c->letters.v[i]->doc, sizeof(Doc *), key + (u64)c->letters.v[i]->turned + 1000 * c->letters.v[i]->lost);
    }
    c->find_word = word;
    if (key == c->find_key && !c->find_waits) return;
    if (key != c->find_key) for (int i = 0; i < c->letters.n; i++) c->letters.v[i]->find_step = FIND_NEW, c->letters.v[i]->hits = 0;
    c->find_key = key;
    c->hits = 0;
    c->find_waits = false;
    for (int i = 0; i < c->letters.n; i++) {
        Letter *l = c->letters.v[i];
        if (l->doc) c->find_waits |= !find_in(l, needle, l->serial == c->hit_letter);
        else l->hits = l->lost == LOST_WORDS && l->words ? plain_find(ui, l->words, needle, -1, 0, NULL) : 0;
        c->hits += l->hits;
    }
    c->hit = MIN(c->hit, MAX(0, c->hits - 1));
    c->find_fresh = c->hits > 0;
    ui_repaint(ui);
}

static void find_step(Conv *c, int dir) {
    if (!c->hits) return;
    c->hit = (c->hit + dir + c->hits) % c->hits;
    c->find_fresh = true;
}

static void find_bar(UI *ui, Conv *c, Rect r) {
    if (!c->finding) return;
    const Theme *t = ui->t;
    float w = MIN(380, r.w - 24);
    Rect b = rect(r.x + r.w - w - 16, r.y + 8, w, 48);
    dl_shadow(ui->d, b, 10, 20, 6, t->shadow);
    dl_rect(ui->d, b, t->raised, 10);
    dl_border(ui->d, b, t->line, 10, 1);
    ui_hit(ui, ID("find ground"), b);
    Rect in = inset(b, 8, 8);
    if (ui_icon_button(ui, ID("find close"), cut_right(&in, 32), IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close")), BTN_QUIET)) c->finding = false;
    if (ui_icon_button(ui, ID("find next"), cut_right(&in, 32), IC_CHEVRON_DOWN, arena_printf(&ui->frame, "%s|Enter", tr("Next")), BTN_QUIET | (c->hits ? 0 : BTN_DISABLED))) find_step(c, 1);
    if (ui_icon_button(ui, ID("find previous"), cut_right(&in, 32), IC_CHEVRON_UP, arena_printf(&ui->frame, "%s|Shift Enter", tr("Previous")), BTN_QUIET | (c->hits ? 0 : BTN_DISABLED))) find_step(c, -1);
    Id field = ID("find field");
    bool back = ui_has_focus(ui, field) && ui_key(ui, KEY_ENTER, MOD_SHIFT);
    if (c->needle.n) {
        Rect count = cut_right(&in, 84);
        const char *say = c->hits ? arena_printf(&ui->frame, tr("%d of %d"), c->hit + 1, c->hits) : c->find_waits ? NULL : tr("Not found");
        if (say) ui_text(ui, count, T_SMALL, t->text2, 1, say), ui_access(ui, ID("find count"), count, "status", say, NULL);
        cut_right(&in, 4);
    }
    int f = ui_field(ui, field, in, &c->needle, (FieldOpt){.placeholder = tr("Find in this conversation"), .icon = IC_SEARCH, .borderless = true, .select_all_on_focus = true});
    if (f & FIELD_CHANGED) c->hit = 0;
    if (f & FIELD_ENTER) find_step(c, 1);
    if (back) find_step(c, -1);
    if (f & FIELD_ESC || !c->finding) { c->finding = false; reader_focus(); }
}

// Brings the chosen hit into view, unfolding its letter
static void find_show(UI *ui, Conv *c, Id scroll, const float *tops, float view_h) {
    if (!c->finding || !c->find_fresh) return;
    int k = c->hit;
    for (int i = 0; i < c->letters.n; i++) {
        Letter *l = c->letters.v[i];
        if (k >= l->hits) { k -= l->hits; continue; }
        if (!l->open) { l->open = true; ui_repaint(ui); return; } // laid out in the next frame
        Rect where = {.h = 24};
        if (l->doc ? doc_find_goto(l->doc, k, &where) : l->words && plain_find(ui, l->words, c->needle.p, k, l->words_w, &where.y) > k) {
            float y = tops[i] + l->size.body_y + where.y;
            c->hit_letter = l->serial;
            c->hit_there = k;
            float *offset = ui_scroll_offset(ui, scroll);
            if (y < *offset + 72 || y + where.h > *offset + view_h - 40) ui_scroll_to(ui, scroll, y - view_h * 0.35f, view_h * 0.7f);
            c->moved = true;
        } else if (l->doc && doc_waits(l->doc)) return; // when there is news
        c->find_fresh = false;
        return;
    }
    c->find_fresh = false;
}

// ── Toolbar ─────────────────────────────────────────────────────
static bool tool(UI *ui, Rect r, Cmd c, Icon icon, int flags) {
    if (!ui_icon_button(ui, ID("tool %d", c), r, icon ? icon : cmd_info(c)->icon, cmd_tip(c), BTN_QUIET | flags | (cmd_enabled(c) ? 0 : BTN_DISABLED))) return false;
    anchor.cmd = c; anchor.r = r; anchor.frame = frame_no;
    cmd_run(c);
    return true;
}

static void more_menu(UI *ui, Conv *c, Id owner, const Cmd *hidden, int hidden_n) {
    MenuItem m[40];
    int n = 0;
    Letter *l = conv_current(c);
    enum { X_COLOURS = CMD_COUNT + 1, X_UNFOLD, X_TRANSLATE, X_SUMMARY };
    static const Cmd groups[] = {CMD_REPLY_ALL, CMD_FORWARD, CMD_FORWARD_FILE, CMD_REDIRECT, CMD_NONE, CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_MUTE, CMD_COPY, CMD_NONE,
                                 CMD_BLOCK, CMD_RULE_FROM, CMD_LETTER_EVENT, CMD_UNSUBSCRIBE, CMD_NONE, CMD_FIND, CMD_PRINT, CMD_SAVE_EML, CMD_SOURCE, CMD_NEW_WINDOW};
    for (int i = 0; i < hidden_n; i++) ITEM(cmd_label(hidden[i]), .shortcut = cmd_key(hidden[i]), .icon = cmd_info(hidden[i])->icon, .id = hidden[i], .disabled = !cmd_enabled(hidden[i]));
    if (hidden_n) ITEM(0);
    for (int i = 0; i < COUNT(groups); i++) {
        Cmd k = groups[i];
        bool twice = false;
        for (int j = 0; j < hidden_n; j++) twice |= hidden[j] == k;
        if (twice || (k && !cmd_enabled(k))) continue;
        if (!k) { if (n && m[n - 1].label) ITEM(0); }
        else ITEM(cmd_label(k), .shortcut = cmd_key(k), .icon = cmd_info(k)->icon, .id = k);
    }
    ITEM(0);
    if (ui->w < 480 && !app_lent()) ITEM(cmd_label(CMD_BESIDE), .shortcut = cmd_key(CMD_BESIDE), .icon = IC_CALENDAR, .id = CMD_BESIDE); // no room for its button
    if (c->letters.n > 1) ITEM(tr("Unfold all letters"), .icon = IC_EXPAND, .id = X_UNFOLD);
    if (l && ui->t->dark && letter_mail(l) && letter_mail(l)->html) ITEM(tr("Original colours"), .icon = IC_PALETTE, .id = X_COLOURS, .checked = l->original);
    if (*cfg.translate_cmd) ITEM(tr("Translate"), .icon = IC_TRANSLATE, .id = X_TRANSLATE);
    if (*cfg.summarize_cmd) ITEM(tr("Summarise"), .icon = IC_SPARK, .id = X_SUMMARY);
    if (!m[n - 1].label) n--;
    const char *why = NULL;
    for (int i = 0; i < hidden_n && !why; i++) why = cmd_enabled(hidden[i]) ? NULL : cmd_why(hidden[i]);
    if (why) { ITEM(0); ITEM(why); }
    int id = ui_menu(ui, owner, m, n, false);
    if (!id) return;
    if (id == X_UNFOLD) { for (int i = 0; i < c->letters.n; i++) c->letters.v[i]->open = true; }
    else if (id == X_COLOURS && l) l->original = !l->original;
    else if (id == X_TRANSLATE && l) letter_ask(l, false);
    else if (id == X_SUMMARY && l) letter_ask(l, true);
    else if (id < CMD_COUNT) cmd_run((Cmd)id);
}

static void toolbar(UI *ui, Conv *c, Rect r, float subject_shown) {
    float lead = shell_lead(), x = r.x + (lead > 0 ? lead + 4 : r.w < 560 ? 8 : 20), y = r.y + (BAR_H - 32) / 2, right = r.x + r.w - MAX(shell_tail(), r.w < 560 ? 8 : 20);
    // Where letters lie that were put away the first one is the way back, in words where there is room
    const Cmd first = cmd_putting_away();
    bool back = first == CMD_TO_INBOX;
    float bw = back ? ui_button_width(ui, cmd_info(first)->icon, cmd_label(first), BTN_QUIET) : 32;
    if (right - x < bw + 3 * 36 + 80) bw = 32;
    const Cmd left[] = {first, CMD_TRASH, CMD_SPAM, CMD_NONE, CMD_SNOOZE, CMD_MOVE, CMD_LABEL};
    const Cmd by_need[] = {first, CMD_TRASH, CMD_SNOOZE, CMD_MOVE, CMD_LABEL, CMD_SPAM}; // kept longest first
    int fit = CLAMP((int)((right - x - 80 - (bw - 32)) / 36), 1, COUNT(by_need) - back);
    Cmd hidden[COUNT(by_need)];
    int hidden_n = 0;
    for (int i = fit; i < COUNT(by_need); i++) hidden[hidden_n++] = by_need[i];

    Id more = ID("reader more");
    Rect m = rect(right - 32, y, 32, 32);
    if (ui_icon_button(ui, ID("tool more"), m, IC_MORE, tr("More"), BTN_QUIET | (ui_menu_is_open(ui, more) ? BTN_ON : 0))) ui_menu_open_rect(ui, more, m);
    more_menu(ui, c, more, hidden, hidden_n);
    if (app.thread != c->thread) return;
    const char *reply = reader_has_selection() ? tr("Reply to the selection") : tr("Reply");
    float rw = ui_button_width(ui, IC_REPLY, reply, BTN_QUIET), others = 40 + (bw - 32) + 36 * (float)(COUNT(by_need) - back) + 12 + 24;
    if (right - x <= others + rw) rw = ui_button_width(ui, IC_REPLY, reply = tr("Reply"), BTN_QUIET);
    bool worded = right - x > others + rw, gone = false;
    if (!worded) { rw = 32; gone = tool(ui, rect(right - 68, y, 32, 32), CMD_REPLY, IC_NONE, 0); }
    else {
        Rect b = rect(right - 36 - rw, y, rw, 32);
        gone = ui_button(ui, ID("tool reply"), b, IC_REPLY, reply, BTN_QUIET | (cmd_enabled(CMD_REPLY) ? 0 : BTN_DISABLED));
        ui_tooltip(ui, ID("tool reply"), b, cmd_tip(CMD_REPLY));
        if (gone && !reader_command(CMD_REPLY)) cmd_run(CMD_REPLY);
    }
    for (int i = 0; i < COUNT(left) && !gone; i++) {
        bool out = false;
        for (int k = 0; k < hidden_n; k++) out |= hidden[k] == left[i];
        if (out) continue;
        if (!left[i]) { x += 12; continue; }
        if (left[i] == first && bw > 32) {
            Rect b = rect(x, y, bw, 32);
            gone = ui_button(ui, ID("tool back"), b, cmd_info(first)->icon, cmd_label(first), BTN_QUIET);
            ui_tooltip(ui, ID("tool back"), b, cmd_tip(first));
            if (gone) cmd_run(first);
            x += bw + 4;
            continue;
        }
        gone = tool(ui, rect(x, y, 32, 32), left[i], IC_NONE, 0);
        x += 36;
    }
    // Once the subject has scrolled away it stands here
    float room = right - 48 - rw - x - 16;
    if (subject_shown > 0 && room > 140 && c->letters.n) {
        char s[600];
        subject_text(email_get(c->letters.v[0]->email), s, sizeof s);
        ui_text(ui, rect(x + 16, r.y, room, BAR_H), T_BODY_MED, with_alpha(ui->t->text, subject_shown), -1, s);
    }
    if (subject_shown > 0) dl_rect(ui->d, rect(r.x, r.y + BAR_H - 1, r.w, 1), with_alpha(ui->t->line, subject_shown), 0);
}

// ── The answer at the end ───────────────────────────────────────
static void answer_text(const Conv *c, Buf *out) {
    out->n = 0;
    const Composer *q = compose_under_of(c->thread);
    if (q) editor_text(q->ed, out);
    while (out->n && out->p[out->n - 1] == '\n') out->n--;
    buf_str(out, "");
}

// Whom an answer to this letter goes to. Asked in every frame, and a letter may have gone to hundreds
typedef struct { Addrs one; int all; } Goes; // one: with Reply; all: how many get it with Reply to all
static const Goes *goes_of(const Email *e) {
    static Goes g;
    static u64 key;
    const Account *a = account_get(e->account);
    const u64 now = hash_bytes(&(i64[]){e->id, e->to.n, e->cc.n, e->reply_to.n, a ? a->identities.n : 0, e->boxes.n ? e->boxes.v[0] : 0, e->from.n ? (i64)hash_str(e->from.v[0].email) : 0}, 7 * sizeof(i64), 5) | 1;
    if (now == key) return &g;
    key = now;
    addrs_free(&g.one);
    Addrs to = {0}, cc = {0};
    draft_answers(e->id, false, &g.one, &cc);
    draft_answers(e->id, true, &to, &cc);
    g.all = to.n + cc.n;
    addrs_free(&to), addrs_free(&cc);
    return &g;
}
static void answer_close(Conv *c) {
    c->answering = c->kept = c->everyone = false;
    buf_free(&c->answer);
}

// Once a frame: the letter may have been written on in another window, or have become a sheet, been sent, thrown away
static void answer_sync(Conv *c) {
    Composer *q = compose_under_of(c->thread);
    if (!q) { if (c->kept) answer_close(c); return; }
    compose_under_watch(q);
    if (c->kept && c->kept_version == editor_version(q->ed)) return;
    if (!c->kept) {
        const Letter *l = conv_letter(c, q->d.reply_to_email);
        c->answer_to = l ? l->serial : 0;
        const Email *e = email_get(q->d.reply_to_email);
        c->everyone = q->d.to.n + q->d.cc.n > (e ? goes_of(e)->one.n : 1);
    }
    c->answering = c->kept = true;
    c->kept_version = editor_version(q->ed);
    answer_text(c, &c->answer);
}

static bool has_words(const Buf *b) {
    for (size_t i = 0; i < b->n; i++) if ((u8)b->p[i] > ' ') return true;
    return false;
}

// Typing begins at once, also while the words of the letter are still on their way. The reply is kept meanwhile as it is; the
// quotation comes when they are here, and whatever takes it away from here (Send, a sheet, files) waits for that
typedef enum { THEN_STAY, THEN_SEND, THEN_SHOW, THEN_ATTACH } Then;
typedef struct { int num, email; bool asking; Then then; u32 pressed; } Unquoted; // pressed: as in Composer, when then was asked for
static Vec(Unquoted) unquoted;
static Unquoted *unquoted_of(const Composer *q) {
    for (int i = unquoted.n - 1; i >= 0; i--) if (!compose_by_num(unquoted.v[i].num)) vec_del(&unquoted, i);
    for (int i = 0; q && i < unquoted.n; i++) if (unquoted.v[i].num == q->num) return &unquoted.v[i];
    return NULL;
}
static void quoted(const Composer *q) { Unquoted *u = unquoted_of(q); if (u) vec_del(&unquoted, u - unquoted.v); }

static void answer_go(Composer *q, Then then, u32 pressed) { // pressed: when it was asked for. It may be some seconds ago
    if (then == THEN_STAY) return;
    if (then == THEN_SEND) {
        send_try(q, 0);
        q->pressed = pressed;
        if (q->sent_at > 0 || q->sealing) return; // sealing: it goes when that is done, or comes to a sheet by itself and says why not
    }
    if (pressed != window_presses()) { // meanwhile he does something else. The words lie in the field under the letter, and Send there asks again
        if (then == THEN_SEND) compose_speaks(q);
        return;
    }
    if (q->under) compose_show(q); // or it asks something first
    if (then == THEN_ATTACH) files_pick(q, false);
}
static void send_unquoted(void *user) {
    Composer *q = compose_by_num((int)(intptr_t)user);
    if (!q) return;
    quoted(q);
    q->quote_gone = q->touched = q->dirty = true;
    answer_go(q, THEN_SEND, window_presses());
}
static void quote_put(Composer *q, int email) {
    if (q->quote || q->quote_gone) return;
    Draft d = {0};
    draft_reply(email, false, NULL, &d);
    char *body, *sig, *quote;
    letter_split(d.html, &body, &sig, &quote);
    free(q->quote_raw);
    q->quote_raw = quote;
    free(body);
    free(sig);
    for (int i = 0; i < d.files.n; i++) vec_push(&q->d.files, d.files.v[i]); // the pictures in it
    d.files.n = 0;
    draft_free(&d);
    files_from_elsewhere(q);
    if (reader_sealed(email) && !q->d.encrypt) encrypt_set(q, true);
    q->touched = q->dirty = true;
    compose_save(q);
}
static void quote_here(int email, bool ok, void *user) {
    Composer *q = compose_by_num((int)(intptr_t)user);
    Unquoted *u = unquoted_of(q);
    if (!u) return;
    Then then = u->then;
    const u32 pressed = u->pressed;
    u->asking = false;
    u->then = THEN_STAY;
    if (ok) {
        quoted(q);
        quote_put(q, email);
        answer_go(q, then, pressed);
    } else if (then == THEN_SEND) ui_toast_for(app.ui, tr("Not sent: the letter you are answering could not be loaded. Your words are kept."), tr("Send without quoting"), 12, send_unquoted, user);
    else if (then != THEN_STAY) {
        shell_error(tr("The letter could not be loaded, so it is not quoted."));
        answer_go(q, then, pressed);
    }
    views_repaint();
}
static void quote_want(Composer *q, Then then) { // what is here already comes before this returns
    Unquoted *u = unquoted_of(q);
    if (!u) return;
    if (then != THEN_STAY) u->then = then, u->pressed = window_presses();
    if (u->asking) return;
    u->asking = true;
    mail_when_here(u->email, quote_here, (void *)(intptr_t)q->num);
}
static void answer_then(Composer *q, Then then) { if (unquoted_of(q)) quote_want(q, then); else answer_go(q, then, window_presses()); }

static Composer *answer_begin(Conv *c, const Letter *l) {
    const Email *e = email_get(l->email);
    bool here = e && e->body == BODY_READY;
    Draft d = {0};
    draft_reply(l->email, c->everyone, here ? NULL : "", &d);
    d.encrypt = reader_sealed(l->email); // then it is kept on this computer only
    Composer *q = compose_under(&d, c->thread);
    if (!here) { vec_push(&unquoted, ((Unquoted){.num = q->num, .email = l->email})); quote_want(q, THEN_STAY); }
    return q;
}

// Every change goes to the composer, which keeps it as it keeps the letters on its sheets. An empty one goes away there
static void answer_keep(Conv *c, const Letter *l) {
    Composer *q = compose_under_of(c->thread);
    if (!q) {
        if (!has_words(&c->answer)) return;
        q = answer_begin(c, l);
    } else if (!q->d.encrypt && reader_sealed(l->email)) encrypt_set(q, true); // it was opened only now
    c->kept = compose_under_write(q, c->answer.n ? c->answer.p : "");
    c->kept_version = c->kept ? editor_version(q->ed) : 0;
}

static void answer_everyone(Conv *c, const Letter *l, bool on) {
    c->everyone = on;
    Composer *q = compose_under_of(c->thread);
    if (!q) return;
    Draft d = {0};
    draft_reply(l->email, on, "", &d);
    Addrs to = q->d.to, cc = q->d.cc;
    q->d.to = d.to, q->d.cc = d.cc;
    d.to = to, d.cc = cc;
    draft_free(&d);
    answer_keep(c, l);
}

// As a letter on a sheet of its own, with what was typed so far
static Composer *answer_whole(Conv *c, const Letter *l, Then then) {
    Composer *q = compose_under_of(c->thread);
    if (!q) q = answer_begin(c, l);
    answer_then(q, then);
    if (!q->under) answer_close(c);
    return q;
}

static void answer_send(Conv *c, const Letter *l) {
    if (!has_words(&c->answer)) return;
    answer_keep(c, l);
    Composer *q = compose_under_of(c->thread);
    answer_then(q, THEN_SEND);
    if (compose_under_of(c->thread)) return; // it waits
    answer_close(c);
    reader_focus();
}

static float answer_text_height(UI *ui, const Conv *c, float w) {
    return CLAMP(dl_paragraph(NULL, ui_type(ui, T_READ), rect(0, 0, w - 24, 0), 21, 0, 0, c->answer.n ? c->answer.p : "x", -1) + 21, 72, 320);
}

// That something which came encrypted is answered in the clear: above the words, as in the composer
static float answer_note(UI *ui, const Conv *c, Rect r, bool draw) { // how high it is with the space below it
    const Composer *q = compose_under_of(c->thread);
    const char *say = q ? compose_secret_note(q) : NULL;
    if (!say) return 0;
    float h = dl_paragraph(draw ? ui->d : NULL, ui_type(ui, T_SMALL), rect(r.x + 24, r.y, r.w - 24, 0), 18, 0, ui->t->text, say, -1);
    if (draw) {
        dl_icon(ui->d, IC_WARNING, r.x, r.y + 1, 16, ui->t->warn);
        ui_access(ui, ID("answer note"), rect(r.x, r.y, r.w, h), "status", say, NULL);
    }
    return h + 8;
}
static float answer_height(UI *ui, const Conv *c, float w) {
    if (!conv_answered(c)) return 0;
    if (!c->answering) return w < 480 ? 88 : 44;
    float in = w - 2 * letter_pad(w);
    return 16 + 28 + 8 + answer_note(ui, c, rect(0, 0, in, 0), false) + answer_text_height(ui, c, in) + 12 + 32 + 20;
}

static void answer_view(UI *ui, Conv *c, Rect r) {
    const Theme *t = ui->t;
    Letter *l = c->answering ? letter_find(c->answer_to) : NULL;
    if (!l) l = conv_answered(c);
    const Email *e = l ? email_get(l->email) : NULL;
    if (!e) return;
    // What stands here is whom it goes to, and nobody else (651): of what is being written the lines of that letter, else what Reply would put there
    const Composer *begun = c->answering ? compose_under_of(c->thread) : NULL;
    const bool gone = begun && begun->d.reply_to_email != l->email; // the letter it answers is not here any more, and this is another one
    const Goes *goes = goes_of(e);
    const Addrs none = {0};
    char words[400];
    if (gone) c->everyone = false;
    const char *who = begun && !c->everyone ? answer_words(e, &begun->d.to, &begun->d.cc, &begun->d.bcc, words) : answer_words(e, &goes->one, &none, &none, words);
    const int others = gone ? 0 : goes->all - goes->one.n; // there is a choice
    if (!c->answering) {
        bool narrow = r.w < 480; // then the other answers stand on a line of their own
        Rect line = narrow ? cut_top(&r, 44) : r;
        float fw = ui_button_width(ui, IC_FORWARD, tr("Forward"), BTN_QUIET), aw = others > 0 ? ui_button_width(ui, IC_REPLY_ALL, tr("Reply to all"), BTN_QUIET) + 4 : 0;
        float bx = narrow ? r.x + letter_pad(r.w) - 12 : r.x + r.w - fw - aw, by = narrow ? r.y + 8 : r.y + 6;
        if (!narrow) line.w -= fw + aw + 12;
        if (others > 0 && ui_button(ui, ID("all"), rect(bx, by, aw - 4, 32), IC_REPLY_ALL, tr("Reply to all"), BTN_QUIET)) reader_answer(l->email, true, false, false, NULL);
        if (ui_button(ui, ID("forward"), rect(bx + aw, by, fw, 32), IC_FORWARD, tr("Forward"), BTN_QUIET)) reader_answer(l->email, false, true, false, NULL);
        Id id = ID("answer");
        Hit h = ui_hit(ui, id, line);
        dl_rect(ui->d, line, h.hover ? t->sheet : mix(t->ink, t->sheet, t->dark ? 0.55f : 0.6f), 10);
        if (!t->dark) dl_border(ui->d, line, t->line, 10, 1);
        float in = letter_pad(r.w);
        dl_icon(ui->d, IC_REPLY, line.x + in, line.y + 14, 16, t->text2);
        ui_textf(ui, rect(line.x + in + 28, line.y, line.w - in - 44, 44), T_READ, t->text2, -1, tr("Reply to %s"), name_fit(ui, ui_type(ui, T_READ), who, line.w - in - 44 - 100));
        if (h.hover) ui_cursor(ui, CUR_TEXT);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, line, 10);
        ui_access(ui, id, line, "button", arena_printf(&ui->frame, tr("Reply to %s"), who), NULL);
        if (h.clicked && reader_sealed(l->email)) reader_answer(l->email, false, false, false, NULL);
        else if (h.clicked) { c->answering = c->moved = true; c->answer_to = l->serial; c->answer_show = 2; ui_focus(ui, ID("answer text")); ui_repaint(ui); }
        return;
    }
    dl_rect(ui->d, r, t->sheet, 10);
    if (!t->dark) dl_border(ui->d, r, t->line, 10, 1);
    const bool bare = !compose_lies_here(ui);
    if (bare && ui_drag_over(ui, r, "text/uri-list")) ui_frame(ui, r, 10, 2);
    size_t dropped_n;
    const char *dropped = bare ? ui_drop(ui, r, "text/uri-list", &dropped_n) : NULL;
    if (dropped) { // files make a whole letter of it
        char **paths;
        int k = uri_list_paths(dropped, dropped_n, &paths);
        Composer *whole = answer_whole(c, l, THEN_SHOW);
        for (int i = 0; i < k; i++) { file_add_path(whole, paths[i], true); free(paths[i]); }
        free(paths);
        return;
    }
    r = inset(r, letter_pad(r.w), 16);
    Rect top = cut_top(&r, 28);
    if (others > 0) {
        const char *items[] = {who, tr("Everyone")};
        int sel = c->everyone;
        float w = MIN(top.w - 44, 2 * MAX(text_width_l(ui->d, ui_type(ui, T_BODY_MED), who, -1), text_width_l(ui->d, ui_type(ui, T_BODY_MED), items[1], -1)) + 56);
        if (ui_segmented(ui, ID("answer to"), rect(top.x, top.y, w, 28), items, 2, &sel)) answer_everyone(c, l, sel);
        ui_access(ui, ID("answer to"), rect(top.x, top.y, w, 28), "tablist", tr("Whom to answer"), items[sel]);
    } else ui_textf(ui, rect(top.x, top.y, top.w - 40, 28), T_BODY_MED, t->text2, -1, tr("Reply to %s"), name_fit(ui, ui_type(ui, T_BODY_MED), who, top.w - 140));
    if (ui_icon_button(ui, ID("answer close"), rect(top.x + top.w - 24, top.y - 2, 32, 32), IC_CLOSE, c->answer.n ? tr("Throw this reply away") : tr("Close"), BTN_QUIET)) {
        Composer *q = compose_under_of(c->thread);
        if (q) compose_drop(q); // with a way back
        answer_close(c);
        return;
    }
    cut_top(&r, 8);
    cut_top(&r, answer_note(ui, c, r, true));
    float h = answer_text_height(ui, c, r.w);
    Rect box = cut_top(&r, h);
    Id field = ID("answer text");
    const Composer *under = compose_under_of(c->thread);
    not_held(ui);
    bool seals = under && (under->sealing || under->wait_files), send = !seals && ui_has_focus(ui, field) && ui_key(ui, KEY_ENTER, MOD_CTRL); // or it is looked at whether the original was encrypted: Send pressed once more would take it back, and nothing here would say so (923)
    if (seals) dl_paragraph(ui->d, ui_type(ui, T_READ), box, 21, 0, t->text2, c->answer.p, -1); // it goes as it stands
    int f = seals ? 0 : ui_field(ui, field, box, &c->answer, (FieldOpt){.placeholder = tr("Write your reply"), .multiline = true, .borderless = true, .type = T_READ});
    if (f & FIELD_CHANGED) { answer_keep(c, l); c->moved = true; c->answer_show = 2; ui_repaint(ui); }
    if (f & FIELD_ESC && !c->answer.n) { answer_close(c); reader_focus(); return; }
    cut_top(&r, 12);
    const Unquoted *u = unquoted_of(compose_under_of(c->thread));
    bool waits = seals || (u && u->asking && u->then != THEN_STAY);
    float w = ui_button_width(ui, IC_SEND, tr("Send"), BTN_PRIMARY);
    Rect foot = cut_top(&r, 32), sr = cut_left(&foot, w);
    send |= ui_button(ui, ID("answer send"), sr, IC_SEND, tr("Send"), BTN_PRIMARY | (c->answer.n && !waits ? 0 : BTN_DISABLED));
    ui_tooltip(ui, ID("answer send"), sr, arena_printf(&ui->frame, "%s|Ctrl Enter", tr("Send")));
    cut_left(&foot, 8);
    // A file makes a whole letter of it
    if (ui_icon_button(ui, ID("answer attach"), cut_left(&foot, 32), IC_ATTACH, tr("Attach files"), BTN_QUIET)) {
        answer_whole(c, l, THEN_ATTACH);
        return;
    }
    cut_left(&foot, 4);
    w = ui_button_width(ui, IC_EXPAND, tr("Open in full"), BTN_QUIET);
    if (w <= foot.w && ui_button(ui, ID("answer grow"), cut_left(&foot, w), IC_EXPAND, tr("Open in full"), BTN_QUIET)) {
        answer_whole(c, l, THEN_SHOW);
        return;
    }
    if (waits) { // for the words of the letter that is answered
        ui_spinner(ui, foot.x + 20, foot.y + 16, 7, t->text2);
        const char *what = seals && under->sealing ? tr("Encrypting") : tr("Loading the letter");
        ui_text(ui, rect(foot.x + 36, foot.y, foot.w - 36, 32), T_SMALL, t->text2, -1, what);
        ui_access(ui, ID("answer waits"), foot, "status", what, NULL);
    } else if (under && under->d.encrypt) {
        const char *what = tr("Encrypted");
        float tw = text_width_l(ui->d, ui_type(ui, T_SMALL), what, -1) + 1;
        if (tw + 32 < foot.w) {
            Rect at = cut_right(&foot, tw);
            ui_text(ui, at, T_SMALL, t->text2, -1, what);
            dl_icon(ui->d, IC_LOCK, at.x - 20, at.y + 9, 14, t->text2);
            ui_access(ui, ID("answer sealed"), at, "status", what, NULL);
        }
    }
    if (send && !waits) answer_send(c, l);
}

// ── Keys ────────────────────────────────────────────────────────
static void go_letter(UI *ui, Conv *c, int dir, bool on) {
    int n = c->letters.n;
    if (!n) return;
    int step = cfg.newest_first ? -dir : dir, k = c->current;
    if (k < 0) {
        const Letter *l = conv_main(c);
        for (int i = 0; i < n; i++) if (c->letters.v[i] == l) k = i;
        if (n == 1 && on) { cmd_run(dir > 0 ? CMD_NEXT : CMD_PREV); return; }
    }
    k += step;
    if (k < 0 || k >= n) {
        if (on) cmd_run(dir > 0 ? CMD_NEXT : CMD_PREV);
        return;
    }
    c->current = k;
    c->marked = c->moved = true;
    c->letters.v[k]->open = true;
    c->all_folded_shown = true;
    c->since = 0; // scroll there once it is laid out
    ui_repaint(ui);
}

static bool keys_ran;

static void keys(UI *ui, Conv *c) {
    Id scroll = c->scroll;
    float view_h = c->view_h, content = c->page_h;
    if (!scroll || beside_has_keys()) return; // not drawn yet
    float *offset = ui_scroll_offset(ui, scroll);
    Letter *sel = selected_letter(c);
    if (!ui_typing(ui)) {
        bool here = ui_has_focus(ui, BODY_ID);
        if (sel && ui_shortcut(ui, "ctrl+c")) reader_copy(sel);
        if (here && ui_shortcut(ui, "ctrl+a")) {
            Letter *l = conv_current(c);
            if (l) { reader_select_only(l); letter_mark(l, true); }
        }
        if (c->letters.n > 1 && ui_shortcut(ui, "n")) go_letter(ui, c, 1, false);
        if (here) {
            if (ui_shortcut(ui, "p")) go_letter(ui, c, -1, false);
            if (ui_shortcut(ui, "j")) go_letter(ui, c, 1, true);
            if (ui_shortcut(ui, "k")) go_letter(ui, c, -1, true);
            if (sel && ui_key(ui, KEY_ESC, 0)) letter_mark(sel, false);
            else if (c->marked && ui_key(ui, KEY_ESC, 0)) c->marked = false;
        }
        float page = view_h - 56, to = *offset;
        bool more = *offset + view_h < content - 2;
        if (ui_key(ui, KEY_SPACE, 0)) { if (more) to += page; else cmd_run(CMD_NEXT); }
        if (ui_key(ui, KEY_SPACE, MOD_SHIFT)) { if (*offset > 1) to -= page; else cmd_run(CMD_PREV); }
        if (here || shell_single()) {
            if (ui_key(ui, KEY_PGDN, 0)) to += page;
            if (ui_key(ui, KEY_PGUP, 0)) to -= page;
            if (ui_key(ui, KEY_DOWN, 0)) to += 64;
            if (ui_key(ui, KEY_UP, 0)) to -= 64;
            if (ui_key(ui, KEY_HOME, 0)) to = 0;
            if (ui_key(ui, KEY_END, 0)) to = content;
        }
        if (to != *offset) { ui_scroll_to(ui, scroll, CLAMP(to, 0, MAX(0, content - view_h)), view_h); c->moved = true; }
    }
    if (c->finding && ui_key(ui, KEY_ESC, 0)) c->finding = false;
}

// Called before the general shortcuts: while the letter has the focus, j, k and p
// move inside of the conversation, and space turns its pages
void reader_keys(void);
void reader_keys(void) {
    UI *ui = app.ui;
    if (!cur || cur->ui != ui || cur->thread != app.thread || app.selected.n > 1 || app.view != VIEW_MAIL || app.palette_open) return;
    keys_ran = true;
    keys(ui, cur);
}

// ── Laying the letters out ──────────────────────────────────────
typedef enum { ROW_FOLDED, ROW_MORE, ROW_OPEN } RowKind;
typedef struct { RowKind kind; Letter *l; int hidden; bool first, last; float y, h; } Row;

static int arrange(UI *ui, Conv *c, Row *out, float w, float *y, bool single) {
    int n = c->letters.n, rows = 0;
    for (int i = 0; i < n;) {
        Letter *l = c->letters.v[cfg.newest_first ? n - 1 - i : i];
        if (rows) *y += GAP;
        if (l->open) {
            float h = letter_measure(ui, l, w, single);
            out[rows++] = (Row){ROW_OPEN, l, 0, true, true, *y, h};
            *y += h;
            i++;
            continue;
        }
        int run = 0;
        while (i + run < n && !c->letters.v[cfg.newest_first ? n - 1 - i - run : i + run]->open) run++;
        for (int k = 0; k < run; k++) {
            bool cut = run > 4 && !c->all_folded_shown;
            if (cut && k == 1) {
                out[rows++] = (Row){ROW_MORE, NULL, run - 2, false, false, *y, 36};
                *y += 36;
                k = run - 2;
                continue;
            }
            Letter *f = c->letters.v[cfg.newest_first ? n - 1 - i - k : i + k];
            out[rows++] = (Row){ROW_FOLDED, f, 0, k == 0, k == run - 1, *y, FOLD_H};
            *y += FOLD_H;
        }
        i += run;
    }
    return rows;
}

static void more_row(UI *ui, Conv *c, Rect r, int hidden) {
    const Theme *t = ui->t;
    Id id = ID("unfold run");
    Hit h = ui_hit(ui, id, r);
    dl_rect(ui->d, r, mix(t->ink, t->sheet, t->dark ? 0.55f : 0.6f), 0);
    if (h.hover) { dl_rect(ui->d, r, t->hover, 0); ui_cursor(ui, CUR_POINTER); }
    float pad = letter_pad(r.w);
    const char *s = arena_printf(&ui->frame, tr("%d older letters"), hidden);
    // The edges of the letters below one another
    for (int i = 0; i < 3; i++) dl_rect(ui->d, rect(r.x + pad, r.y + 12 + (float)i * 4, 16, 1), t->text3, 0);
    ui_text(ui, rect(r.x + pad + 28, r.y, r.w - 2 * pad - 28, r.h), T_BODY, h.hover ? t->text : t->text2, -1, s);
    dl_rect(ui->d, rect(r.x + pad, r.y + r.h - 1, r.w - 2 * pad, 1), t->line, 0);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, 2, 2), 8);
    ui_access(ui, id, r, "button", s, NULL);
    if (h.clicked) { c->all_folded_shown = true; c->moved = true; reader_focus(); }
}

// ── Swiping to the next conversation ────────────────────────────
#define TURN_S 0.16
static struct {
    float x;
    bool active;
    int go;          // let go of in this frame, far enough: 1 to the next, -1 back
    // Then the old page goes on out, as a picture, and the new one follows it in
    UI *ui;
    Image *old;
    int to, dir;
    float from;
    double since;
} swipe;

static void turn_drop(void) { image_free(swipe.old); swipe.old = NULL; }

static float swiping(UI *ui, Rect r) {
    bool end = false;
    float dx = ui_pan_x(ui, ID("reader swipe"), r, &end);
    if (dx != 0) { swipe.active = true; swipe.x += dx; }
    float x = ui_anim(ui, ID("reader swipe x"), swipe.active ? swipe.x : 0, swipe.active ? 0 : 0.18f);
    swipe.go = 0;
    if (end && swipe.active) {
        if (fabsf(swipe.x) > 96) swipe.go = swipe.x > 0 ? 1 : -1;
        swipe.active = false;
        swipe.x = 0;
        ui_repaint(ui);
    }
    return -CLAMP(x, -140, 140) * 0.7f; // the paper lags behind the finger
}

// Where the page stands while it comes in; draws the one that goes out before it
static float turning(UI *ui, Rect r) {
    if (!swipe.old || swipe.ui != ui) return 0;
    if (app.thread != swipe.to) { turn_drop(); return 0; }
    if (!swipe.since) swipe.since = ui->now - MIN(ui->dt, 0.016); // laying out the new one took its time already
    float p = (float)((ui->now - swipe.since) / TURN_S);
    if (p >= 1) { turn_drop(); return 0; }
    float way = r.w * (float)swipe.dir, at = roundf((way + swipe.from) * (1 - ui_ease(MAX(p, 0))));
    ui_push_clip(ui, r, 0);
    dl_image(ui->d, swipe.old, 0, rect(r.x + at - way, r.y, r.w, r.h), 0, 1);
    ui_pop_clip(ui);
    ui_repaint(ui);
    return at;
}

// From here on the page is drawn into a picture of its own, until turn_end
static DrawList *turn_begin(UI *ui, Rect r) {
    DrawList *screen = ui->d;
    ui->d = dl_new();
    dl_begin(ui->d, r.w, r.h, dl_scale(screen));
    dl_rect(ui->d, rect(0, 0, r.w, r.h), ui->t->ink, 0);
    dl_push_offset(ui->d, -r.x, -r.y);
    return screen;
}
static void turn_end(UI *ui, DrawList *screen, Rect r, float slide) {
    float scale = dl_scale(screen);
    int w = MAX(1, (int)lroundf(r.w * scale)), h = MAX(1, (int)lroundf(r.h * scale));
    dl_pop_offset(ui->d);
    turn_drop();
    swipe.old = image_new(w, h);
    swipe.old->opaque = true;
    Target *t = target_new();
    IRect damage[4];
    dl_render(ui->d, t, swipe.old->px, w, h, w, damage, COUNT(damage));
    target_free(t);
    dl_free(ui->d);
    ui->d = screen;
    dl_image(ui->d, swipe.old, 0, rect(r.x + slide, r.y, r.w, r.h), 0, 1);
    swipe.ui = ui; swipe.dir = swipe.go; swipe.from = slide;
}

static void swipe_hint(UI *ui, Rect r) {
    if (!swipe.active || fabsf(swipe.x) < 12) return;
    const Theme *t = ui->t;
    float k = MIN(1, fabsf(swipe.x) / 96), x = swipe.x > 0 ? r.x + r.w - 36 : r.x + 36, y = r.y + r.h / 2;
    bool ready = k >= 1;
    dl_circle(ui->d, x, y, 14 + 6 * k, ready ? t->accent : t->raised);
    dl_icon(ui->d, swipe.x > 0 ? IC_ARROW_RIGHT : IC_ARROW_LEFT, x - 10, y - 10, 20, ready ? t->on_accent : with_alpha(t->text, k));
}

// ── Nothing open, or many chosen ────────────────────────────────
// A blank envelope: the place for the stamp and three lines for the address
static void nothing_open(UI *ui, Rect r) {
    const Theme *t = ui->t;
    float w = MIN(272, r.w - 64), h = roundf(w * 0.62f), x = roundf(r.x + (r.w - w) / 2), y = roundf(r.y + (r.h - h) / 2 - 48);
    if (r.h < 320 || w < 160) return;
    Color c = with_alpha(t->text, t->dark ? 0.2f : 0.24f);
    dl_rect(ui->d, rect(x, y, w, h), mix(t->ink, t->sheet, 0.35f), 10);
    dl_border(ui->d, rect(x, y, w, h), c, 10, 1);
    // Where the stamp goes: a dashed square, as printed on envelopes
    float s = 44, sx = x + w - s - 16, sy = y + 16;
    for (int i = 0; i < 6; i++) {
        float a = (float)i * 8, len = 4;
        dl_rect(ui->d, rect(sx + a, sy, len, 1), c, 0);
        dl_rect(ui->d, rect(sx + a, sy + s - 1, len, 1), c, 0);
        dl_rect(ui->d, rect(sx, sy + a, 1, len), c, 0);
        dl_rect(ui->d, rect(sx + s - 1, sy + a, 1, len), c, 0);
    }
    float lx = x + roundf(w * 0.42f);
    for (int i = 0; i < 3; i++) dl_rect(ui->d, rect(lx, y + h - 60 + (float)i * 18, i == 2 ? 56 : w * 0.42f, 1), c, 0);

    List list = mail_list(&app.query);
    const char *key = cmd_key(CMD_COMPOSE);
    ui_text(ui, rect(r.x + 24, y + h + 28, r.w - 48, 28), T_TITLE, t->text, 0, list.n ? tr("No letter open") : tr("Nothing here"));
    ui_text(ui, rect(r.x + 24, y + h + 60, r.w - 48, 20), T_BODY, t->text2, 0,
            list.n ? key ? arena_printf(&ui->frame, tr("Choose one from the list, or press %s to write."), key_text(key)) : tr("Choose one from the list.")
                   : key ? arena_printf(&ui->frame, tr("Press %s to write a letter."), key_text(key)) : tr("New letters will come in here."));
}

// The chosen conversations as a strip of stamps, and what can be done with them
static void many_chosen(UI *ui, Rect r) {
    const Theme *t = ui->t;
    int n = app.selected.n, shown = MIN(n, 5);
    float w = MIN(360, r.w - 48), x = roundf(r.x + (r.w - w) / 2), s = 60, sh = 72;
    const Cmd what[] = {cmd_putting_away(), CMD_TRASH, CMD_SNOOZE, CMD_MOVE, CMD_LABEL, CMD_TOGGLE_READ, CMD_STAR, CMD_SPAM};
    float h = sh + 24 + 32 + 16 + 40 * COUNT(what) + 48, y = roundf(MAX(r.y + 24, r.y + (r.h - h) / 2));
    if (s * (float)shown > w) shown = (int)(w / s);
    for (int i = 0; i < shown; i++) {
        const Email *e = row_email(app.selected.v[i]);
        if (e && e->from.n) letter_stamp(ui, rect(x + (float)i * s, y, s, sh), e, 0); // no postmarks: they would run over the neighbours
    }
    if (n > shown) ui_textf(ui, rect(x + (float)shown * s + 12, y, 60, sh), T_HEAD, t->text2, -1, "+%d", n - shown);
    y += sh + 20;
    const char *title = n == 1 ? app.query.threads ? tr("1 conversation selected") : tr("1 letter selected")
                              : arena_printf(&ui->frame, app.query.threads ? tr("%d conversations selected") : tr("%d letters selected"), n);
    ui_text(ui, rect(x, y, w, 32), T_TITLE, t->text, -1, title);
    ui_access(ui, ID("chosen"), rect(x, y, w, 32), "heading", title, NULL);
    y += 44;
    for (int i = 0; i < COUNT(what); i++, y += 40) {
        Rect b = rect(x - 12, y, w + 24, 36);
        Id id = ID("bulk %d", what[i]);
        const bool off = !cmd_enabled(what[i]); // as grey as the same one above the list
        Hit hit = off ? (Hit){0} : ui_hit(ui, id, b);
        if (hit.hover) { dl_rect(ui->d, b, t->hover, 6); ui_cursor(ui, CUR_POINTER); }
        if (hit.held) dl_rect(ui->d, b, t->press, 6);
        if (off) dl_push_alpha(ui->d, .42f);
        dl_icon(ui->d, cmd_info(what[i])->icon, b.x + 12, b.y + 9, 18, t->text2);
        ui_text(ui, rect(b.x + 44, b.y, b.w - 100, b.h), T_BODY_MED, t->text, -1, cmd_label(what[i]));
        const char *key = cmd_key(what[i]);
        if (key) ui_keycaps(ui, b.x + b.w - 12, b.y + 8, 20, 1, key);
        if (off) dl_pop_alpha(ui->d);
        else if (ui_focus_visible(ui, id)) ui_focus_ring(ui, b, 6);
        ui_access(ui, id, b, "button", cmd_label(what[i]), off ? "disabled" : NULL);
        if (off) ui_tooltip(ui, id, b, cmd_tip(what[i]));
        if (hit.clicked) {
            anchor.cmd = what[i]; anchor.r = b; anchor.frame = frame_no;
            cmd_run(what[i]);
            return;
        }
    }
    if (ui_link(ui, ID("choose none"), x, y + 28, T_BODY, tr("Clear the selection"))) clear_selection();
}

// ── The address of the link under the pointer ───────────────────
static void status_line(UI *ui, Rect r) {
    if (!status.url[0]) return;
    const Theme *t = ui->t;
    char host[256];
    const char *u = status.url, *at = host_of(u, host, sizeof host) ? strcasestr(u, host) : NULL;
    TextStyle st = ui_type(ui, T_SMALL);
    float most = r.w - 32, pre = at ? text_width_l(ui->d, st, u, (int)(at - u)) : 0;
    TextStyle bold = st;
    bold.weight = 600;
    float mid = at ? text_width_l(ui->d, bold, at, (int)strlen(host)) : 0;
    const char *rest = at ? at + strlen(host) : u, *shown = at ? arena_printf(&ui->frame, "%.*s", (int)strlen(host), at) : "";
    float room = most - 24 - (status.deceptive ? 22 : 0);
    if (at && pre + mid > room) { // the host is what counts: what stands before it gives way first
        pre = 0;
        u = at;
        shown = address_fit(ui, bold, shown, room);
        mid = text_width_l(ui->d, bold, shown, -1);
    }
    float w = MIN(most, pre + mid + text_width_l(ui->d, st, rest, -1) + 24 + (status.deceptive ? 22 : 0));
    Rect b = rect(r.x + 16, r.y + r.h - 28 - 12, w, 28);
    dl_shadow(ui->d, b, 6, 12, 3, t->shadow);
    dl_rect(ui->d, b, t->raised, 6);
    dl_border(ui->d, b, status.deceptive ? t->warn : t->line, 6, 1);
    float x = b.x + 12;
    if (status.deceptive) { dl_icon(ui->d, IC_WARNING, x, b.y + 7, 14, t->warn); x += 22; }
    if (at) {
        dl_text(ui->d, st, x, b.y + 18, t->text2, u, (int)(at - u));
        dl_text(ui->d, bold, x + pre, b.y + 18, t->text, shown, -1);
        x += pre + mid;
    }
    dl_label(ui->d, st, rect(x, b.y, b.x + b.w - 10 - x, b.h), -1, t->text2, rest, -1);
    status.url[0] = 0;
}

// ── The view ────────────────────────────────────────────────────
static Rect zoom_area; // where the letters stood in the last frame

static void zoom_by(float k) { zoom = CLAMP(zoom * k, 0.5f, 3); ui_repaint(app.ui); }

static void conversation(UI *ui, Conv *c, Rect whole) {
    Rect r = whole, bar = cut_top(&r, BAR_H);
    float side = r.w < 560 ? 12 : 24, room = r.w - 2 * side;
    // What is shown decides the width: a letter made wide by its sender gets a wider sheet
    if (!c->box) c->box = doc_box_new();
    float wide = SHEET_W;
    for (int i = 0; i < c->letters.n; i++) {
        Letter *l = c->letters.v[i];
        l->box = c->box;
        if (l->open || c->finding) letter_prepare(ui, l);
        if (l->open && l->designed && l->doc && l->body_scale < 1) wide = SHEET_WIDE;
    }
    if (c->sheet_w < wide || c->sheet_w > SHEET_WIDE) c->sheet_w = wide;
    float w = floorf(MIN(room, c->sheet_w)), x = roundf(r.x + (r.w - w) / 2), pad = letter_pad(w);
    find_run(ui, c);

    bool single = c->letters.n == 1;
    float y = single ? 8 : 24, subject_end;
    float subject_h = single ? 0 : subject_block(ui, c->letters.v[0], rect(x + pad, 0, w - 2 * pad - 48, 0), false);
    if (!single) y += subject_h + 20;
    Row *rows = arena_alloc(&ui->frame, (size_t)(c->letters.n + 2) * sizeof *rows);
    int n = arrange(ui, c, rows, w, &y, single);
    later_now(ui);
    if (letters_rescue(c->letters.v, c->letters.n, &c->box, &c->lost_times)) { // every time one letter less, so it ends
        c->find_key = 0;
        conversation(ui, c, whole);
        return;
    }
    ui_focusable(ui, BODY_ID, r);
    ui_access(ui, BODY_ID, r, "group", tr("The open conversation"), NULL);
    subject_end = single && n && rows[0].l ? rows[0].y + pad + rows[0].l->size.subject : 24 + subject_h;
    y += 16;
    float answer_y = y, answer_h = answer_height(ui, c, w);
    y += answer_h + 40;
    float content = ceilf(y);

    // Until somebody scrolls, the letter to read stands in view; afterwards the
    // text under the eyes stays where it is while bodies arrive above it
    Id scroll = ID("reader %d", c->thread);
    float *offset = ui_scroll_offset(ui, scroll), most = MAX(0, content - r.h);
    if (!c->moved) {
        float to = 0;
        for (int i = 0; i < n; i++) {
            if (rows[i].kind != ROW_OPEN || (c->chosen && rows[i].l != conv_main(c))) continue;
            if (rows[i].y > r.h * 0.4f) to = rows[i].y - (i && rows[i - 1].kind == ROW_FOLDED ? FOLD_H + GAP + 8 : 16);
            break;
        }
        *offset = CLAMP(to, 0, most);
    } else {
        for (int i = 0; i < n; i++)
            if (rows[i].l && rows[i].l->serial == c->anchor && fabsf(rows[i].y - c->anchor_y) > 0.5f) *offset += rows[i].y - c->anchor_y;
        *offset = CLAMP(*offset, 0, most);
    }
    if (c->since == 0 && c->current >= 0) { // a key went to another letter
        c->since = ui->now;
        for (int i = 0; i < n; i++)
            if (rows[i].l == c->letters.v[c->current]) ui_scroll_to(ui, scroll, MAX(0, rows[i].y - 16), MIN(r.h - 8, rows[i].h + 24));
    }
    if (c->answer_show && c->answering && --c->answer_show == 0) ui_scroll_to(ui, scroll, answer_y - 8, MIN(answer_h + 32, r.h));
    if (c->answer_show) ui_repaint(ui);
    float *tops = arena_alloc(&ui->frame, (size_t)(c->letters.n + 1) * sizeof *tops);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < c->letters.n; k++) if (c->letters.v[k] == rows[i].l) tops[k] = rows[i].y;
    find_show(ui, c, scroll, tops, r.h);
    c->scroll = scroll;
    c->view_h = r.h;
    if (!keys_ran) keys(ui, c);
    keys_ran = false;
    if (app.thread != c->thread) { ui_repaint(ui); return; }

    float slide = swiping(ui, r), before = *offset;
    if (swipe.go) turn_drop(); // the one before it is out of the way
    slide += turning(ui, r);
    Scroll s = ui_scroll_begin(ui, scroll, r, content);
    DrawList *screen = swipe.go && !ui->reduce_motion ? turn_begin(ui, r) : NULL;
    if (!screen && slide != 0) dl_push_offset(ui->d, slide, 0);
    float top = roundf(r.y - *s.offset);
    if (!single && top + 24 + subject_h > r.y) {
        subject_block(ui, c->letters.v[0], rect(x + pad, top + 20, w - 2 * pad - 48, 0), true);
        bool folded = false;
        for (int i = 0; i < c->letters.n; i++) folded |= !c->letters.v[i]->open;
        if (ui_icon_button(ui, ID("unfold all"), rect(x + w - pad - 24, top + 20, 32, 32), folded ? IC_EXPAND : IC_COLLAPSE, folded ? tr("Unfold all letters") : c->chosen ? tr("Fold the others") : tr("Fold all but the newest"), BTN_QUIET)) {
            const Letter *stays = conv_main(c);
            for (int i = 0; i < c->letters.n; i++) c->letters.v[i]->open = folded || c->letters.v[i] == stays;
            c->moved = true;
            reader_focus();
        }
    }
    bool ring = ui_has_focus(ui, BODY_ID) && ui_focus_visible(ui, BODY_ID);
    for (int i = 0; i < n; i++) {
        Rect at = rect(x, top + rows[i].y, w, rows[i].h);
        if (at.y > r.y + r.h || at.y + at.h < r.y) continue;
        if (rows[i].kind == ROW_MORE) { more_row(ui, c, at, rows[i].hidden); continue; }
        ui_push_id(ui, ID("letter %d", rows[i].l->email));
        if (rows[i].kind == ROW_OPEN) {
            letter_draw(ui, rows[i].l, at, r, single);
            if (c->finding && c->hits && rows[i].l->serial == c->hit_letter) {
                Rect text = letter_body(rows[i].l, at), k;
                if (rows[i].l->doc && doc_find_goto(rows[i].l->doc, c->hit_there, &k)) ui_frame(ui, rect(text.x + k.x - 2, text.y + k.y - 1, k.w + 4, k.h + 2), 4, 2);
            }
            // The letter that keys go to: it was reached with one, or Tab stands on the text
            if ((c->marked && !single && c->current >= 0 && c->letters.v[c->current] == rows[i].l) || (ring && rows[i].l == conv_current(c))) ui_focus_ring(ui, inset(at, 1, 1), 10);
        } else letter_draw_folded(ui, rows[i].l, at, rows[i].first, rows[i].last);
        ui_pop_id(ui);
    }
    if (answer_h > 0) answer_view(ui, c, rect(x, top + answer_y, w, answer_h));
    if (screen) turn_end(ui, screen, r, slide);
    else if (slide != 0) dl_pop_offset(ui->d);
    ui_scroll_end(ui, &s);
    if (scroll_by != 0) { *s.offset = CLAMP(*s.offset + scroll_by, 0, most); scroll_by = 0; c->moved = true; }
    if (fabsf(*s.offset - before) > 0.5f) c->moved = true;

    // Remember what stands at the top
    for (int i = 0; i < n; i++)
        if (rows[i].l && rows[i].y + rows[i].h > *s.offset) { c->anchor = rows[i].l->serial; c->anchor_y = rows[i].y; break; }
    if (fabsf(content - c->page_h) > 0.5f) { c->page_h = content; ui_repaint(ui); }

    swipe_hint(ui, r);
    status_line(ui, r);
    find_bar(ui, c, r);
    float gone = ui_anim(ui, ID("subject gone %d", c->thread), *s.offset > subject_end ? 1 : 0, 0.14f);
    toolbar(ui, c, bar, gone);
    if (swipe.go) { // only now, so that this frame still shows all of the old page
        int stood = app.cursor;
        cmd_run(swipe.go > 0 ? CMD_NEXT : CMD_PREV);
        swipe.go = 0;
        swipe.to = app.thread == c->thread && app.cursor == stood ? -1 : app.thread; // -1: there is no other, it springs back
        swipe.since = 0;
        ui_repaint(ui);
    }
}

const CalEvent *reader_invitation(void) {
    if (!cur || cur->used != frame_no || cur->ui != app.ui || cur->thread != app.thread) return NULL;
    const Letter *l = conv_current(cur);
    for (int i = cur->letters.n; i-- > 0 && !(l && l->open && letter_card(l));) l = cur->letters.v[i];
    return l && l->open && letter_card(l) ? l->invite : NULL;
}
void view_reader(Rect r) {
    UI *ui = app.ui;
    frame_no++;
    dl_rect(ui->d, r, ui->t->ink, 0);
    if (app.selected.n > 1 || (app.selected.n && !app.thread)) { many_chosen(ui, r); return; }
    const Thread *t = app.thread ? thread_get(app.thread) : NULL;
    if (!t || !t->emails.n) { nothing_open(ui, r); return; }
    ui_push_id(ui, ID("reader"));
    Conv *c = conv_get(ui, app.thread);
    const bool fresh = cur != c;
    if (fresh) swipe.active = false, swipe.x = 0;
    cur = c;
    int chosen = chosen_in(app.thread);
    if (chosen || app.query.threads) conv_choose(c, chosen); // the cursor may have gone elsewhere: then it stays
    for (int i = 0; i < convs.n; i++) if (convs.v[i] != c && convs.v[i]->ui == ui && convs.v[i]->box) conv_rest(convs.v[i]);
    conv_sync(c, t);
    conv_stuck(c);
    if (fresh) conv_found(c);
    answer_sync(c);
    zoom_area = r;
    cut_top(&zoom_area, BAR_H);
    if (ui->mods & MOD_CTRL && c->letters.n) { // a letter in a window of its own; in the main one reader_event has seen it
        float dx, dy;
        if (ui_wheel(ui, zoom_area, &dx, &dy) && dy != 0) zoom_by(powf(1.0022f, -dy));
    }
    if (c->letters.n) conversation(ui, c, r);
    ui_pop_id(ui);
    menus(ui);
    trap_dialog(ui);
    details_dialog(ui);
}

void reader_away(const UI *ui) {
    if (!ui || (cur && cur->ui == ui)) details.open = false, details_drop();
    for (int i = 0; i < convs.n; i++) if (!ui || convs.v[i]->ui == ui) conv_rest(convs.v[i]);
}

void reader_forget(void) {
    details.open = false, details_drop();
    cur = NULL;
    while (convs.n) conv_free(convs.v[--convs.n]);
}

static bool within(Rect r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
// Before the widgets: Ctrl and the wheel, and two fingers that pinch, which come as the same
bool reader_event(const Event *e) {
    if (e->type != EV_SCROLL || !(e->mods & MOD_CTRL) || !app.ui) return false;
    if (preview_event(e)) return true;
    if (!cur || cur->ui != app.ui || cur->thread != app.thread || !app.thread || !within(zoom_area, e->x, e->y)) return false;
    if (e->dy != 0) zoom_by(e->smooth ? powf(1.0022f, -e->dy) : e->dy < 0 ? 1.08f : 1 / 1.08f);
    return true;
}

bool reader_command(Cmd k) {
    UI *ui = app.ui;
    if (!cur || cur->thread != app.thread || !app.thread || cur->ui != ui) return false;
    Letter *l = conv_current(cur);
    switch (k) {
    case CMD_REPLY: if (app.selected.n || !answer_selection(selected_letter(cur))) return false; break; // else the letter itself is answered
    case CMD_FIND:
        cur->finding = true;
        ui_push_id(ui, ID("reader"));
        ui_focus(ui, ID("find field"));
        ui_pop_id(ui);
        break;
    case CMD_ZOOM_IN: zoom = MIN(3, zoom * 1.1f); break;
    case CMD_ZOOM_OUT: zoom = MAX(0.5f, zoom / 1.1f); break;
    case CMD_ZOOM_RESET: zoom = 1; break;
    case CMD_SOURCE: if (l) reader_details(l, 2); break;
    case CMD_UNSUBSCRIBE: if (l) letter_unsubscribe(l); break;
    case CMD_PRINT: print_thread(app.thread); break;
    default: return false;
    }
    ui_repaint(ui);
    return true;
}
