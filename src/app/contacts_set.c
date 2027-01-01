// An address book that does not say its character set, and which could be read in more than one way: the person sees some of the
// names in it and says whether they read right. Nothing has been brought in before that.
#include "app/contacts.h"
#include "app/reader.h"
#include "app/shell.h"
#include "sys/a11y.h"
#include "base/loop.h"

enum { SHOWN = 5 };
static const char *const sets[] = {
    "cp1252", "macroman", "cp850", "cp1250", "iso88592", "cp852", "cp1251", "koi8r", "koi8u", "cp866", "iso88595", "maccyrillic", "cp1253", "iso88597", "cp1254", "cp1257",
    "geostd8", "georgianacademy", "georgianps", "cp1255", "cp1256", "cp874", "shiftjis", "eucjp", "euckr", "gb18030", "big5"};
static const char *const set_names[COUNT(sets)] = {
    "Western European", "Western European", "Western European", "Central European", "Central European", "Central European", "Cyrillic", "Cyrillic", "Cyrillic", "Cyrillic",
    "Cyrillic", "Cyrillic", "Greek", "Greek", "Turkish", "Baltic", "Georgian", "Georgian", "Georgian", "Hebrew", "Arabic", "Thai", "Japanese", "Japanese", "Korean",
    "Chinese, simplified", "Chinese, traditional"};
static const char *const set_kinds[COUNT(sets)] = { // whose it is, where there are several. Names, which are the same in every language
    "Windows", "Mac", "DOS", "Windows", "ISO 8859-2", "DOS", "Windows", "KOI8-R", "KOI8-U", "DOS", "ISO 8859-5", "Mac", "Windows", "ISO 8859-7", NULL, NULL, "GEOSTD8",
    "Academy", "Parliament", NULL, NULL, NULL, "Shift JIS", "EUC", NULL, NULL, NULL};
static struct {
    bool open, busy;
    char **path; void **read; // the one that is asked about: where they stand in the list of whoever asked
    int at, wanted;           // which set, and which one is being read in just now
    int who[SHOWN], n;        // places in the file
    double since;             // it stands there
    void (*then)(void *user); void *user;
} q;

static bool high(const char *s) { for (; s && *s; s++) if ((u8)*s >= 0x80) return true; return false; }
static bool telling(const Contact *c) { // something in it reads differently in another set
    bool is = high(c->name) || high(c->company);
    for (int i = 0; i < c->addresses.n; i++) is |= high(c->addresses.v[i].value);
    return is || high(c->notes);
}
static const char *shown(const Contact *c) {
    const char *name = c->name ? c->name : "", *more = high(c->company) || (!high(name) && c->addresses.n == 0) ? c->company : c->addresses.n ? c->addresses.v[0].value : NULL;
    if (!high(name) && !high(more)) more = c->notes;
    char *s = arena_printf(&app.ui->frame, "%s%s%s", name, more && *more && !str_eq(more, name) ? ", " : "", more && !str_eq(more, name) ? more : "");
    return str_line(s);
}
static void choose_people(const ContactFile *f) { // names first
    q.n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < f->n && q.n < SHOWN; i++) if (!f->v[i]->is_group && (pass ? !high(f->v[i]->name) && telling(f->v[i]) : high(f->v[i]->name))) q.who[q.n++] = i;
}
bool contacts_set_ask(char **paths, void **read, int n, void (*then)(void *user), void *user) {
    for (int i = 0; i < n; i++) {
        const ContactFile *f = read[i] && contacts_file(paths[i]) ? contacts_read_in(read[i]) : NULL;
        if (!f || !f->unsure || f->n <= 0) continue;
        choose_people(f);
        if (!q.n) continue; // it stands in nothing that one would see
        q.at = 0;
        for (int k = 0; k < COUNT(sets); k++) if (str_eq(sets[k], f->set)) q.at = k;
        q.path = &paths[i], q.read = &read[i], q.then = then, q.user = user;
        q.open = true, q.busy = false, q.since = 0;
        if (app.ui) ui_repaint(app.ui);
        return true;
    }
    return false;
}

// ── In another set ──────────────────────────────────────────────
typedef struct { char *path; int set; void *read; } Again;
static void again_run(void *user) { Again *a = user; a->read = contacts_bring_read_as(a->path, sets[a->set]); }
static void again_done(void *user) {
    Again *a = user;
    q.busy = false;
    ContactFile *f = contacts_read_in(a->read);
    if (f->n > 0) {
        f->unsure = true;
        contacts_read_drop(*q.read);
        *q.read = a->read;
        q.at = a->set;
        bool there = true; // they are in the order of names first, not of the file, and the file may be another one by now
        for (int i = 0; i < q.n; i++) there &= q.who[i] < f->n;
        if (!there) choose_people(f);
    } else contacts_read_drop(a->read); // the file has gone meanwhile: what is here stays
    free(a->path), free(a);
    if (app.ui) ui_repaint(app.ui);
}
static void read_again(int set) {
    Again *a = xcalloc(1, sizeof *a);
    a->path = xstrdup(*q.path), a->set = set;
    q.busy = true, q.wanted = set;
    work_post(again_run, again_done, a);
}
static void answered(bool take) {
    q.open = false;
    ContactFile *f = contacts_read_in(*q.read);
    if (take) f->unsure = false;
    else contacts_read_drop(*q.read), *q.read = NULL, **q.path = 0; // left out
    loop_post(q.then, q.user);
}
const char *contacts_set_pick(UI *ui, Id id, Rect r, const char *set) {
    const char *names[COUNT(sets)];
    int now = 0;
    for (int i = 0; i < COUNT(sets); i++) {
        names[i] = set_kinds[i] ? arena_printf(&ui->frame, "%s (%s)", tr(set_names[i]), set_kinds[i]) : tr(set_names[i]);
        if (str_eq(sets[i], set)) now = i;
    }
    const bool other = ui_select(ui, id, r, names, COUNT(sets), &now);
    ui_access(ui, id, r, "combobox", tr("Character set"), names[now]);
    return other ? sets[now] : NULL;
}
const char *contacts_set_said(UI *ui, const char *name) {
    return arena_printf(&ui->frame, tr("“%.80s” does not say in which character set it was written. If the names look wrong, choose another one."), str_line(arena_printf(&ui->frame, "%s", name)));
}
void contacts_set_question(void) {
    UI *ui = app.ui;
    if (!q.open) return;
    const Theme *t = ui->t;
    const char *file = strrchr(*q.path, '/') ? strrchr(*q.path, '/') + 1 : *q.path;
    const char *title = tr("Can you read these names?"), *text = contacts_set_said(ui, file);
    const Choice v[] = {{ID("set-no"), tr("Cancel"), 0}, {ID("set-yes"), tr("Import"), BTN_PRIMARY | (q.busy ? BTN_DISABLED : 0)}};
    const float w = MIN(MAX(460, 48 + ui_answers_width(ui, v, 2)), ui->w - 32), in = w - 48, lh = ui_line(ui, 20), bh = ui_line(ui, 36), row = ui_line(ui, 26);
    const float hh = dl_paragraph(NULL, ui_type(ui, T_TITLE), rect(0, 0, in, 0), ui_line(ui, 28), 0, 0, title, -1), th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, in, 0), lh, 0, 0, text, -1), ah = ui_answers_height(ui, v, 2, in, bh);
    bool open = true;
    int said = -1;
    Rect b;
    if (ui_modal_begin(ui, ID("contacts-set"), &open, w, 24 + hh + 8 + th + 16 + 32 + 12 + (float)q.n * row + 16 + 20 + ah + 24, &b)) {
        Rect r = inset(b, 24, 24), at = cut_top(&r, hh);
        dl_paragraph(ui->d, ui_type(ui, T_TITLE), at, ui_line(ui, 28), 0, t->text, title, -1);
        ui_access(ui, ID("set-title"), at, "heading", title, NULL);
        cut_top(&r, 8);
        at = cut_top(&r, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), at, lh, 0, t->text2, text, -1);
        ui_access(ui, ID("set-text"), at, "label", text, NULL);
        cut_top(&r, 16);
        const char *other = contacts_set_pick(ui, ID("set"), cut_top(&r, 32), sets[q.busy ? q.wanted : q.at]);
        for (int i = 0; i < COUNT(sets) && other && !q.busy; i++) if (sets[i] == other) { read_again(i); break; }
        cut_top(&r, 12);
        Rect box = cut_top(&r, (float)q.n * row + 16);
        dl_rect(ui->d, box, t->hover, 6);
        const ContactFile *f = contacts_read_in(*q.read);
        for (int i = 0; i < q.n; i++) {
            const char *s = shown(f->v[q.who[i]]);
            at = rect(box.x + 12, box.y + 8 + (float)i * row, box.w - 24, row);
            ui_text(ui, at, T_BODY, q.busy ? t->text3 : t->text, -1, s);
            ui_access(ui, ID("set-name%d", i), at, "label", s, NULL);
        }
        static const void *heard; // the names are the question: read out when it is asked, and again as they look in another set
        if (q.busy || !q.since) q.since = ui->now;
        if (q.busy || heard == *q.read) {}
        else if (ui->now - q.since < .5) ui_repaint_in(ui, .51); // after the question itself
        else if (ui_access_wanted(ui)) {
            Buf all = {0};
            for (int i = 0; i < q.n; i++) buf_fmt(&all, "%s%s", i ? ". " : "", shown(f->v[q.who[i]]));
            a11y_say(all.n ? all.p : "", false);
            buf_free(&all);
            heard = *q.read;
        }
        said = ui_answers(ui, v, 2, cut_bottom(&r, ah), bh);
        ui_modal_end(ui);
    }
    if (q.busy) { ui_repaint_in(ui, .1); return; } // it is read in a moment; until then nothing is decided
    if (said == 1) answered(true);
    else if (said == 0 || !open) answered(false);
}

// ── An import that the end of the program has cut short ─────────
// How much of it is here only the files can say: what they brought to somebody who was here before has no name of its own
typedef struct { char **paths; char (*sets)[16]; void **read; int n; u32 turn; } Look;
static void look_run(void *user) { Look *l = user; for (int i = 0; i < l->n; i++) l->read[i] = *l->sets[i] ? contacts_bring_read_as(l->paths[i], l->sets[i]) : contacts_bring_read(l->paths[i]); }
static void look_over(void *user) {
    Look *l = user;
    for (int i = 0; i < l->n; i++) contacts_read_drop(l->read[i]), free(l->paths[i]);
    free(l->paths), free(l->sets), free(l->read), free(l);
    if (app.ui) ui_repaint(app.ui);
}
static void look_done(void *user) {
    Look *l = user;
    ContactFile **f = xmalloc((size_t)l->n * sizeof *f);
    for (int i = 0; i < l->n; i++) f[i] = contacts_read_in(l->read[i]);
    contacts_left_read(l->turn, f, l->n, look_over, l);
    free(f);
}
static void look_begin(const BookLeft *left) {
    Look *l = xcalloc(1, sizeof *l);
    *l = (Look){.n = left->n, .turn = contacts_left_look(), .paths = xcalloc((size_t)left->n, sizeof *l->paths), .sets = xcalloc((size_t)left->n, sizeof *l->sets), .read = xcalloc((size_t)left->n, sizeof *l->read)};
    for (int i = 0; i < l->n; i++) l->paths[i] = xstrdup(left->paths[i]), snprintf(l->sets[i], sizeof l->sets[i], "%s", contacts_left_set(i));
    work_post(look_run, look_done, l);
}
void contacts_left_question(void) { // part of a file is here, and nobody would know it
    UI *ui = app.ui;
    const Theme *t = ui->t;
    static bool not_now;
    BookLeft left;
    if (not_now || q.n || app.locked || act_long_goes(NULL, NULL, NULL) || !contacts_left(&left)) return;
    if (left.state == BOOK_UNREAD) look_begin(&left);
    if (left.state < BOOK_COUNTED) return;
    const char *name = strrchr(left.paths[0], '/') ? strrchr(left.paths[0], '/') + 1 : left.paths[0];
    Buf b = {0};
    if (left.n == 1) buf_fmt(&b, tr("Fosta closed while contacts were being imported from “%.80s”."), name); else buf_fmt(&b, tr("Fosta closed while contacts were being imported from %d files."), left.n);
    buf_ch(&b, ' ');
    if (left.state == BOOK_COUNTED) buf_fmt(&b, tr("%d of %d are here."), left.came, left.all); else buf_fmt(&b, tr("New contacts that are here: %d."), left.fresh);
    if (!left.there) buf_ch(&b, ' '), buf_str(&b, tr("The file is no longer where it was, or has changed, so the rest cannot be read."));
    // What was added to somebody who was here before is in his card like all the rest, and cannot be taken out of it
    const bool keeps = left.before || left.state == BOOK_GONE;
    if (keeps) buf_ch(&b, ' '), buf_str(&b, tr("Contacts that you had before keep what the file has added to them."));
    const char *title = tr("The import is not finished"), *text = arena_strndup(&ui->frame, b.p, b.n);
    buf_free(&b);
    Choice v[3];
    int n = 0;
    if (left.fresh) v[n++] = (Choice){ID("left-back"), keeps ? tr("Delete the new ones") : tr("Delete them"), BTN_DANGER};
    v[n++] = (Choice){ID("left-keep"), tr("Leave it so"), 0};
    if (left.there) v[n++] = (Choice){ID("left-on"), tr("Import the rest"), BTN_PRIMARY};
    const float w = MIN(MAX(460, 48 + ui_answers_width(ui, v, n)), ui->w - 32), in = w - 48, bh = ui_line(ui, 36), ah = ui_answers_height(ui, v, n, in, bh);
    const float hh = dl_paragraph(NULL, ui_type(ui, T_TITLE), rect(0, 0, in, 0), ui_line(ui, 28), 0, 0, title, -1), th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, in, 0), ui_line(ui, 20), 0, 0, text, -1);
    bool open = true;
    int said = -1;
    Rect r;
    if (ui_modal_begin(ui, ID("contacts-left"), &open, w, 24 + hh + 8 + th + 24 + ah + 24, &r)) {
        r = inset(r, 24, 24);
        Rect at = cut_top(&r, hh);
        dl_paragraph(ui->d, ui_type(ui, T_TITLE), at, ui_line(ui, 28), 0, t->text, title, -1);
        ui_access(ui, ID("left-title"), at, "heading", title, NULL);
        cut_top(&r, 8);
        at = cut_top(&r, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), at, ui_line(ui, 20), 0, t->text2, text, -1);
        ui_access(ui, ID("left-text"), at, "label", text, NULL);
        said = ui_answers(ui, v, n, cut_bottom(&r, ah), bh);
        ui_modal_end(ui);
    }
    not_now = !open; // closed without an answer it asks once more at the next start
    if (said < 0) return;
    if (v[said].id == ID("left-on")) {
        char **paths = arena_alloc(&ui->frame, (size_t)left.n * sizeof *paths);
        for (int i = 0; i < left.n; i++) paths[i] = arena_strndup(&ui->frame, left.paths[i], strlen(left.paths[i]));
        contacts_left_on();
        contacts_bring_files(left.account, paths, left.n); // whoever is here is not here twice
    } else if (v[said].id == ID("left-back")) {
        int *ids = contacts_left_over(&n);
        contacts_delete(ids, n);
        free(ids);
    } else free(contacts_left_over(&n));
}
