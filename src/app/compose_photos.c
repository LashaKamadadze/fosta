// Every file passes here before anything of it leaves this computer, by photo_waits in files_upload. It is read once, and from then on its bytes are in OutFile.data: what goes up
// are those that were looked at, and the file it came from (OutFile.was) is not read again. A photo or a film is written anew from what shows it (pim/photo_keep.c): it goes
// without its place, its date and its camera. The composer says so beside the files, and puts all back when the person wants it (cfg.photo_place). So does what a letter
// brings along that is passed on, or what lies on the server already. Only one that is signed, in itself or by a file beside it, stays as it is: when it shows where it was
// taken that is said, and the person may have it taken out. Of a letter that is opened after another start only the very bytes are taken that were looked at (draft_bytes)
#include "app/compose.h"
#include "app/reader.h"
#include "base/loop.h"
#include "mail/draft_json.h"
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { int num, spot; char *path; Buf data, was; bool wanted, leave, there, blind, again, anew, said; PhotoIs is; u64 stamp; OutFile f; char err[256]; } Look; // said: the person has just pressed "Put them back"; a signature that comes later does that as well, and a start, and then he has to be asked. again: an open letter was restored, and only its file is there; f: what is known of that. anew: what goes is not what came. path: or data. leave: it is only looked at. there: it lies on the server, and stays there. blind: it is only read in
typedef struct { int num; const char *at; u64 sum; Buf data; } Before; // one that was pasted has no file it could come from again
static Vec(Before) before;

static bool a_photo(const OutFile *f) { return str_istarts(f->type ? f->type : "", "image/") || str_starts(compose_type_of(f->name), "image/"); }
static bool a_video(const OutFile *f) { return str_istarts(f->type ? f->type : "", "video/") || str_starts(compose_type_of(f->name), "video/"); }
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
static void look_run(void *user) { // whatever its name and type say: a photo is known by its first bytes
    Look *l = user;
    if (l->again) { // the very bytes that were looked at then, and no others
        size_t raw;
        struct stat is;
        if (draft_bytes_of(&l->f, &l->data, &l->stamp, &raw)) {
            if (l->f.spot != SPOT_BUSY) return; // else it ended while it was being looked at: what was said of it is found out once more
            l->is = photo_bare(l->data.p, l->data.n, NULL);
            l->f.spot = l->is == PHOTO_PLACE ? SPOT_STAYS : l->is == PHOTO_UNSURE ? SPOT_UNSURE : raw != l->data.n ? SPOT_DETAILS : SPOT_NONE;
        } else if (stat(l->f.was, &is) || !S_ISREG(is.st_mode) || access(l->f.was, R_OK)) file_unread(l->f.was, l->err);
        else snprintf(l->err, sizeof l->err, tr("“%.120s” has changed since it was attached. Attach it once more."), l->f.name ? l->f.name : "");
        return;
    }
    if (l->path) {
        if (!draft_read(l->path, &l->data, &l->stamp)) {
            if (errno == EFBIG) snprintf(l->err, sizeof l->err, "%s", tr("This file is too large to send by mail.")); else file_unread(l->path, l->err);
            return;
        }
        if (l->f.stamp && l->stamp != l->f.stamp) { // it is not the one that was attached any more, or somebody is writing to it just now
            const char *name = strrchr(l->path, '/');
            snprintf(l->err, sizeof l->err, tr("“%.120s” has changed since it was attached. Attach it once more."), name ? name + 1 : l->path);
            buf_free(&l->data);
            return;
        }
    }
    if (l->blind) { if (l->wanted) l->is = photo_bare(l->data.p, l->data.n, NULL); return; } // put back: it is only said what it shows
    Buf bare = {0};
    l->leave = !l->wanted && (l->leave || photo_signed(l->data.p, l->data.n));
    l->is = photo_bare(l->data.p, l->data.n, l->leave ? NULL : &bare);
    l->anew = bare.n && (bare.n != l->data.n || memcmp(bare.p, l->data.p, bare.n)); // whatever was written goes, also when nothing was found in what was left out
    if (!l->anew) { buf_free(&bare); return; }
    if (l->path) buf_free(&l->data); else l->was = l->data; // for "Put them back": there is no file it could come from again
    l->data = bare;
}
static u64 warned_of(const Composer *c);
static void go_up_anew(OutFile *f);
static int spot_of(const Look *l, const OutFile *f) {
    const bool out = l->is >= PHOTO_DETAILS && !l->leave;
    if (l->blind) return l->wanted && l->is == PHOTO_PLACE ? SPOT_STAYS : SPOT_NONE;
    if (l->is == PHOTO_NONE && l->data.n && (a_video(f) || a_photo(f)) && !str_istarts(compose_type_of(f->name), "image/svg")) return SPOT_UNSURE; // it calls itself one, and is of no kind that is known
    return out ? l->wanted ? SPOT_OUT : l->is == PHOTO_PLACE ? SPOT_TAKEN : SPOT_DETAILS : l->is == PHOTO_PLACE ? SPOT_STAYS : l->is == PHOTO_UNSURE ? SPOT_UNSURE : SPOT_NONE;
}
static void look_done(void *user) {
    Look *l = user;
    Composer *c = compose_by_num(l->num);
    OutFile *f = looked_at(c, l->spot);
    if (f && l->again) {
        f->spot = l->f.spot;
        if (f->data.n) {} // it was brought from the server meanwhile
        else if (!*l->err) {
            f->data = l->data, l->data = (Buf){0}, f->size = f->data.n, f->stamp = l->stamp;
            if (f->progress < 0) go_up_anew(f); // it was asked for from the server as well, for it is needed here: that answer comes too late
        }
        else if (f->blob || f->kept || mail_file_sealed(&c->d, (int)(f - c->d.files.v))) { // the server has it, or a copy of its own: that is what was attached, and the file is not that any more
            free(f->was), f->was = NULL;
            if (!f->blob) f->blob = f->kept, f->kept = NULL, f->blob_in = c->d.account, f->progress = 1, files_bring(c, (int)(f - c->d.files.v));
        } else free(f->error), f->error = xstrdup(l->err);
        if (f->blob) files_upload(c), compose_redraw(c); else changed(c);
    } else if (f && l->there && !*l->err && l->anew) { // what came with a letter goes without it, too
        const bool untouched = c->seen && c->seen == compose_state(c); // nobody has written anything: then it is no letter yet that would have to be kept
        const int spot = spot_of(l, f);
        buf_free(&f->data);
        f->data = l->data, l->data = (Buf){0}, f->size = f->data.n, f->sum = draft_sum(f), f->spot = spot;
        vec_push(&before, ((Before){.num = c->num, .at = f->data.p, .sum = f->sum, .data = l->was})), l->was = (Buf){0};
        go_up_anew(f);
        if (untouched) c->seen = compose_state(c), files_upload(c), compose_redraw(c); else changed(c);
    } else if (f && l->there) {
        f->spot = *l->err ? SPOT_UNSURE : spot_of(l, f); // without a line it is looked at again when there is one, or at Send: files_again
        if (!*l->err) f->size = l->data.n; // whatever the server said
        if (!f->blob) files_upload(c); // meanwhile it was brought here, and has waited for this
        compose_redraw(c);
    } else if (f) {
        if (*l->err) free(f->error), f->error = xstrdup(l->err), f->spot = l->wanted ? SPOT_WANTED : SPOT_LOOK; // and it is looked at when it is tried again, before it goes up
        else {
            const bool anew = l->was.n;
            const u64 others = warned_of(c);
            f->spot = spot_of(l, f);
            if (l->anew) free(f->kept), f->kept = NULL; // that one still says where
            free(f->sha), f->sha = NULL;
            if (l->path) free(f->was), f->was = f->path, f->path = NULL, f->stamp = l->stamp;
            buf_free(&f->data);
            f->data = l->data, l->data = (Buf){0};
            f->size = f->data.n, f->sum = draft_sum(f); // also of one that is empty: another one may lie there when it goes
            if (l->said && l->blind && (!others || others == c->place_asked)) c->place_asked = warned_of(c); // whoever puts them back knows; of another one that shows its place he may not
            if (anew) vec_push(&before, ((Before){.num = c->num, .at = f->data.p, .sum = f->sum, .data = l->was})), l->was = (Buf){0};
        }
        changed(c);
    }
    before_sweep();
    free(l->path), free(l->f.was), free(l->f.name), buf_free(&l->data), buf_free(&l->was), free(l);
}
static void there(const void *data, size_t n, const char *err, void *user) {
    Look *l = user;
    if (err) snprintf(l->err, sizeof l->err, "%s", *err ? err : "?"), look_done(l);
    else { if (data) buf_add(&l->data, data, n); work_post(look_run, look_done, l); }
}
static bool pressed_back; // while photos_view puts them back
static Look *look_at(const Composer *c, OutFile *f) {
    static int last = SPOT_BUSY;
    Look *l = xcalloc(1, sizeof *l);
    *l = (Look){.num = c->num, .said = pressed_back, .wanted = f->spot == SPOT_WANTED || f->spot == SPOT_AS_IT_IS, .blind = f->spot == SPOT_AS_IT_IS || !cfg.photo_place || c->redirect};
    if (f->spot == SPOT_WANTED) l->blind = false; // the person says so, whatever the settings say
    l->spot = f->spot = ++last;
    return l;
}
static bool on_the_server(Composer *c, int i) { // it came with the letter that is passed on, or with a draft that is opened again. Its name and its type are what others called it: only its bytes say what it is
    OutFile *f = &c->d.files.v[i];
    if (f->spot == SPOT_WANTED) { if (f->progress >= 0) files_bring(c, i); return true; } // its bytes are needed here
    if ((f->spot != SPOT_NOT_LOOKED && f->spot != SPOT_LOOK && f->spot != SPOT_BUSY) || !cfg.photo_place || c->redirect) return false; // what the server says of its size says nothing
    if (f->progress < 0) return true; // it is on its way here, and is looked at then
    Look *l = look_at(c, f);
    l->there = true, l->leave = signed_beside(c, f->name);
    mail_draft_blob(&c->d, i, there, l);
    return true;
}
bool photo_waits(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    if (f->spot > SPOT_BUSY) return true;
    if (f->error) return false;
    if (!f->path && f->was && !f->data.n && f->size) { // an open letter was restored
        const int spot = f->spot;
        Look *l = look_at(c, f);
        l->again = true;
        l->f = (OutFile){.was = xstrdup(f->was), .name = f->name ? xstrdup(f->name) : NULL, .sum = f->sum, .spot = spot, .size = f->size};
        work_post(look_run, look_done, l);
        return true;
    }
    if (f->blob) return on_the_server(c, i);
    if ((f->spot == SPOT_TAKEN || f->spot == SPOT_DETAILS) && f->was && signed_beside(c, f->name)) { photo_put_back(c, i); return true; } // the signature came after it
    const bool here = !f->path || f->data.n;
    const bool open = f->spot == SPOT_NOT_LOOKED || f->spot == SPOT_LOOK || f->spot == SPOT_BUSY;
    if (here && f->spot != SPOT_WANTED && f->spot != SPOT_AS_IT_IS && (!open || !cfg.photo_place || c->redirect || !f->data.n)) {
        if (open && f->data.n) f->spot = SPOT_NONE; // it goes as it is
        return false;
    }
    Look *l = look_at(c, f);
    l->leave = signed_beside(c, f->name);
    if (f->path) l->path = xstrdup(f->path), l->f.stamp = f->stamp; else buf_add(&l->data, f->data.p, f->data.n);
    f->progress = 0; // it counts as on its way: nothing is sent before
    work_post(look_run, look_done, l);
    return true;
}
static void go_up_anew(OutFile *f) { free(f->blob), f->blob = NULL, f->blob_in = 0, f->progress = 0; free(f->kept), f->kept = NULL; free(f->mark), f->mark = NULL; free(f->sha), f->sha = NULL; f->no = 0; } // other bytes: another file
bool photo_put_back(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    Before *b = before_of(c, f);
    struct stat st;
    if (f->was ? !draft_at_hand(f) || stat(f->was, &st) != 0 : !b || b->sum != draft_sum(f)) return false;
    if (f->was) buf_free(&f->data), free(f->path), f->path = f->was, f->was = NULL, f->size = (u64)st.st_size, f->sum = 0, f->spot = SPOT_AS_IT_IS; // read in once more
    else {
        buf_free(&f->data);
        f->data = b->data, f->size = f->data.n, f->sum = draft_sum(f), f->spot = f->spot == SPOT_DETAILS ? SPOT_NONE : SPOT_STAYS;
        vec_del(&before, (int)(b - before.v));
    }
    go_up_anew(f);
    changed(c);
    return true;
}

// ── What is said about it, under the files ──────────────────────
static int count(const Composer *c, int spot, bool *films) { int n = 0; for (int i = 0; i < c->d.files.n; i++) if (c->d.files.v[i].spot == spot) n++, *films |= a_video(&c->d.files.v[i]); return n; }
static bool is_out(const OutFile *f) { return f->spot == SPOT_TAKEN || f->spot == SPOT_OUT || f->spot == SPOT_DETAILS; }
static bool all_back(Composer *c) { // can it be put back? After the program was started again, one that was pasted cannot
    for (int i = 0; i < c->d.files.n; i++) if (is_out(&c->d.files.v[i]) && (c->d.files.v[i].was || before_of(c, &c->d.files.v[i]))) return true;
    return false;
}
typedef struct { const char *text, *answer; bool warns; int n; bool back; } Said; // back: the answer puts it back, though something else is wrong
static Said said(Composer *c) {
    bool shown = false, gone = false; // a video among them
    bool any = false;
    const int places = count(c, SPOT_TAKEN, &gone) + count(c, SPOT_OUT, &gone), taken = places + count(c, SPOT_DETAILS, &gone), stays = count(c, SPOT_STAYS, &shown), unsure = count(c, SPOT_UNSURE, &any);
    Said s = {0};
    if (stays) s = (Said){stays == 1 ? shown ? tr("One video shows where it was taken.") : tr("One photo shows where it was taken.")
        : arena_printf(&c->ui->frame, shown ? tr("%d photos and videos show where they were taken.") : tr("%d photos show where they were taken."), stays), tr("Remove the location"), true, stays};
    else if (taken && !places) s = (Said){taken == 1 ? gone ? tr("Details such as date and camera were left out of one video.") : tr("Details such as date and camera were left out of one photo.")
        : arena_printf(&c->ui->frame, gone ? tr("Details such as date and camera were left out of %d photos and videos.") : tr("Details such as date and camera were left out of %d photos."), taken), all_back(c) ? tr("Put them back") : NULL, false, taken};
    else if (taken) s = (Said){taken == 1 ? gone ? tr("One video goes without its location and camera details.") : tr("One photo goes without its location and camera details.")
        : arena_printf(&c->ui->frame, gone ? tr("%d photos and videos go without their location and camera details.") : tr("%d photos go without their location and camera details."), taken), all_back(c) ? tr("Put them back") : NULL, false, taken};
    if (!unsure) return s;
    const char *why = unsure == 1 ? tr("One file could not be checked for a location.") : arena_printf(&c->ui->frame, tr("%d files could not be checked for a location."), unsure);
    return (Said){s.n ? arena_printf(&c->ui->frame, "%s %s", s.text, why) : why, s.answer, true, s.n + unsure, !stays};
}
void photos_take_out(Composer *c) { // the person says so
    for (int i = 0; i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (f->spot != SPOT_STAYS) continue;
        f->spot = SPOT_WANTED;
        if (f->path && !f->data.n && f->blob && access(f->path, R_OK)) free(f->path), f->path = NULL; // gone where it was: the server has it
        if (f->path || f->data.n) go_up_anew(f);
    }
    changed(c);
}
static u64 warned_of(const Composer *c) { // which files, and why
    u64 h = 0;
    for (int i = 0; i < c->d.files.n; i++) if (c->d.files.v[i].spot == SPOT_STAYS || c->d.files.v[i].spot == SPOT_UNSURE) h = (h * 31 + (u64)c->d.files.v[i].spot) * 1099511628211u + hash_str(c->d.files.v[i].name ? c->d.files.v[i].name : "") + 1;
    return h;
}
const char *photos_untold(Composer *c, bool *can) { // the answer came after Send was pressed, or where nobody saw it: then it is a question, once. can: it can be taken out
    enum { READ = 1 }; // seconds for a line that has just come up
    const u64 h = warned_of(c);
    if (!h || c->redirect || c->place_asked == h || (c->place_shown == h && c->sent_press - c->place_since >= READ)) return NULL;
    c->place_asked = h;
    bool any = false;
    *can = count(c, SPOT_STAYS, &any) > 0;
    return said(c).text;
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
    if (c->place_shown != warned_of(c)) c->place_shown = warned_of(c), c->place_since = now_s();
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
    if (s.warns && !s.back) { photos_take_out(c); return; }
    int lost = 0;
    for (int i = 0; i < c->d.files.n; i++) if (is_out(&c->d.files.v[i])) pressed_back = true, lost += !photo_put_back(c, i), pressed_back = false;
    c->place_asked = warned_of(c); // whoever puts it back knows
    if (lost) ui_toast(ui, lost == 1 ? tr("One file is no longer where it was, so its details stay out.") : arena_printf(&ui->frame, tr("%d files are no longer where they were, so their details stay out."), lost), NULL, NULL, NULL);
}
