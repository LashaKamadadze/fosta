// A look at an attachment over the whole window: pictures, PDF, text and code,
// letters, events and contacts, with the way to the next one.
#include "app/reader.h"
#include "app/shell.h"
#include "base/loop.h"
#include "app/calendar.h"
#include "app/contacts.h"
#include <math.h>
#include <pthread.h>

typedef enum { KIND_WAIT, KIND_FAILED, KIND_OTHER, KIND_LOCKED, KIND_IMAGE, KIND_PDF, KIND_TEXT, KIND_PAGE, KIND_LETTER, KIND_EVENTS, KIND_PEOPLE } Kind;

// A PDF is read by the workers, one at a time, and goes when the last one is done
typedef struct { PdfForeign *pdf; Buf data; int refs, count; pthread_mutex_t lock; } Book;
typedef struct { Image *im; int width; bool asked, lost; const char *why; } BookPage;
typedef struct { char *url; Image *im; bool there; Moving move; Buf begin; } Picture;

static struct {
    bool open;
    int email, file;
    int go;                 // the file to show from the next frame on, plus 1: this frame has drawn what belongs to the old one
    u32 serial;
    Halt *halt;
    Kind kind;
    char error[256];
    Buf data;
    // Pictures
    Image *im;
    float zoom, x, y;       // 1: fitted; how far the middle was moved
    Moving move;
    // PDF
    Book *book;
    BookPage *pages;
    bool as_text, reading;  // reading: the words are on their way
    float aspect;           // of the first page, for those that are not there yet
    // Text and letters
    Doc *doc;
    Mime *mime;
    Email *mail;
    const char *why;        // it was lost: the sentence
    Lost lost;              // of the Doc, or of what was being decoded
    Plain *words;
    Vec(Picture) pics;
    float fit;
    bool looked;            // whether there is anything to be seen in it
    bool copying;           // the words to be copied are on their way
    double since;           // it is being read
    u64 fit_key;
    CalEvent **events;
    Contact **people;
    int n;
    bool unsure; void *rereading; char set[16]; // contacts whose character set is a guess: the person may choose another, and data has the file for that. rereading: the PeopleJob that does it
    ContactFile read_in;    // and those people ready to be brought in; people lies in it
    bool cut;               // the file holds more of them than are taken from one
    u64 look;               // theme and zoom the document was made for
} v;

// ── Loading ─────────────────────────────────────────────────────
static void book_release(Book *b) {
    if (!b || --b->refs) return;
    if (b->pdf) pdf_foreign_close(b->pdf);
    buf_free(&b->data);
    pthread_mutex_destroy(&b->lock);
    free(b);
}

static void clear(void) {
    halt_now(&v.halt);
    image_free(v.im);
    if (v.pages) for (int i = 0; i < v.book->count; i++) image_free(v.pages[i].im);
    free(v.pages);
    book_release(v.book);
    doc_free(v.doc);
    plain_free(v.words);
    email_free(v.mail);
    mime_free(v.mime);
    for (int i = 0; i < v.pics.n; i++) { image_free(v.pics.v[i].im); buf_free(&v.pics.v[i].begin); free(v.pics.v[i].url); }
    vec_free(&v.pics);
    for (int i = 0; v.events && i < v.n; i++) event_free(v.events[i]);
    free(v.events);
    contacts_read_free(&v.read_in); // the people lie in it
    buf_free(&v.data);
    u32 serial = v.serial;
    memset(&v, 0, sizeof v);
    v.serial = serial + 1;
    v.zoom = 1;
    v.aspect = 1.414f;
}

// url: a picture inside of the letter that is shown; NULL: the file itself
typedef struct { u32 serial; Buf data; Image *im; ImageGot got; Halt *halt; char *url; } DecodeJob;
static void decode_run(void *user) {
    DecodeJob *j = user;
    j->im = j->url ? halt_image(j->halt, &j->data, PIC_MOST, false, &j->got) : image_foreign(j->data.p, j->data.n, &(ImageAsk){.stop = &j->halt->on}, &j->got);
}
static void decode_done(void *user) {
    DecodeJob *j = user;
    if (v.open && v.serial == j->serial && !j->url) {
        v.im = j->im;
        v.move.rounds = j->got.rounds;
        v.kind = j->im ? KIND_IMAGE : KIND_OTHER;
        if (j->got.lost) v.lost = LOST_SAID;
        j->im = NULL;
    }
    for (int i = 0; j->url && v.serial == j->serial && i < v.pics.n; i++)
        if (str_eq(v.pics.v[i].url, j->url)) {
            v.pics.v[i].im = j->im;
            v.pics.v[i].move.rounds = j->got.rounds;
            v.pics.v[i].there = true;
            buf_free(&v.pics.v[i].begin);
            j->im = NULL;
            v.fit_key = 0;
            if (v.doc) doc_images_changed(v.doc);
        }
    image_free(j->im);
    halt_drop(j->halt);
    buf_free(&j->data);
    free(j->url);
    free(j);
    views_repaint();
}
static void decode(const void *p, size_t n, const char *url) {
    DecodeJob *j = xcalloc(1, sizeof *j);
    j->serial = v.serial;
    j->halt = halt_use(&v.halt);
    j->url = url ? xstrdup(url) : NULL;
    buf_add(&j->data, p, n);
    work_post(decode_run, decode_done, j);
}

static bool valid_utf8(const char *p, size_t n) {
    const char *s = p, *end = p + n;
    while (s < end) {
        const char *from = s;
        if (utf8_next(&s, end) == 0xFFFD && !(s - from == 3 && !memcmp(from, "\xEF\xBF\xBD", 3))) return false;
    }
    return true;
}

static void as_words(const char *p, size_t n, Kind kind) {
    size_t most = MIN(n, 2u << 20);
    v.kind = kind;
    if (memchr(p, 0, MIN(most, 4096))) { v.kind = KIND_OTHER; return; }
    if (valid_utf8(p, MIN(n, 1u << 16)) || !charset_to_utf8("windows-1252", p, most, &v.data)) buf_add(&v.data, p, most);
}

// A letter in a file is taken apart
// Whatever it is, its box died on it: as plain text one can still have it as it came
static void lost_words(const Buf *file) {
    v.kind = KIND_OTHER;
    if (file->n) as_words(file->p, file->n, KIND_TEXT); // unless it is no text
    v.lost = LOST_SAID;
}

typedef struct { u32 serial; Buf data; Mime *mime; Email *mail; bool partly; } LetterJob;
static void letter_run(void *user) {
    LetterJob *j = user;
    Buf plain = {0};
    const OutlookRead read = outlook_begins(j->data.p, j->data.n) ? outlook_foreign(j->data.p, j->data.n, NULL, NULL, &plain) : OUTLOOK_NOT;
    if (read != OUTLOOK_NOT) buf_free(&j->data), j->data = plain; // a .msg, as an ordinary letter
    else buf_free(&plain);
    j->partly = read == OUTLOOK_SOME;
    if (!outlook_begins(j->data.p, j->data.n)) j->mime = mime_foreign(j->data.p, j->data.n, &j->mail);
}
static void letter_done(void *user) {
    LetterJob *j = user;
    if (v.open && v.serial == j->serial) {
        v.mime = j->mime; v.mail = j->mail;
        v.kind = KIND_LETTER;
        if (!v.mail) lost_words(&j->data);
        else if (j->partly) ui_toast(app.ui, tr("Not everything in this file could be read. Something may be missing here."), NULL, NULL, NULL);
        if (v.mail && v.mail->html && html_hollow(v.mail->html, v.mail->text)) free(v.mail->html), v.mail->html = NULL;
    } else {
        email_free(j->mail);
        mime_free(j->mime);
    }
    buf_free(&j->data);
    free(j);
    views_repaint();
}

// So are contacts and events
typedef struct { u32 serial; bool dates, add; char asked[16], next[16]; Buf data; Contact **people; CalEvent **events; int n; VcardSet is; ContactFile file; bool cut; } PeopleJob; // is: of contacts, in which character set they were read. next: another set was chosen meanwhile, and that one counts. add: Add was pressed: they go into the contacts when those of the last set are here, whether or not the preview is still open
static void people_run(void *user) {
    PeopleJob *j = user;
    enum { SECONDS = 6 };
    char method[16];
    j->n = j->dates ? ics_foreign(j->data.p, j->data.n, &j->events, method, SECONDS) : vcard_foreign(j->data.p, j->data.n, &j->people, SECONDS);
    if (!j->dates) j->is = *vcard_set();
    j->cut = j->n > 0 && (j->dates ? *ics_cut() : j->is.cut);
    if (j->cut && !j->dates) j->file = (ContactFile){.v = j->people, .n = j->n}; // nobody of them comes in
    else if (!j->dates && j->n > 0) contacts_file_of(j->people, j->n, &j->file);
}
// As from a file: somebody who is known is not there twice, groups find their people, and very many come a little at a time
typedef struct { ContactFile f; char name[300]; } Adding; // name: who it is, where the names may not have stood there yet
static void added_all(void *user);
static void added_not(void *user);
static void added(void *user, bool stopped) {
    Adding *a = user;
    if (app.locked) { loop_timer(.5, stopped ? added_not : added_all, a); return; } // nothing changes, and nothing is said, behind the lock
    char err[256] = "", said[500] = "";
    int fresh, known;
    const int n = a->f.n;
    if (stopped) contacts_read_free(&a->f), snprintf(said, sizeof said, "%s", tr("Stopped. Nothing was changed."));
    else if (!contacts_import_read(&a->f, err)) snprintf(said, sizeof said, "%s", err);
    else {
        contacts_imported(&fresh, &known); // what is said is what was done
        size_t at = 0;
        if (fresh && *a->name && n == 1) at = (size_t)snprintf(said, sizeof said, tr("Added %s to your contacts"), a->name);
        else if (fresh && !*a->name) at = (size_t)snprintf(said, sizeof said, "%s", tr("Added to the contacts"));
        else if (fresh) at = (size_t)snprintf(said, sizeof said, fresh == 1 ? tr("Imported 1 contact") : tr("Added %d contacts"), fresh);
        else if (!known) snprintf(said, sizeof said, "%s", tr("Imported groups of contacts"));
        if (known && at < sizeof said - 2) {
            if (at) at += (size_t)snprintf(said + at, sizeof said - at, ", ");
            snprintf(said + at, sizeof said - at, known == 1 ? tr("1 was there already") : tr("%d were there already"), known);
        }
    }
    free(a);
    if (app.ui) ui_toast(app.ui, said, NULL, NULL, NULL);
}
static void added_all(void *user) { added(user, false); }
static void added_not(void *user) { added(user, true); }
static void people_add(ContactFile *f, const char *name, const char *path) { // takes them, and leaves nobody. path: what the file is called
    Adding *a = xcalloc(1, sizeof *a);
    ContactFile *one = &a->f;
    a->f = *f, *f = (ContactFile){0};
    snprintf(a->name, sizeof a->name, "%s", name ? name : "");
    if (contacts_import_files(&one, &path, 1, added, a)) long_shown(); else added(a, false);
}
static const char *file_called(void) { const Attachment *a = file_get(v.email, v.file); const char *dir = a && a->name ? strrchr(a->name, '/') : NULL; return dir ? dir + 1 : a && a->name ? a->name : ""; } // no path: nothing on the disk is meant
static void people_done(void *user);
static void people_again(PeopleJob *of, const char *set, const Buf *file) { // in another set of characters. of: the job before it, which hands on what is wanted
    PeopleJob *j = xcalloc(1, sizeof *j);
    const char *line = of ? memchr(of->data.p, '\n', of->data.n) : NULL; // the set stands before the file
    j->serial = of ? of->serial : v.serial, j->add = of && of->add;
    buf_fmt(&j->data, VCARD_AS ":%s\r\n", set), snprintf(j->asked, sizeof j->asked, "%s", set);
    if (of) buf_add(&j->data, line + 1, of->data.n - (size_t)(line + 1 - of->data.p)); else buf_add(&j->data, file->p, file->n);
    if (v.open && v.serial == j->serial) v.rereading = j;
    work_post(people_run, people_done, j);
}
static void people_done(void *user) {
    PeopleJob *j = user;
    const bool here = v.open && v.serial == j->serial;
    if (*j->next || j->add) {
        if (here) v.rereading = NULL;
        if (*j->next) people_again(j, j->next, NULL);
        else if (j->n > 0) { // who it was is said, for these names may not have stood there yet
            char name[300];
            snprintf(name, sizeof name, "%s", j->people[0]->name && *j->people[0]->name ? j->people[0]->name : j->people[0]->emails.n ? j->people[0]->emails.v[0].value : "?");
            if (j->cut) { if (app.ui) ui_toast(app.ui, arena_printf(&app.ui->frame, tr("There are more than %d contacts in this file. Nothing was imported. Split it into smaller files."), VCARD_MOST), NULL, NULL, NULL); } else people_add(&j->file, name, here ? file_called() : ""), j->people = NULL, j->n = 0;
            if (here) v.open = false;
        } else if (app.ui) ui_toast(app.ui, tr("The contacts could not be read in this character set, so nothing was added."), NULL, NULL, NULL);
        contacts_read_free(&j->file), buf_free(&j->data), free(j);
        views_repaint();
        return;
    }
    if (v.open && v.serial == j->serial && !(v.rereading && j->n <= 0)) { // else what is shown stays
        contacts_read_free(&v.read_in); // read once more, in another set
        v.people = j->people; v.events = j->events; v.n = MAX(j->n, 0), v.read_in = j->file, v.cut = j->cut;
        v.rereading = NULL;
        if (!j->dates && !v.unsure && !j->is.sure && v.n > 0) v.unsure = true, buf_add(&v.data, j->data.p, j->data.n);
        memcpy(v.set, j->is.set, sizeof v.set);
        if (v.n > 0) v.kind = j->dates ? KIND_EVENTS : KIND_PEOPLE;
        else if (j->n < 0) lost_words(&j->data);
        else as_words(j->data.p, j->data.n, KIND_TEXT);
    } else {
        for (int i = 0; i < j->n && j->dates; i++) event_free(j->events[i]);
        contacts_read_free(&j->file);
        free(j->events);
        if (here && v.rereading && app.ui) ui_toast(app.ui, tr("The contacts could not be read in this character set."), NULL, NULL, NULL); // the names that stand there stay, and the set that they are in
        if (v.serial == j->serial) v.rereading = NULL;
    }
    buf_free(&j->data);
    free(j);
    views_repaint();
}

typedef struct { Book *book; u32 serial; int page, width; Image *im; Halt *halt; bool words, lost; Buf text; } PageJob;
static void page_run(void *user) {
    PageJob *j = user;
    pthread_mutex_lock(&j->book->lock);
    image_cancel(&j->halt->on);
    if (!j->book->pdf) {
        j->book->pdf = pdf_foreign_open(j->book->data.p, j->book->data.n);
        j->lost = pdf_foreign_lost();
        j->book->count = j->book->pdf ? pdf_foreign_pages(j->book->pdf) : 0;
    }
    if (j->words)
        for (int i = 0; i < j->book->count && !j->lost && j->text.n < 1u << 20 && !__atomic_load_n(&j->halt->on, __ATOMIC_RELAXED); i++) {
            if (i) buf_str(&j->text, "\n\n");
            pdf_foreign_text(j->book->pdf, i, &j->text);
            j->lost = pdf_foreign_lost();
        }
    else if (j->page >= 0 && j->page < j->book->count) j->im = pdf_foreign_render(j->book->pdf, j->page, j->width), j->lost = pdf_foreign_lost();
    image_cancel(NULL);
    pthread_mutex_unlock(&j->book->lock);
}
static void page_done(void *user) {
    PageJob *j = user;
    if (v.open && v.serial == j->serial) {
        if (j->words) {
            buf_free(&v.data);
            v.data = j->text;
            j->text = (Buf){0};
            v.reading = false;
            doc_free(v.doc);
            v.doc = NULL;
            if (j->lost) v.lost = LOST_SAID;
        } else if (j->page < 0) { // it was only opened
            if (j->book->count > 0) {
                v.kind = KIND_PDF;
                v.pages = xcalloc((size_t)j->book->count, sizeof *v.pages);
            } else v.kind = !j->book->pdf && memmem(j->book->data.p, j->book->data.n, "/Encrypt", 8) ? KIND_LOCKED : KIND_OTHER;
            if (j->lost && v.kind != KIND_PDF) v.kind = KIND_OTHER, v.lost = LOST_SAID;
        } else if (v.pages) {
            BookPage *p = &v.pages[j->page];
            p->asked = false;
            p->width = j->width;
            p->lost = j->lost;
            p->why = lost_why(tr("Something on this page stopped Fosta from showing it."));
            image_free(p->im);
            p->im = j->im;
            if (j->im && j->im->w > 0 && j->page == 0) v.aspect = (float)j->im->h / (float)j->im->w;
            j->im = NULL;
        }
    }
    image_free(j->im);
    buf_free(&j->text);
    halt_drop(j->halt);
    book_release(j->book);
    free(j);
    views_repaint();
}
static void page_ask(int page, int width, bool words) {
    PageJob *j = xcalloc(1, sizeof *j);
    j->halt = halt_use(&v.halt);
    j->words = words;
    j->book = v.book; j->serial = v.serial; j->page = page; j->width = width;
    v.book->refs++;
    work_post(page_run, page_done, j);
}

static bool texty(const char *type, const char *name) {
    static const char *const ends[] = {".txt", ".md", ".log", ".csv", ".c", ".h", ".cpp", ".hpp", ".rs", ".go", ".py", ".js", ".ts", ".json", ".xml", ".yml", ".yaml",
                                       ".toml", ".ini", ".conf", ".sh", ".html", ".css", ".sql", ".patch", ".diff", ".nix", ".java", ".kt", ".tex", ".srt", ".asc"};
    if (type && (str_istarts(type, "text/") || str_ifind(type, "json") || str_ifind(type, "xml") || str_ifind(type, "javascript"))) return !str_ifind(type, "officedocument");
    const char *dot = name ? strrchr(name, '.') : NULL;
    for (int i = 0; dot && i < COUNT(ends); i++) if (str_ieq(dot, ends[i])) return true;
    return false;
}

static void loaded(const void *data, size_t n, const char *err, void *user) {
    if (!v.open || v.serial != (u32)(uintptr_t)user) return;
    views_repaint();
    if (err || !data) {
        v.kind = KIND_FAILED;
        snprintf(v.error, sizeof v.error, "%s", err ? err : "");
        return;
    }
    const Attachment *a = file_get(v.email, v.file);
    const char *type = a && a->type ? a->type : "", *name = a && a->name ? a->name : "";
    v.kind = KIND_OTHER;
    bool dates = str_ieq(type, "text/calendar") || str_ends(name, ".ics");
    if (str_istarts(type, "image/") || (!*type || str_ieq(type, "application/octet-stream") ? file_icon(type, name) == IC_FILE_IMAGE : false)) {
        v.kind = KIND_WAIT;
        decode(data, n, NULL);
    } else if (n > 5 && !memcmp(data, "%PDF-", 5)) {
        v.book = xcalloc(1, sizeof *v.book);
        v.book->refs = 1;
        pthread_mutex_init(&v.book->lock, NULL);
        buf_add(&v.book->data, data, n);
        v.kind = KIND_WAIT;
        page_ask(-1, 0, false);
    } else if (str_ieq(type, "message/rfc822") || str_ends(name, ".eml") || (outlook_begins(data, n) && mail_held(type, name, data, n) == HOLDS_MSG)) {
        LetterJob *j = xcalloc(1, sizeof *j);
        j->serial = v.serial;
        buf_add(&j->data, data, n);
        v.kind = KIND_WAIT;
        work_post(letter_run, letter_done, j);
    } else if (dates || str_istarts(type, "text/vcard") || str_istarts(type, "text/x-vcard") || str_ends(name, ".vcf")) {
        PeopleJob *j = xcalloc(1, sizeof *j);
        j->dates = dates;
        j->serial = v.serial;
        buf_add(&j->data, data, n);
        v.kind = KIND_WAIT;
        work_post(people_run, people_done, j);
    } else if (str_ieq(type, "text/html") || str_ends(name, ".html") || str_ends(name, ".htm")) v.kind = KIND_PAGE; // safe here: nothing runs, nothing is fetched
    else if (texty(type, name)) v.kind = KIND_TEXT;
    if (v.kind == KIND_TEXT || v.kind == KIND_PAGE) as_words(data, n, v.kind);
}

static void show(int email, int file) {
    clear();
    v.open = true;
    v.email = email;
    v.file = file;
    file_data(email, file, loaded, (void *)(uintptr_t)v.serial);
    ui_repaint(app.ui);
}

void preview_open(int email, int attachment) {
    if (file_get(email, attachment)) show(email, attachment);
}

// ── Pictures ────────────────────────────────────────────────────

static float fitted(Rect r) { return MIN(1, MIN(r.w / (float)v.im->w, r.h / (float)v.im->h)); }

// Zooms about a point of the window, so that what is under it stays there
static void zoom_at(Rect r, float to, float px, float py) {
    float most = MAX(8, 4 / fitted(r));
    to = CLAMP(to, 1, most);
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2, k = to / v.zoom;
    v.x = (px - cx) - ((px - cx) - v.x) * k;
    v.y = (py - cy) - ((py - cy) - v.y) * k;
    v.zoom = to;
}

static void picture(UI *ui, Rect r) {
    const Theme *t = ui->t;
    float dx, dy;
    if (ui_wheel(ui, r, &dx, &dy) && dy != 0) zoom_at(r, v.zoom * powf(1.0022f, -dy), ui->mx, ui->my);
    const float larger = ui_zoom(ui, ID("picture zoom"), r);
    if (larger != 1) zoom_at(r, v.zoom * larger, ui->mx, ui->my);
    Hit h = ui_hit(ui, ID("picture"), r);
    if (h.held || h.dragging) {
        static float px, py;
        if (h.pressed) px = ui->mx, py = ui->my;
        v.x += ui->mx - px; v.y += ui->my - py;
        px = ui->mx; py = ui->my;
        ui_track(ui);
    }
    if (h.double_clicked) {
        if (v.zoom > 1.01f) { v.zoom = 1; v.x = v.y = 0; }
        else zoom_at(r, MAX(2, 1 / fitted(r)), ui->mx, ui->my);
    }
    if (ui_shortcut(ui, "+") || ui_shortcut(ui, "=") || ui_shortcut(ui, "ctrl+=")) zoom_at(r, v.zoom * 1.25f, r.x + r.w / 2, r.y + r.h / 2);
    if (ui_shortcut(ui, "-") || ui_shortcut(ui, "ctrl+-")) zoom_at(r, v.zoom / 1.25f, r.x + r.w / 2, r.y + r.h / 2);
    if (ui_shortcut(ui, "0") || ui_shortcut(ui, "ctrl+0")) { v.zoom = 1; v.x = v.y = 0; }

    float k = fitted(r) * v.zoom, w = (float)v.im->w * k, ph = (float)v.im->h * k;
    float mx = MAX(0, (w - r.w) / 2), my = MAX(0, (ph - r.h) / 2);
    v.x = CLAMP(v.x, -mx, mx);
    v.y = CLAMP(v.y, -my, my);
    if (h.hover) ui_cursor(ui, mx > 0 || my > 0 ? h.held ? CUR_GRABBING : CUR_GRAB : CUR_DEFAULT);
    Rect at = rect(r.x + (r.w - w) / 2 + v.x, r.y + (r.h - ph) / 2 + v.y, w, ph);
    if (v.zoom <= 1.001f) at.x = roundf(at.x), at.y = roundf(at.y);
    ui_push_clip(ui, r, 0);
    if (!v.im->opaque) dl_rect(ui->d, at, t->dark ? 0xFFB9C2CC : 0xFFFFFFFF, 0); // so that black line drawings stay readable
    dl_image(ui->d, v.im, image_moves(ui, v.im, &v.move), at, 0, 1);
    ui_pop_clip(ui);
}

static void zoom_keys(UI *ui, Rect r, float least, float most) {
    v.zoom *= ui_zoom(ui, ID("page zoom"), r);
    if (ui_shortcut(ui, "+") || ui_shortcut(ui, "=") || ui_shortcut(ui, "ctrl+=")) v.zoom *= 1.2f;
    if (ui_shortcut(ui, "-") || ui_shortcut(ui, "ctrl+-")) v.zoom /= 1.2f;
    if (ui_shortcut(ui, "0") || ui_shortcut(ui, "ctrl+0")) v.zoom = 1;
    v.zoom = CLAMP(v.zoom, least, most);
}

// ── PDF ─────────────────────────────────────────────────────────
static void book_view(UI *ui, Rect r) {
    zoom_keys(ui, r, 0.4f, 4);
    int n = v.book->count;
    float w = floorf(MIN(r.w - 2 * (r.w < 640 ? 12 : 72), 820) * v.zoom), y = 16;
    float *top = arena_alloc(&ui->frame, (size_t)(n + 1) * sizeof *top);
    for (int i = 0; i < n; i++) {
        const Image *im = v.pages[i].im;
        top[i] = y;
        y += roundf(w * (im && im->w ? (float)im->h / (float)im->w : v.aspect)) + 16;
    }
    top[n] = y;
    Id id = ID("pages %u", v.serial);
    Scroll s = ui_scroll_begin(ui, id, r, y);
    float offset = *s.offset;
    int px = (int)CLAMP(w * dl_scale(ui->d), 64, 4000), on = 0;
    for (int i = 0; i < n; i++) {
        BookPage *p = &v.pages[i];
        float h = top[i + 1] - top[i] - 16;
        bool seen = top[i] < offset + r.h && top[i] + h > offset, near = top[i] < offset + 2 * r.h && top[i] + h > offset - r.h;
        if (!near) { image_free(p->im); p->im = NULL; p->width = 0; continue; }
        if (p->width != px && !p->asked && !p->lost) { p->asked = true; page_ask(i, px, false); }
        if (!seen) continue;
        if (top[i] <= offset + r.h / 2) on = i;
        Rect at = rect(roundf(r.x + (r.w - w) / 2), roundf(r.y + top[i] - offset), w, h);
        dl_shadow(ui->d, at, 2, 16, 4, ui->t->shadow);
        dl_rect(ui->d, at, p->lost ? ui->t->sheet : 0xFFFFFFFF, 2);
        if (p->lost) { // only this one: the others have a new box
            const char *say = p->why;
            float lw = at.w - 48, lh = lost_height(ui, say, lw, false);
            ui_push_id(ui, ID("lost page %d", i));
            if (lost_view(ui, rect(at.x + 24, roundf(at.y + (at.h - lh) / 2), lw, lh), say, false, true)) p->lost = false, p->width = 0, ui_repaint(ui);
            ui_pop_id(ui);
        } else if (p->im) dl_image(ui->d, p->im, 0, at, 2, 1);
        else ui_spinner(ui, at.x + at.w / 2, at.y + MIN(at.h / 2, 160), 10, 0xFF50677F);
        ui_access(ui, ID("page %d", i), at, "image", arena_printf(&ui->frame, tr("Page %d of %d"), i + 1, n), NULL);
    }
    ui_scroll_end(ui, &s);
    if (n > 1) {
        const char *where = arena_printf(&ui->frame, tr("Page %d of %d"), on + 1, n);
        float tw = text_width_l(ui->d, ui_type(ui, T_SMALL), where, -1) + 24;
        Rect chip = rect(roundf(r.x + (r.w - tw) / 2), r.y + r.h - 40, tw, 28);
        dl_shadow(ui->d, chip, 6, 12, 3, ui->t->shadow);
        dl_rect(ui->d, chip, ui->t->raised, 6);
        ui_text(ui, chip, T_SMALL, ui->t->text, 0, where);
    }
    float page = r.h - 64, to = offset;
    if (ui_key(ui, KEY_SPACE, 0) || ui_key(ui, KEY_PGDN, 0)) to += page;
    if (ui_key(ui, KEY_SPACE, MOD_SHIFT) || ui_key(ui, KEY_PGUP, 0)) to -= page;
    if (ui_key(ui, KEY_DOWN, 0)) to += 64;
    if (ui_key(ui, KEY_UP, 0)) to -= 64;
    if (to != offset) ui_scroll_to(ui, id, CLAMP(to, 0, MAX(0, y - r.h)), r.h);
}

// ── Text and letters ────────────────────────────────────────────
static const Image *letter_picture(const char *url, bool *pending, bool *blocked, void *user) {
    (void)user;
    if (!url) return NULL;
    bool data = str_istarts(url, "data:");
    if (!data && (!v.mail || !str_istarts(url, "cid:"))) { *blocked = str_istarts(url, "http"); return NULL; }
    for (int i = 0; i < v.pics.n; i++) if (str_eq(v.pics.v[i].url, url)) { *pending = !v.pics.v[i].there; return v.pics.v[i].im; }
    vec_push(&v.pics, ((Picture){.url = xstrdup(url)}));
    if (data) {
        Buf b = {0};
        data_url_bytes(url, &b);
        decode(b.p ? b.p : "", b.n, url);
        pic_begins(&v.pics.v[v.pics.n - 1].begin, b.p, b.n);
        buf_free(&b);
        *pending = true;
        return NULL;
    }
    for (int i = 0; i < v.mail->files.n; i++) {
        const Attachment *a = &v.mail->files.v[i];
        const char *c = a->cid && *a->cid == '<' ? a->cid + 1 : a->cid;
        const Mime *m = c && !strncasecmp(c, url + 4, strcspn(c, ">")) && a->blob && str_starts(a->blob, "part:") ? mime_part(v.mime, atoi(a->blob + 5)) : NULL;
        if (!m) continue;
        decode(m->body.p, m->body.n, url);
        pic_begins(&v.pics.v[v.pics.n - 1].begin, m->body.p, m->body.n);
        *pending = true;
        return NULL;
    }
    v.pics.v[v.pics.n - 1].there = true; // nothing to wait for
    return NULL;
}

static void letter_begin(const char *url, DocBegin *b, void *user) {
    (void)user;
    for (int i = 0; i < v.pics.n; i++) if (str_eq(v.pics.v[i].url, url)) b->p = v.pics.v[i].begin.p, b->n = v.pics.v[i].begin.n, b->most = PIC_MOST;
}
static int letter_frame(const Image *im, void *user) {
    (void)user;
    for (int i = 0; i < v.pics.n; i++) if (v.pics.v[i].im == im) return image_moves(app.ui, im, &v.pics.v[i].move);
    return 0;
}

static void doc_news(void *user) { (void)user; views_repaint(); }
static void make_doc(UI *ui) {
    if (v.lost) return;
    const Theme *t = ui->t;
    u64 look = (u64)t->dark + 2 + (u64)(ui_type(ui, T_READ).size * 64) * 4 + v.as_text * 2 + ((u64)t->find << 32);
    if (v.doc && look == v.look) return;
    doc_free(v.doc);
    v.look = look;
    DocOptions o = {.image = letter_picture, .begin = letter_begin, .frame = letter_frame, .news = doc_news, .dark = t->dark, .text = t->text, .link = t->link, .quote = t->text2, .sheet = t->sheet,
                    .select = with_alpha(t->link, 0.28f), .find = t->find, .clean_links = cfg.clean_links,
                    .body = ui_type(ui, v.kind == KIND_TEXT ? T_MONO : T_READ)};
    v.fit_key = 0;
    if (v.kind == KIND_PAGE) v.doc = doc_html(v.data.p ? v.data.p : "", v.data.n, &o);
    else if (v.kind == KIND_LETTER && v.mail->html) v.doc = doc_html(v.mail->html, strlen(v.mail->html), &o);
    else if (v.kind == KIND_LETTER) v.doc = doc_text(v.mail->text ? v.mail->text : "", v.mail->text ? strlen(v.mail->text) : 0, v.mail->flowed, &o);
    else v.doc = v.book ? doc_text(v.data.p ? v.data.p : "", v.data.n, false, &o) : doc_lines(v.data.p ? v.data.p : "", v.data.n, &o); // the words of a PDF are put together again
}

// The box died on it: a sentence instead, and what can still be done
static void lost_page(UI *ui, Rect r) {
    if (!v.why) v.why = lost_why(tr("Something in this file stopped Fosta from showing it."));
    const char *say = v.why;
    bool words = !v.book && (v.kind == KIND_TEXT || v.kind == KIND_PAGE || v.kind == KIND_LETTER);
    float w = MIN(ceilf(text_width_l(ui->d, ui_type(ui, T_BODY_BOLD), say, -1)) + 1, r.w - 48), h = lost_height(ui, say, w, words);
    if (!words) w = MAX(w, ui_button_width(ui, IC_REFRESH, tr("Try again"), 0));
    LostSay what = lost_view(ui, rect(roundf(r.x + (r.w - w) / 2), roundf(r.y + (r.h - h) / 2), w, h), say, words, true);
    if (what == LOST_AGAIN) v.go = v.file + 1;
    if (what == LOST_PLAIN) {
        v.lost = LOST_WORDS;
        Buf b = {0};
        if (v.kind == KIND_PAGE) html_words(v.data.p ? v.data.p : "", v.data.n, &b);
        v.words = v.kind == KIND_LETTER ? plain_of(v.mail) : v.kind == KIND_PAGE ? plain_new(b.p ? b.p : "", b.n) : plain_new(v.data.p ? v.data.p : "", v.data.n);
        buf_free(&b);
    }
    if (what) ui_repaint(ui);
}

// A letter in a file may have files of its own. They are not opened from here, but nobody shall think that there are none
static const char *files_of(UI *ui, const Email *e) {
    Buf b = {0};
    for (int i = 0; e && i < e->files.n && b.n < 1000; i++) {
        if (!file_shown(e, i)) continue;
        char name[256], size[32];
        file_safe_name(name, sizeof name, e->files.v[i].name);
        size_text(size, sizeof size, e->files.v[i].size);
        buf_fmt(&b, "%s%s (%s)", b.n ? ", " : "", name, size);
    }
    const char *all = b.n ? arena_printf(&ui->frame, "%s %s", tr("Attachments:"), b.p) : NULL;
    buf_free(&b);
    return all;
}

static void sheet_view(UI *ui, Rect r) {
    const Theme *t = ui->t;
    bool letter = v.kind == KIND_LETTER;
    float w = MIN(r.w - 2 * (r.w < 640 ? 12 : 72), letter ? 760 : v.kind == KIND_PAGE ? 1040 : 920), pad = letter_pad(w), head = 0;
    TextStyle title = ui_type(ui, T_HERO);
    char subject[600] = "", to[300] = "", when[80] = "";
    if (letter) {
        subject_text(v.mail, subject, sizeof subject);
        recipients_short(v.mail, to, sizeof to);
        time_long(when, sizeof when, v.mail->sent ? v.mail->sent : v.mail->date);
        head = dl_paragraph(NULL, title, rect(0, 0, w - 2 * pad - 112, 0), 35, 4, 0, subject, -1) + 16 + 64 + 24;
        head = MAX(head, 122);
    }
    zoom_keys(ui, r, 0.5f, 3);
    make_doc(ui);
    float inner = w - 2 * pad, h = v.words ? plain_height(ui, v.words, inner) : v.kind == KIND_TEXT ? doc_layout(v.doc, inner, v.zoom) : doc_fit(v.doc, inner, inner, v.zoom, (u64)(uintptr_t)v.doc, &v.fit_key, &v.fit);
    if (v.doc && doc_lost(v.doc)) {
        doc_free(v.doc);
        v.doc = NULL;
        v.lost = LOST_SAID;
        lost_page(ui, r);
        return;
    }
    if (letter && v.doc && v.mail->html && !v.looked) {
        int empty = v.pics.n ? 0 : letter_empty(v.doc, v.mail->text);
        v.looked = empty >= 0;
        if (empty > 0) { // its words are only in the other part
            free(v.mail->html);
            v.mail->html = NULL;
            doc_free(v.doc);
            v.doc = NULL;
            sheet_view(ui, r);
            return;
        }
    }
    if (h <= 0 && v.doc && doc_waits(v.doc)) {
        if (!v.since) v.since = ui->now;
        if (ui->now - v.since >= 0.3) ui_spinner(ui, r.x + r.w / 2, r.y + r.h / 2, 12, t->text3); else ui_repaint_in(ui, 0.3);
        return;
    }
    v.since = 0;
    const char *with = letter ? files_of(ui, v.mail) : NULL;
    TextStyle small_ = ui_type(ui, T_SMALL);
    float line = MAX(18, ceilf(small_.size * 1.5f)), files = with ? dl_paragraph(NULL, small_, rect(0, 0, inner, 0), line, 0, 0, with, -1) + 16 : 0;
    float total = 16 + pad + head + h + files + pad + 24;
    Id id = ID("sheet %u", v.serial);
    Scroll s = ui_scroll_begin(ui, id, r, total);
    Rect at = rect(roundf(r.x + (r.w - w) / 2), roundf(r.y + 16 - *s.offset), w, MAX(total - 40, r.h - 40));
    dl_rect(ui->d, at, t->sheet, 10);
    if (!t->dark) dl_border(ui->d, at, t->line, 10, 1);
    float x = at.x + pad, y = at.y + pad;
    if (letter) {
        static const Addr nobody = {"", ""};
        const Addr *from = v.mail->from.n ? &v.mail->from.v[0] : &nobody;
        float th = dl_paragraph(ui->d, title, rect(x, y - 4, inner - 112, 0), 35, 4, t->text, subject, -1);
        ui_text(ui, rect(x, y + th + 16, inner - 112, 24), T_HEAD, t->text, -1, from->name && *from->name ? from->name : address_fit(ui, ui_type(ui, T_HEAD), from->email, inner - 112));
        TextStyle small = ui_type(ui, T_SMALL);
        float rest = inner - 112 - text_width_l(ui->d, small, ", ", -1);
        if (text_width_l(ui->d, small, to, -1) + text_width_l(ui->d, small, when, -1) > rest) time_exact(when, sizeof when, v.mail->sent ? v.mail->sent : v.mail->date);
        ui_textf(ui, rect(x, y + th + 40, inner - 112, 20), T_SMALL, t->text2, -1, "%s, %s", to, when);
        letter_stamp(ui, rect(at.x + w - 24 - 88, at.y + 24, 88, 106), v.mail, 1);
        ui_access(ui, ID("sheet letter"), at, "article", from->name && *from->name ? from->name : from->email, v.mail->preview);
        ui_access(ui, ID("sheet subject"), rect(x, y - 4, inner - 112, th), "heading", subject, NULL);
        ui_access(ui, ID("sheet when"), rect(x, y + th + 40, inner - 112, 20), "label", arena_printf(&ui->frame, "%s, %s", to, when), NULL);
    }
    Rect text = rect(x, y + head, inner, h);
    if (with) {
        dl_paragraph(ui->d, small_, rect(x, text.y + h + 16, inner, 0), line, 0, t->text2, with, -1);
        ui_access(ui, ID("with files"), rect(x, text.y + h + 16, inner, files - 16), "label", with, NULL);
    }
    if (v.words) {
        plain_view(ui, ID("sheet plain"), v.words, text, false);
        ui_scroll_end(ui, &s);
        return;
    }
    Hit hit = ui_hit(ui, ID("sheet text"), rect_and(text, r));
    DocHit on = {0};
    bool link = hit.hover && doc_hit(v.doc, ui->mx - text.x, ui->my - text.y, &on) && on.href;
    if (hit.hover) { ui_cursor(ui, link && !hit.dragging ? CUR_POINTER : CUR_TEXT); ui_track(ui); }
    if (hit.pressed) doc_select_start(v.doc, ui->mx - text.x, ui->my - text.y, hit.clicks);
    else if (hit.held && hit.dragging) doc_select_to(v.doc, ui->mx - text.x, ui->my - text.y);
    if (hit.clicked && link) reader_follow(&on);
    v.copying |= doc_has_selection(v.doc) && ui_shortcut(ui, "ctrl+c");
    if (v.copying) {
        Buf b = {0};
        doc_selection_text(v.doc, &b);
        Buf html = {0};
        if (v.kind != KIND_TEXT) doc_selection_clip(v.doc, &html);
        ClipItem items[] = {{"text/html", html.p ? html.p : "", html.n}, {"text/plain;charset=utf-8", b.p ? b.p : "", b.n}, {"text/plain", b.p ? b.p : "", b.n}};
        v.copying = doc_waits(v.doc);
        if (v.copying) (void)0; // when there is news
        else if (html.n) clip_set(items, 3);
        else if (b.n) clip_set(items + 1, 2);
        buf_free(&b);
        buf_free(&html);
    }
    if (ui_shortcut(ui, "ctrl+a")) doc_select_all(v.doc);
    dl_push_clip(ui->d, rect_and(rect(text.x - 8, text.y - 4, text.w + 16, text.h + 8), r), 0);
    doc_draw(v.doc, ui->d, text.x, text.y, rect_and(text, r));
    dl_pop_clip(ui->d);
    if (hit.clicked && on.quote_toggle) { doc_toggle_quote(v.doc); ui_repaint(ui); } // after it was drawn: until the next frame it has no places
    ui_scroll_end(ui, &s);
}

// ── Events and contacts ─────────────────────────────────────────
static void cards_view(UI *ui, Rect r) {
    const Theme *t = ui->t;
    float w = MIN(r.w - 32, 520), gap = 16, total = 16;
    bool events = v.kind == KIND_EVENTS;
    int n = MIN(v.n, 200);
    for (int i = 0; i < n; i++) total += (events ? event_card_height(v.events[i], false, w - 40) + 40 : 40 + 72 + 22 * (float)(MIN(v.people[i]->emails.n, 6) + MIN(v.people[i]->phones.n, 6))) + gap;
    // Said before there is anything to press: the calendar and the contacts lie on the server, and an answer goes out as an ordinary letter (436)
    const char *leaves = !letter_opened(v.email) ? NULL : events ? tr("This came encrypted. If you answer it or add it to the calendar, it leaves the encryption: the mail servers can read it.")
                                                                : tr("This came encrypted. If you add it to the contacts, it leaves the encryption: the mail server can read it.");
    if (v.cut) leaves = arena_printf(&ui->frame, events ? tr("There are more than %d events in this file. Nothing was imported. Split it into smaller files.") : // and there is nothing to press, as with a file
                                                         tr("There are more than %d contacts in this file. Nothing was imported. Split it into smaller files."), events ? ICS_MOST : VCARD_MOST);
    TextStyle st = ui_type(ui, T_BODY);
    float said = leaves ? dl_paragraph(NULL, st, rect(0, 0, w - 28, 0), MAX(20, ceilf(st.size * 1.45f)), 0, 0, leaves, -1) + 16 : 0;
    const Email *of = v.unsure ? email_get(v.email) : NULL;
    const char *guess = !v.unsure ? NULL : contacts_set_said(ui, of && v.file < of->files.n && of->files.v[v.file].name ? of->files.v[v.file].name : "vcf");
    const float guess_h = guess ? dl_paragraph(NULL, st, rect(0, 0, w, 0), ui_line(ui, 20), 0, 0, guess, -1) : 0;
    total += 64 + said + (guess ? guess_h + 8 + 32 + 20 : 0);
    Scroll s = ui_scroll_begin(ui, ID("cards %u", v.serial), r, total);
    float x = roundf(r.x + (r.w - w) / 2), y = r.y + 16 - *s.offset;
    if (leaves) {
        dl_icon(ui->d, IC_WARNING, x, y + 2, 16, t->warn);
        dl_paragraph(ui->d, st, rect(x + 28, y, w - 28, 0), MAX(20, ceilf(st.size * 1.45f)), 0, t->text, leaves, -1);
        ui_access(ui, ID("leaves"), rect(x, y, w, said - 16), "status", leaves, NULL);
        y += said;
    }
    if (guess) {
        dl_paragraph(ui->d, st, rect(x, y, w, 0), ui_line(ui, 20), 0, t->text2, guess, -1);
        ui_access(ui, ID("cards-guess"), rect(x, y, w, guess_h), "label", guess, NULL);
        PeopleJob *const runs = v.rereading;
        const char *other = contacts_set_pick(ui, ID("cards-set"), rect(x, y + guess_h + 8, MIN(w, 340), 32), !runs ? v.set : *runs->next ? runs->next : runs->asked);
        if (other && runs) snprintf(runs->next, sizeof runs->next, "%s", other);
        else if (other) people_again(NULL, other, &v.data);
        y += guess_h + 8 + 32 + 20;
    }
    for (int i = 0; i < n; i++) {
        ui_push_id(ui, ID("card %d", i));
        const Contact *c = events ? NULL : v.people[i];
        float h = events ? event_card_height(v.events[i], false, w - 40) + 40 : 40 + 72 + 22 * (float)(MIN(c->emails.n, 6) + MIN(c->phones.n, 6));
        Rect at = rect(x, y, w, h), in = inset(at, 20, 20);
        dl_rect(ui->d, at, t->sheet, 10);
        if (!t->dark) dl_border(ui->d, at, t->line, 10, 1);
        if (events) view_event_card(v.events[i], false, in);
        else {
            char letters[12];
            const char *mail = c->emails.n ? c->emails.v[0].value : c->name ? c->name : "";
            addr_letters(&(Addr){c->name, (char *)mail}, letters);
            dl_stamp(ui->d, rect(in.x + in.w - 60, in.y, 60, 72), mail, letters, 0, 0, c->photo, t->dark);
            ui_text(ui, rect(in.x, in.y, in.w - 80, 28), T_TITLE, t->text, -1, c->name ? c->name : mail);
            ui_access(ui, ID("card-name"), rect(in.x, in.y, in.w - 80, 28), "heading", c->name ? c->name : mail, c->company);
            ui_text(ui, rect(in.x, in.y + 30, in.w - 80, 20), T_BODY, t->text2, -1, c->title && *c->title && c->company && *c->company ? arena_printf(&ui->frame, "%s, %s", c->title, c->company) : c->company ? c->company : "");
            float ly = in.y + 72;
            for (int k = 0; k < MIN(c->emails.n, 6); k++, ly += 22) ui_text(ui, rect(in.x, ly, in.w, 20), T_BODY, t->text, -1, c->emails.v[k].value);
            for (int k = 0; k < MIN(c->phones.n, 6); k++, ly += 22) ui_text(ui, rect(in.x, ly, in.w, 20), T_BODY, t->text, -1, c->phones.v[k].value);
        }
        ui_pop_id(ui);
        y += h + gap;
    }
    const char *add = events ? tr("Add to the calendar") : v.n > 1 ? tr("Add all to the contacts") : tr("Add to the contacts");
    float bw = ui_button_width(ui, IC_PLUS, add, BTN_PRIMARY);
    if (!v.cut && ui_button(ui, ID("add"), rect(x, y, bw, 36), IC_PLUS, add, BTN_PRIMARY)) {
        if (v.rereading) { ((PeopleJob *)v.rereading)->add = true; ui_scroll_end(ui, &s); return; } // not the names that stand here, but those that are asked for
        const char *before = act_last();
        if (events && !cal_take(v.events, v.n, cal_default())) ui_toast(ui, cal_nowhere(), NULL, NULL, NULL);
        else if (events) { // as when the file is dropped on the calendar
            int fresh = 0, newer = 0, known = 0;
            char came[300];
            cal_brought(&fresh, &newer, &known);
            events_said(fresh, newer, known, came, sizeof came);
            if (act_last() != before) toast_undo_as(came); else ui_toast(ui, came, NULL, NULL, NULL);
        } else {
            people_add(&v.read_in, NULL, file_called());
            v.people = NULL;
        }
        v.open = false;
    }
    ui_scroll_end(ui, &s);
}

// ── The frame around it ─────────────────────────────────────────
static int neighbour(const Email *e, int dir) {
    int i = v.file;
    for (int k = 0; k < e->files.n; k++) {
        i += dir;
        if (i < 0 || i >= e->files.n) return -1;
        if (file_shown(e, i) || !file_shown(e, v.file)) return i;
    }
    return -1;
}

float preview_zoom(void) { return v.open ? v.zoom : 0; }

void view_preview(void) {
    UI *ui = app.ui;
    files_dialogs(ui);
    print_view(ui);
    if (!v.open) { if (v.kind || v.im || v.book || v.halt) clear(); return; }
    if (v.go) show(v.email, v.go - 1);
    const Attachment *a = file_get(v.email, v.file);
    if (!a) { clear(); return; }
    Rect r;
    if (!ui_modal_begin(ui, ID("preview"), &v.open, ui->w, ui->h, &r)) return;
    ui_access(ui, ID("preview"), r, "dialog", a->name, NULL);
    const Theme *t = ui->t;
    dl_rect(ui->d, r, t->ink, 0);
    Rect bar = cut_top(&r, BAR_H);
    float x = bar.x + 16, right = bar.x + bar.w - 16, by = bar.y + (BAR_H - 32) / 2;
    const Email *e = email_get(v.email);

    // Name and place among the others on the left, what to do on the right
    if (ui_icon_button(ui, ID("close"), rect(right - 32, by, 32, 32), IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close")), BTN_QUIET)) v.open = false;
    right -= 40;
    bool narrow = r.w < 640;
    float bw = narrow ? 32 : ui_button_width(ui, IC_DOWNLOAD, tr("Save"), 0);
    bool save = narrow ? ui_icon_button(ui, ID("save"), rect(right - 32, by, 32, 32), IC_DOWNLOAD, tr("Save"), BTN_QUIET)
                       : ui_button(ui, ID("save"), rect(right - bw, by, bw, 32), IC_DOWNLOAD, tr("Save"), 0);
    if (save || ui_shortcut(ui, "ctrl+s")) file_save(v.email, v.file);
    right -= bw + 8;
    bw = narrow ? 32 : ui_button_width(ui, IC_EXTERNAL, tr("Open"), 0);
    bool open = narrow ? ui_icon_button(ui, ID("open"), rect(right - 32, by, 32, 32), IC_EXTERNAL, tr("Open"), BTN_QUIET)
                       : ui_button(ui, ID("open"), rect(right - bw, by, bw, 32), IC_EXTERNAL, tr("Open"), 0);
    if (open) file_open(v.email, v.file);
    right -= bw + 8;
    if (v.kind == KIND_PDF || (v.kind == KIND_TEXT && v.book)) {
        const char *items[] = {tr("Pages"), tr("Text")};
        int sel = v.as_text;
        float sw = narrow ? 120 : 148;
        Rect as = rect(right - sw, by, sw, 32);
        if (ui_segmented(ui, ID("pdf as"), as, items, 2, &sel) && sel != v.as_text) {
            v.as_text = sel;
            if (sel && !v.data.n && !v.reading) { v.reading = true; page_ask(-1, 0, true); }
            v.kind = sel ? KIND_TEXT : KIND_PDF;
            doc_free(v.doc);
            v.doc = NULL;
        }
        ui_access(ui, ID("pdf as"), as, "tablist", tr("Pages or text"), items[sel]);
        right -= sw + 8;
    }
    char name[256], size[32];
    file_safe_name(name, sizeof name, a->name);
    size_text(size, sizeof size, a->size);
    int all = 0, at = 0;
    for (int i = 0; e && i < e->files.n; i++) if (file_shown(e, i)) { all++; if (i <= v.file) at++; }
    const float l1 = ui_line(ui, 20), l2 = ui_line(ui, 16), up = (l1 + l2 - 36) / 2; // in large text they need more, and stay in the middle
    const Rect sub = rect(x, bar.y + 7 - up + l1, right - x - 8, l2);
    ui_text(ui, rect(x, bar.y + 8 - up, right - x - 8, l1), T_BODY_BOLD, t->text, -1, name);
    if (v.kind == KIND_IMAGE) ui_textf(ui, sub, T_SMALL, t->text2, -1, "%d × %d, %s", v.im->w, v.im->h, size);
    else ui_text(ui, sub, T_SMALL, t->text2, -1, size);

    int prev = e ? neighbour(e, -1) : -1, next = e ? neighbour(e, 1) : -1, go = -1;
    Rect inner = r;
    if (all > 1) {
        Rect foot = cut_bottom(&inner, 48);
        const char *where = arena_printf(&ui->frame, tr("%d of %d"), at, all);
        float mid = roundf(foot.x + foot.w / 2);
        ui_text(ui, rect(mid - 40, foot.y, 80, 44), T_BODY, t->text2, 0, where);
        if (ui_icon_button(ui, ID("previous"), rect(mid - 80, foot.y + 6, 32, 32), IC_CHEVRON_LEFT, arena_printf(&ui->frame, "%s|Left", tr("Previous file")), BTN_QUIET | (prev < 0 ? BTN_DISABLED : 0))) go = prev;
        if (ui_icon_button(ui, ID("next"), rect(mid + 48, foot.y + 6, 32, 32), IC_CHEVRON_RIGHT, arena_printf(&ui->frame, "%s|Right", tr("Next file")), BTN_QUIET | (next < 0 ? BTN_DISABLED : 0))) go = next;
        if (ui_key(ui, KEY_LEFT, 0) && prev >= 0) go = prev;
        if (ui_key(ui, KEY_RIGHT, 0) && next >= 0) go = next;
    }
    float cx = inner.x + inner.w / 2, cy = inner.y + inner.h / 2;
    if (v.lost == LOST_SAID) lost_page(ui, inner);
    else switch (v.kind) {
    case KIND_WAIT: ui_spinner(ui, cx, cy, 12, t->text3); break;
    case KIND_FAILED: {
        ui_text(ui, rect(inner.x + 24, cy - 60, inner.w - 48, 28), T_TITLE, t->text, 0, tr("This file could not be loaded"));
        ui_text(ui, rect(inner.x + 24, cy - 28, inner.w - 48, 20), T_BODY, t->text2, 0, *v.error ? v.error : tr("Try again in a moment."));
        float w = ui_button_width(ui, IC_REFRESH, tr("Try again"), 0);
        if (ui_button(ui, ID("retry"), rect(roundf(cx - w / 2), cy + 12, w, 32), IC_REFRESH, tr("Try again"), 0)) go = v.file;
        break;
    }
    case KIND_OTHER:
        dl_icon(ui->d, file_icon(a->type, a->name), roundf(cx - 24), roundf(cy - 96), 48, t->text3);
        ui_text(ui, rect(inner.x + 24, cy - 24, inner.w - 48, 28), T_TITLE, t->text, 0, tr("There is no preview for this kind of file"));
        ui_text(ui, rect(inner.x + 24, cy + 8, inner.w - 48, 20), T_BODY, t->text2, 0, tr("Open it in another program, or save it."));
        break;
    case KIND_LOCKED:
        dl_icon(ui->d, IC_LOCK, roundf(cx - 24), roundf(cy - 96), 48, t->text3);
        ui_text(ui, rect(inner.x + 24, cy - 24, inner.w - 48, 28), T_TITLE, t->text, 0, tr("This PDF is locked with a password"));
        ui_text(ui, rect(inner.x + 24, cy + 8, inner.w - 48, 20), T_BODY, t->text2, 0, tr("Open it in another program and type the password there."));
        break;
    case KIND_IMAGE: picture(ui, all > 1 ? inner : inset(inner, 0, 8)); break;
    case KIND_PDF: book_view(ui, inner); break;
    case KIND_TEXT: case KIND_PAGE: case KIND_LETTER:
        if (v.reading) ui_spinner(ui, cx, cy, 12, t->text3); else sheet_view(ui, inner);
        break;
    case KIND_EVENTS: case KIND_PEOPLE: cards_view(ui, inner); break;
    }
    ui_modal_end(ui);
    if (go >= 0 && v.open) { v.go = go + 1; ui_repaint(ui); }
}
