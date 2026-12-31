// Photos that are attached say where they were taken. The composer takes that out before anything of them leaves this computer, says
// so beside the files, and puts it back when the person wants it (cfg.photo_place). Only what somebody attaches here is looked at, never what a letter
// brings along that is passed on; and a photo that is signed, in itself or by a file beside it, stays as it is: that is only said.
// The one hook is photo_waits, in files_upload, through which every file goes
#include "app/compose.h"
#include "app/reader.h"
#include "base/loop.h"
#include "mail/draft_json.h"
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { int num, spot; char *path; Buf data; bool wanted, leave; PhotoPlace is; char err[256]; } Look; // path: or data. leave: it is signed
typedef struct { int num; const char *at; u64 sum; Buf data; } Before; // one that was pasted has no file it could come from again
static Vec(Before) before;

static bool a_photo(const char *type) { return type && (str_ieq(type, "image/jpeg") || str_ieq(type, "image/png") || str_ieq(type, "image/webp") || str_ieq(type, "image/heic")); }
static bool signed_beside(const Composer *c, const char *name) { // photo.jpg and photo.jpg.asc
    static const char *const ends[] = {".sig", ".asc", ".sign", ".p7s", ".minisig"};
    const size_t n = name ? strlen(name) : 0;
    for (int i = 0; n && i < c->d.files.n; i++) {
        const char *other = c->d.files.v[i].name;
        if (other && !strncmp(other, name, n)) for (int k = 0; k < COUNT(ends); k++) if (str_ieq(other + n, ends[k])) return true;
    }
    return false;
}
static OutFile *looked_at(Composer *c, int spot) {
    for (int i = 0; c && i < c->d.files.n; i++) if (c->d.files.v[i].spot == spot) return &c->d.files.v[i];
    return NULL;
}
static void before_sweep(void) { // of letters that are closed, and files that were taken out
    for (int i = before.n; i-- > 0;) {
        const Composer *c = compose_by_num(before.v[i].num);
        bool there = false;
        for (int k = 0; c && k < c->d.files.n; k++) there |= c->d.files.v[k].data.p == before.v[i].at;
        if (!there) buf_free(&before.v[i].data), vec_del(&before, i);
    }
}
static Before *before_of(const Composer *c, const OutFile *f) {
    for (int i = 0; f->data.n && i < before.n; i++) if (before.v[i].num == c->num && before.v[i].at == f->data.p) return &before.v[i];
    return NULL;
}
static void changed(Composer *c) {
    files_upload(c);
    c->dirty = true;
    compose_touch(c);
    compose_save_soon(c);
}
static void look_run(void *user) {
    Look *l = user;
    enum { MOST = 200 << 20 };
    struct stat st;
    if (l->path && (stat(l->path, &st) || !S_ISREG(st.st_mode))) { file_unread(l->path, l->err); return; }
    if (l->path && st.st_size > MOST) return; // no photo
    if (l->path && !read_file(l->path, &l->data)) { file_unread(l->path, l->err); return; }
    if (!l->data.n) return;
    l->leave = !l->wanted && (l->leave || photo_signed(l->data.p, l->data.n));
    if (!l->path && !l->leave && photo_place_out(&l->data, true) == PHOTO_PLACE_THERE) { // as it was, for Undo
        Buf was = {0};
        buf_add(&was, l->data.p, l->data.n);
        l->is = photo_place_out(&was, false);
        if (l->is == PHOTO_PLACE_GONE) { Buf t = l->data; l->data = was, was = t; }
        buf_free(&was);
        return;
    }
    l->is = photo_place_out(&l->data, l->leave);
}
static void look_done(void *user) {
    Look *l = user;
    Composer *c = compose_by_num(l->num);
    OutFile *f = looked_at(c, l->spot);
    if (f) {
        f->spot = l->is == PHOTO_PLACE_THERE ? SPOT_STAYS : SPOT_NONE;
        if (*l->err) free(f->error), f->error = xstrdup(l->err), f->spot = l->wanted ? SPOT_WANTED : SPOT_LOOK; // and it is looked at when it is tried again, before it goes up
        else if (l->is == PHOTO_PLACE_GONE) {
            f->spot = SPOT_TAKEN;
            if (l->path) free(f->was), f->was = f->path, f->path = NULL;
            else vec_push(&before, ((Before){.num = c->num, .data = f->data})), f->data = (Buf){0};
            buf_free(&f->data);
            f->data = l->data, l->data = (Buf){0};
            f->size = f->data.n;
            if (!l->path) before.v[before.n - 1].at = f->data.p, before.v[before.n - 1].sum = draft_sum(f);
        }
        changed(c);
    }
    before_sweep();
    free(l->path), buf_free(&l->data), free(l);
}
bool photo_waits(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    if (f->spot > SPOT_BUSY) return true;
    if (f->blob || f->error) return false;
    if (f->spot == SPOT_TAKEN && f->was && signed_beside(c, f->name)) { photo_put_back(c, i); return true; } // the signature came after it
    const bool wanted = f->spot == SPOT_WANTED;
    if (!wanted && (f->spot == SPOT_NONE || f->spot == SPOT_TAKEN || f->spot == SPOT_STAYS || (f->spot == SPOT_NOT_LOOKED && !f->path) || !cfg.photo_place || c->redirect || !a_photo(f->type))) {
        if (f->spot == SPOT_NOT_LOOKED || f->spot == SPOT_LOOK || f->spot == SPOT_BUSY) f->spot = SPOT_NONE; // it goes as it is
        return false;
    }
    static int last = SPOT_BUSY;
    Look *l = xcalloc(1, sizeof *l);
    *l = (Look){.num = c->num, .spot = f->spot = ++last, .wanted = wanted, .leave = signed_beside(c, f->name)};
    if (f->path) l->path = xstrdup(f->path); else buf_add(&l->data, f->data.p, f->data.n);
    f->progress = 0; // it counts as on its way: nothing is sent before
    work_post(look_run, look_done, l);
    return true;
}
static void go_up_anew(OutFile *f) { free(f->blob), f->blob = NULL, f->blob_in = 0, f->progress = 0; free(f->kept), f->kept = NULL; f->no = 0; }
bool photo_put_back(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    Before *b = before_of(c, f);
    struct stat st;
    if (f->was ? stat(f->was, &st) != 0 : !b || b->sum != draft_sum(f)) return false;
    if (f->was) buf_free(&f->data), free(f->path), f->path = f->was, f->was = NULL, f->size = (u64)st.st_size;
    else {
        buf_free(&f->data);
        f->data = b->data, f->size = f->data.n;
        vec_del(&before, (int)(b - before.v));
    }
    f->spot = SPOT_STAYS;
    go_up_anew(f);
    changed(c);
    return true;
}

// ── What is said about it, under the files ──────────────────────
static int count(const Composer *c, int spot) { int n = 0; for (int i = 0; i < c->d.files.n; i++) n += c->d.files.v[i].spot == spot; return n; }
static bool all_back(Composer *c) { // can it be put back? After the program was started again, one that was pasted cannot
    for (int i = 0; i < c->d.files.n; i++) if (c->d.files.v[i].spot == SPOT_TAKEN && (c->d.files.v[i].was || before_of(c, &c->d.files.v[i]))) return true;
    return false;
}
typedef struct { const char *text, *answer; bool warns; int n; } Said;
static Said said(Composer *c) {
    const int taken = count(c, SPOT_TAKEN), stays = count(c, SPOT_STAYS);
    if (stays) return (Said){stays == 1 ? tr("One photo shows where it was taken.") : arena_printf(&c->ui->frame, tr("%d photos show where they were taken."), stays), tr("Remove the location"), true, stays};
    if (taken) return (Said){taken == 1 ? tr("The location was removed from one photo.") : arena_printf(&c->ui->frame, tr("The location was removed from %d photos."), taken), all_back(c) ? tr("Put it back") : NULL, false, taken};
    return (Said){0};
}
static float line_h(UI *ui) { return ui_line(ui, 24); }
static float words_h(UI *ui, const Said *s, float width) { return dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, width - 22, 0), ui_line(ui, 18), 0, 0, s->text, -1) + 6; }
static bool two_lines(UI *ui, const Said *s, float width) {
    return s->answer && 22 + text_width_l(ui->d, ui_type(ui, T_SMALL), s->text, -1) + 8 + ui_button_width(ui, IC_NONE, s->answer, BTN_PLAIN | BTN_SMALL) > width;
}
float photos_height(Composer *c, float width) {
    if (!c->ui || !c->d.files.n) return 0;
    const Said s = said(c);
    return !s.n ? 0 : two_lines(c->ui, &s, width) ? words_h(c->ui, &s, width) + line_h(c->ui) + 4 : MAX(line_h(c->ui), words_h(c->ui, &s, width)) + 4;
}
void photos_view(Composer *c, UI *ui, Rect r) {
    const Said s = said(c);
    if (!s.n) return;
    const Theme *t = ui->t;
    const float h = line_h(ui), th = words_h(ui, &s, r.w);
    const bool below = two_lines(ui, &s, r.w), tall = below || !s.answer;
    dl_icon(ui->d, s.warns ? IC_WARNING : IC_LOCATION, r.x, r.y + (h - 16) / 2, 16, s.warns ? t->warn : t->text2);
    const float bw = s.answer ? ui_button_width(ui, IC_NONE, s.answer, BTN_PLAIN | BTN_SMALL) : 0;
    const Rect words = {r.x + 22, r.y, tall ? r.w - 22 : text_width_l(ui->d, ui_type(ui, T_SMALL), s.text, -1) + 2, tall ? th : h};
    if (tall) dl_paragraph(ui->d, ui_type(ui, T_SMALL), (Rect){words.x, words.y + 3, words.w, th}, ui_line(ui, 18), 0, t->text2, s.text, -1);
    else ui_text(ui, words, T_SMALL, t->text2, -1, s.text);
    ui_access(ui, comp_id(c, "photos"), words, "status", s.text, NULL);
    const Rect at = {below ? r.x + 22 - 8 : words.x + words.w + 4, r.y + (below ? th : 0), bw, h};
    if (!s.answer || !ui_button(ui, comp_id(c, "photos-do"), at, IC_NONE, s.answer, BTN_PLAIN | BTN_SMALL)) return;
    int lost = 0;
    for (int i = 0; i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (s.warns && f->spot == SPOT_STAYS) f->spot = SPOT_WANTED, go_up_anew(f);
        if (!s.warns && f->spot == SPOT_TAKEN) lost += !photo_put_back(c, i);
    }
    if (lost) ui_toast(ui, lost == 1 ? tr("One photo is no longer where it was, so its location stays out.") : arena_printf(&ui->frame, tr("%d photos are no longer where they were, so their location stays out."), lost), NULL, NULL, NULL);
    if (s.warns) changed(c);
}
