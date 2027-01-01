// Attachments and pictures: from the picker, the clipboard or a drag; on cards
// over the foot of the letter, or inside the text.
#include "draw/image_box.h"
#include "app/compose.h"
#include "mail/draft_json.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

// ── Names and types ─────────────────────────────────────────────
static const char *const types[][2] = {
    {"pdf", "application/pdf"}, {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"},
    {"bmp", "image/bmp"}, {"svg", "image/svg+xml"}, {"heic", "image/heic"}, {"txt", "text/plain"}, {"md", "text/markdown"}, {"csv", "text/csv"},
    {"html", "text/html"}, {"htm", "text/html"}, {"ics", "text/calendar"}, {"vcf", "text/vcard"}, {"eml", "message/rfc822"}, {"msg", "application/vnd.ms-outlook"}, {"json", "application/json"},
    {"xml", "application/xml"}, {"zip", "application/zip"}, {"gz", "application/gzip"}, {"xz", "application/x-xz"}, {"7z", "application/x-7z-compressed"},
    {"tar", "application/x-tar"}, {"rar", "application/vnd.rar"}, {"doc", "application/msword"},
    {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"}, {"xls", "application/vnd.ms-excel"},
    {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"}, {"ppt", "application/vnd.ms-powerpoint"},
    {"pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"}, {"odt", "application/vnd.oasis.opendocument.text"},
    {"ods", "application/vnd.oasis.opendocument.spreadsheet"}, {"odp", "application/vnd.oasis.opendocument.presentation"}, {"rtf", "application/rtf"},
    {"mp3", "audio/mpeg"}, {"ogg", "audio/ogg"}, {"opus", "audio/ogg"}, {"flac", "audio/flac"}, {"wav", "audio/wav"}, {"m4a", "audio/mp4"},
    {"mp4", "video/mp4"}, {"webm", "video/webm"}, {"mkv", "video/x-matroska"}, {"mov", "video/quicktime"},
    {"tif", "image/tiff"}, {"tiff", "image/tiff"}, {"avif", "image/avif"}, {"heif", "image/heif"}, {"jxl", "image/jxl"}, {"jp2", "image/jp2"},
    {"psd", "image/vnd.adobe.photoshop"}, {"dng", "image/x-adobe-dng"}, {"cr2", "image/x-canon-cr2"}, {"cr3", "image/x-canon-cr3"}, {"nef", "image/x-nikon-nef"},
    {"arw", "image/x-sony-arw"}, {"raf", "image/x-fuji-raf"}, {"orf", "image/x-olympus-orf"}, {"rw2", "image/x-panasonic-rw2"}, {"pef", "image/x-pentax-pef"},
    {"3gp", "video/3gpp"}, {"m4v", "video/x-m4v"}, {"avi", "video/x-msvideo"}, {"mts", "video/mp2t"}, {"m2ts", "video/mp2t"},
};
static const char *ending_of(const char *type) { for (int i = 0; i < COUNT(types); i++) if (str_ieq(types[i][1], type)) return str_eq(types[i][0], "jpeg") ? "jpg" : types[i][0]; return "bin"; }
const char *compose_type_of(const char *name) {
    const char *dot = name ? strrchr(name, '.') : NULL;
    if (dot) for (int i = 0; i < COUNT(types); i++) if (str_ieq(dot + 1, types[i][0])) return types[i][1];
    return "application/octet-stream";
}
static bool is_picture(const char *type) { // those we can draw
    return type && (str_ieq(type, "image/png") || str_ieq(type, "image/jpeg") || str_ieq(type, "image/gif") || str_ieq(type, "image/webp") || str_ieq(type, "image/bmp"));
}
// "file:///home/ana/a%20b.pdf\r\n..." → paths; only files of this machine
int uri_list_paths(const char *s, size_t n, char ***out) {
    Vec(char *) v = {0};
    const char *end = s + n;
    while (s < end && v.n < 200) {
        const char *e = memchr(s, '\n', (size_t)(end - s));
        if (!e) e = end;
        const char *stop = e;
        while (stop > s && (stop[-1] == '\r' || stop[-1] == '\0' || stop[-1] == ' ')) stop--;
        if (stop - s > 8 && !memcmp(s, "file://", 7)) {
            const char *p = memchr(s + 7, '/', (size_t)(stop - s - 7)); // skips a host name
            Buf b = {0};
            for (; p && p < stop; p++) {
                int hi, lo;
                if (*p == '%' && stop - p > 2 && (hi = p[1] <= '9' ? p[1] - '0' : (p[1] | 32) - 'a' + 10) >= 0 && hi < 16 &&
                    (lo = p[2] <= '9' ? p[2] - '0' : (p[2] | 32) - 'a' + 10) >= 0 && lo < 16) {
                    if (hi || lo) buf_ch(&b, (char)(hi * 16 + lo));
                    p += 2;
                } else buf_ch(&b, *p);
            }
            if (b.n) vec_push(&v, b.p);
            else buf_free(&b);
        }
        s = e + 1;
    }
    *out = v.v;
    return v.n;
}
u64 files_total(const Composer *c) {
    u64 n = 0;
    for (int i = 0; i < c->d.files.n; i++) n += c->d.files.v[i].size;
    return n;
}
static bool uploading(const OutFile *f) { return !f->error && (f->progress < 0 || (!f->blob && f->progress < 1)); } // below 0: it is being fetched from where its blob lies
bool files_waiting(const Composer *c) {
    if (parts_coming(c)) return true;
    for (int i = 0; i < c->d.files.n; i++) if (uploading(&c->d.files.v[i]) || c->d.files.v[i].spot > SPOT_BUSY) return true; // or it is being looked at for where it was taken, though the server has it
    for (int i = 0; i < c->pics.n; i++) if (c->pics.v[i].insert) return true; // the text does not name it yet, and what it does not name does not go along
    return false;
}

// ── Pictures are read and decoded by a thread ───────────────────
typedef struct { int num, width; char *key, *path; Buf data; bool insert; Image *im; int natural; bool lost; int tries; } PicJob; // lost: the box gave no answer, which says nothing about the picture
static struct { pthread_mutex_t lock; pthread_cond_t more; Vec(PicJob *) jobs; bool running; } w = {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER};

static void pic_job_free(PicJob *j) { free(j->key), free(j->path); buf_free(&j->data); free(j); }
static const char *pic_key(const OutFile *f) { return f->cid && *f->cid ? f->cid : f->path ? f->path : f->was ? f->was : f->blob ? f->blob : f->name; }
static Pic *pic_find(Composer *c, const char *key) {
    for (int i = 0; i < c->pics.n; i++) if (str_eq(c->pics.v[i].key, key)) return &c->pics.v[i];
    return NULL;
}
static void show_picture(Composer *c, const char *key, const Image *im) {
    editor_set_image(c->ed, key, im);
    editor_set_image(c->sig, key, im);
    if (c->quote) editor_set_image(c->quote, key, im);
}
static void pic_push(PicJob *j);
static void pic_again(void *user) {
    PicJob *j = user;
    Composer *c = compose_by_num(j->num);
    if (c && pic_find(c, j->key)) pic_push(j); else pic_job_free(j);
}
static void pic_done(void *user) {
    PicJob *j = user;
    Composer *c = compose_by_num(j->num);
    Pic *p = c ? pic_find(c, j->key) : NULL;
    if (p && !p->im && j->lost && !j->insert && ++j->tries < 4) { loop_timer(j->tries == 1 ? 1 : j->tries == 2 ? 4 : 16, pic_again, j); return; } // one that kills every box is given up. One that is only being put in goes along as a file at once
    if (p) p->insert = false;
    if (!p || p->im) image_free(j->im);
    else if (!j->im) p->failed = true;
    else {
        p->im = j->im;
        show_picture(c, j->key, j->im);
        if (j->insert) {
            enum { SMALL = 200 }; // a larger one is not part of a line: it stands by itself, and one goes on under it
            float room = MAX(c->body.w, 200);
            int width = (int)MIN((float)j->natural, room), from, to;
            bool alone = width > SMALL && editor_para(c->ed).kind == P_BODY;
            Buf words = {0};
            editor_text(c->ed, &words);
            editor_selection(c->ed, &from, &to);
            from = MIN(from, to);
            if (alone && from > 0 && from <= (int)words.n && words.p[from - 1] != '\n') editor_insert_text(c->ed, "\n", 1);
            buf_free(&words);
            editor_insert_image(c->ed, j->key, j->im, width);
            if (alone) editor_insert_text(c->ed, "\n", 1);
            c->scroll_caret = true;
            compose_touch(c);
        }
    }
    if (p && p->failed && j->insert) { // cannot be shown: then it goes along as a file
        for (int i = 0; i < c->d.files.n; i++) if (str_eq(c->d.files.v[i].cid, j->key)) { free(c->d.files.v[i].cid); c->d.files.v[i].cid = NULL; }
        compose_touch(c);
    }
    if (c) compose_redraw(c);
    pic_job_free(j);
}
static void *pic_thread(void *unused) {
    for (;;) {
        pthread_mutex_lock(&w.lock);
        while (!w.jobs.n) pthread_cond_wait(&w.more, &w.lock);
        PicJob *j = w.jobs.v[0];
        vec_del(&w.jobs, 0);
        pthread_mutex_unlock(&w.lock);
        Map m = {0};
        if (j->path) m = map_file(j->path);
        const void *p = j->path ? (const void *)m.p : j->data.p;
        size_t n = j->path ? m.n : j->data.n;
        ImageGot got = {0};
        if (p && n && n < (200u << 20)) j->im = image_foreign(p, n, &(ImageAsk){.most_w = j->width}, &got);
        if (m.p) unmap(m);
        j->natural = got.w, j->lost = got.lost;
        loop_post(pic_done, j);
    }
    return unused;
}
static void pic_push(PicJob *j) {
    pthread_mutex_lock(&w.lock);
    if (!w.running) {
        pthread_t t;
        w.running = pthread_create(&t, NULL, pic_thread, NULL) == 0;
        if (w.running) pthread_detach(t);
    }
    vec_push(&w.jobs, j);
    pthread_cond_signal(&w.more);
    pthread_mutex_unlock(&w.lock);
}
typedef struct { int num, width; char *key; } BlobWait;
static void blob_here(const void *data, size_t n, const char *err, void *user) {
    BlobWait *b = user;
    if (data && !err) {
        PicJob *j = xcalloc(1, sizeof *j);
        *j = (PicJob){.num = b->num, .width = b->width, .key = xstrdup(b->key)};
        buf_add(&j->data, data, n);
        pic_push(j);
    }
    free(b->key), free(b);
}
static Pic *want_picture(Composer *c, const OutFile *f, bool insert) {
    const char *key = pic_key(f);
    Pic *p = pic_find(c, key);
    if (p) return p;
    vec_push(&c->pics, ((Pic){.key = xstrdup(key), .insert = insert && (f->path || f->data.n)}));
    int width = f->cid ? 1600 : 160;
    if (f->path || f->data.n) {
        PicJob *j = xcalloc(1, sizeof *j);
        *j = (PicJob){.num = c->num, .width = width, .key = xstrdup(key), .path = f->path ? xstrdup(f->path) : NULL, .insert = insert};
        if (!f->path) buf_add(&j->data, f->data.p, f->data.n);
        pic_push(j);
    } else if (f->blob) {
        if (c->d.draft_email || c->d.forward_email || c->d.reply_to_email || f->blob_in) {
            BlobWait *b = xcalloc(1, sizeof *b);
            *b = (BlobWait){c->num, width, xstrdup(key)};
            mail_draft_blob(&c->d, (int)(f - c->d.files.v), blob_here, b);
        }
    }
    return pic_find(c, key); // mail_blob may have answered at once
}
void files_images(Composer *c) {
    for (int i = 0; i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (!f->cid || !*f->cid) continue;
        // The letter was closed before the picture stood in it: then it is a file like any other, that one can see. In plain text no picture stands, and some programs give every file such a name (657)
        if (!(c->d.html && strstr(c->d.html, f->cid)) && !pic_find(c, pic_key(f))) { free(f->cid), f->cid = NULL; continue; }
        const Pic *p = want_picture(c, f, false);
        if (p && p->im) show_picture(c, p->key, p->im);
    }
}

// A letter that will be encrypted keeps its files here; one that will not needs them on the server
void files_upload(Composer *c) {
    for (int i = 0; i < c->d.files.n; i++) {
        if (photo_waits(c, i)) continue; // it is looked at for where it was taken, and comes back here
        OutFile *f = &c->d.files.v[i];
        if (f->blob || f->error || (!f->path && !f->data.n && (f->size || f->progress < 0))) continue; // one that is empty is all there without a byte (1006)
        if (c->d.encrypt && f->path && !f->data.n && !f->sum && !app.demo) { if (f->progress <= 0 || f->progress >= 1) draft_attach(&c->d, i); } // what it is now: that is sent, and nothing else
        else if (c->d.encrypt) { if (f->progress <= 0) f->progress = 1; }
        else if (f->progress <= 0 || f->progress >= 1) draft_attach(&c->d, i);
    }
}

// ── From one server to another, or to this computer ─────────────
typedef struct { int num, no; bool whole, blind; } Fetch; // no: OutFile.no, below 0; whole: a letter that goes along; blind: it was not known then what the letter was saved as, so nobody could be asked for a name that is gone
static Vec(Fetch *) coming_; // what is under way, and to which letter
static bool coming(const Composer *c, const OutFile *f) {
    for (int i = 0; i < coming_.n; i++) if (coming_.v[i]->num == c->num && coming_.v[i]->no == f->no) return f->progress < 0;
    return false;
}
static bool bring(Composer *c, OutFile *f);
static void bring_again(void *user) {
    Composer *c = compose_by_num((int)(intptr_t)user);
    for (int i = 0; c && i < c->d.files.n; i++) { OutFile *f = &c->d.files.v[i]; if (f->progress < 0 && f->blob && !f->error && !coming(c, f)) bring(c, f); }
}
static bool taken_soon(const Composer *c) { for (int i = 0; i < c->taking.n; i++) if (!draft_taken(c->taking.v[i])) return true; return false; }
static void fetched(const void *data, size_t n, const char *err, void *user) {
    Fetch *w_ = user;
    Composer *c = compose_by_num(w_->num);
    for (int i = 0; i < coming_.n; i++) if (coming_.v[i] == w_) { vec_del(&coming_, i); break; }
    for (int i = 0; c && i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (f->progress >= 0 || f->path || f->data.n || f->error || f->no != w_->no) continue;
        f->progress = 0;
        const bool sealed = f->blob && str_starts(f->blob, "#kept/back/"), other = sealed && data && !draft_is(f, data, n); // a name of an earlier version of the program can have been given twice
        if (other) data = NULL;
        if (data && !err && !w_->whole && !sealed && f->size && n != f->size) data = NULL, err = tr("This file cannot be read"); // half of it is not the file, and something else is not either
        if ((!data || err) && sealed && !other && (taken_soon(c) || mail_kept_there(f->blob) || mail_kept_comes(f->blob))) { f->progress = -1; loop_timer(.5, bring_again, (void *)(intptr_t)c->num); break; } // the open draft goes only when its bytes are here: they are on their way
        const bool newer = c->held && beside_there(c) && !(f->kept && mail_kept_there(f->kept)); // it has the file perhaps, and may not be here yet. Not for ever: it can be gone as well, and our own copy is as good
        if ((!data || err) && !sealed && w_->blind && (links_wait(c) || c->d.draft_email > 0 || newer)) { f->progress = -1; loop_timer(newer ? 1 : .2, bring_again, (void *)(intptr_t)c->num); break; } // it lies open again after a sudden end, and that is known in a moment, or by now
        if ((!data || err) && f->kept) { // sent again when the disk was full: the copy from the time before has the same bytes. What the server has keeps its name: it may only be out of reach (636)
            char *was = f->blob;
            f->blob = f->kept, f->kept = sealed ? NULL : was;
            if (sealed) free(was);
            bring(c, f);
            break;
        }
        if ((!data || err) && sealed) err = tr("This file is no longer there."); // the copy from when the letter was sent (engine.h): no server ever had it
        if (!data || err || (!n && f->size)) f->error = xstrdup(err ? err : tr("This file cannot be read")); // it keeps the name of its blob: files_again
        else {
            if (sealed && !f->sum && f->spot != SPOT_STAYS) f->spot = f->spot == SPOT_OUT ? SPOT_WANTED : SPOT_LOOK; // nobody knows what that copy was made of: what was found out then may have been of other bytes
            buf_add(&f->data, data, n), f->sum = 0;
            if (w_->whole) mime_drop_bcc(&f->data); // an own letter knows who had it without the others knowing (654)
            f->size = f->data.n;
            if (sealed) free(f->kept), f->kept = f->blob; else free(f->blob);
            f->blob = NULL, f->blob_in = 0;
        }
        files_upload(c);
        c->dirty = true;
        compose_save(c);
        compose_redraw(c);
        break;
    }
    free(w_);
}
static Fetch *fetch_of(const Composer *c, OutFile *f) {
    static int last;
    Fetch *w_ = xcalloc(1, sizeof *w_);
    *w_ = (Fetch){.num = c->num, .no = f->no = --last, .blind = c->d.draft_email <= 0};
    vec_push(&coming_, w_);
    return w_;
}
// Until it is here it keeps the name of its blob, also on the disk: so it can be asked for again. False: nobody knows where it is
static bool bring(Composer *c, OutFile *f) {
    const Draft *d = &c->d;
    const Email *whole = d->forward_email > 0 && str_ieq(f->type, "message/rfc822") ? email_get(d->forward_email) : NULL;
    if (!f->blob && !(whole && whole->size == f->size)) return false;
    f->progress = -1;
    Fetch *w_ = fetch_of(c, f);
    if (f->blob) {
        const int newer = !d->draft_email && c->beside ? draft_find(d->account, c->beside) : 0; // it came back older than that one, and the version whose file it names is gone from the server: the same file has another name there
        Draft as = *d;
        if (newer) as.draft_email = newer, w_->blind = false;
        mail_draft_blob(&as, (int)(f - d->files.v), fetched, w_);
    }
    else w_->whole = true, mail_source(whole->id, fetched, w_);
    return true;
}
// The names of files on the server mean nothing on another one, or worse, something else. Those that are only there are fetched
void files_home(Composer *c) {
    Draft *d = &c->d;
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (f->blob && !f->blob_in) f->blob_in = d->account;
        mail_file_back(d, i);
        if (f->path && !f->data.n && access(f->path, R_OK)) { // gone where it was: then the one on the server is all there is, or it is said now, while it can be attached again
            if (f->blob) free(f->path), f->path = NULL;
            else if (!f->error) { char why[256]; file_unread(f->path, why); f->error = xstrdup(why); }
        }
        if (f->path && !f->data.n && f->blob && !f->sum) free(f->path), f->path = NULL; // of an earlier version of the program: nobody knows whether it is still what was attached
        if (f->path || f->data.n) { free(f->blob), f->blob = NULL, f->blob_in = 0, f->progress = 0; continue; }
        if (f->blob && !f->error && !coming(c, f)) bring(c, f);
    }
}
// Where it was taken from there is another one by now. What was attached is still to be had: from the server, or from the copy that was made before the open draft went
bool file_as_it_was(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    if (!draft_from(f) || f->data.n || !(f->blob || (f->kept && (mail_kept_there(f->kept) || taken_soon(c))))) return false;
    free(f->path), f->path = NULL, free(f->was), f->was = NULL;
    if (!f->blob) f->blob = f->kept, f->kept = NULL;
    if (!f->blob_in) f->blob_in = c->d.account;
    return bring(c, f);
}
void files_for_seal(Composer *c) { // signed, the letter is built here: what lies on the server only, as the files of a letter that is passed on, is brought before it goes (1002)
    for (int i = 0; c->d.sign && !c->d.encrypt && i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (!f->blob || f->error || f->data.n || !f->size || coming(c, f) || (f->path && !access(f->path, R_OK))) continue;
        free(f->path), f->path = NULL;
        if (!f->blob_in) f->blob_in = c->d.account;
        bring(c, f);
    }
}
void files_bring(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    if (!f->blob_in) f->blob_in = c->d.account;
    if (!f->data.n && !coming(c, f)) bring(c, f);
}
static bool can_again(const OutFile *f) { return f->path || f->data.n || f->blob; }
static void file_again(Composer *c, int i) {
    OutFile *f = &c->d.files.v[i];
    char *why = f->error;
    f->error = NULL, f->progress = 0;
    if (!f->path && !f->data.n && (f->blob || !f->was)) { if (!bring(c, f)) { f->error = why; return; } } // first its bytes, and then the look at them
    else if (!photo_waits(c, i)) draft_attach(&c->d, i);
    free(why);
}
void files_again(Composer *c) { // a connection is there again, or it is to be sent: what has failed may go now
    for (int i = 0; i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (mail_file_back(&c->d, i) || f->error) file_again(c, i);
        else if (f->blob && f->spot == SPOT_UNSURE) f->spot = SPOT_NOT_LOOKED, photo_waits(c, i); // perhaps it only could not be fetched
    }
}
bool file_failed(const Composer *c, int i) { // a picture that no longer stands in the text does not go along anyway
    const OutFile *f = &c->d.files.v[i];
    return f->error && !(f->cid && !c->d.plain && c->d.html && !strstr(c->d.html, f->cid));
}
void whole_home(Composer *c) { // the server attaches only what lies in the same account, and as it is: for all else the letter that goes along becomes a file like the others
    Draft *d = &c->d;
    const Email *whole = d->as_attachment ? email_get(d->forward_email) : NULL;
    if (whole) {
        d->as_attachment = false;
        OutFile f = {.type = xstrdup("message/rfc822"), .size = whole->size};
        Buf name = {0};
        buf_fmt(&name, "%.90s.eml", whole->subject && *whole->subject ? whole->subject : tr("Forwarded letter"));
        for (char *p = name.p; *p; p++) if (*p == '/' || (u8)*p < 32) *p = '-';
        f.name = name.p;
        vec_push(&d->files, f);
        bring(c, &d->files.v[d->files.n - 1]);
    }
}
static void change_account(Composer *c, int account) {
    links_find(c, true);
    for (int i = 0; i < c->d.files.n; i++) if (c->d.files.v[i].blob && !c->d.files.v[i].blob_in) c->d.files.v[i].blob_in = c->d.account;
    open_take_back(c); // from the account it was in; it says the names of the files
    files_home(c);
    c->d.account = account;
    whole_home(c);
    files_upload(c);
}
void files_from_elsewhere(Composer *c) { // of a letter in a mailbox that somebody shares: what is written lies in an account of our own (423)
    const Email *of = email_get(c->d.forward_email);
    bool any = false;
    for (int i = 0; i < c->d.files.n; i++) {
        const OutFile *f = &c->d.files.v[i];
        any |= f->blob && ((f->blob_in && f->blob_in != c->d.account) || f->progress < 0 || ((c->d.encrypt || ((c->d.sign || *f->blob == '#') && !f->path && !f->data.n)) && !c->guess)); // the last two: nothing on the server is left of one with Encrypt; it was closed before they had come, or it was taken back and the file is gone where it was
    }
    if (any) files_home(c);
    if (of && of->account != c->d.account) whole_home(c);
}
void compose_sender(Composer *c, int account, const char *identity) {
    const bool other = c->d.account != account, stays = !identity && c->d.from && *c->d.from;
    char *who = stays ? c->d.identity : xstrdup(identity ? identity : "");
    if (!stays) free(c->d.identity), free(c->d.from), c->d.from = NULL;
    c->d.identity = who;
    if (other) change_account(c, account);
    letter_writes(c);
    if (letter_nobody(c)) c->show_from = true; // and send_check asks for another one (920)
    else letter_signature(c), letter_answers_to(c);
    compose_touch(c);
    if (other) c->dirty = true, compose_save(c);
}

// ── Adding and removing ─────────────────────────────────────────
static void file_push(Composer *c, OutFile f, bool in_letter) {
    if (in_letter && !c->d.plain && is_picture(f.type)) {
        u64 r;
        random_bytes(&r, sizeof r);
        char id[64];
        snprintf(id, sizeof id, "%016llx@fosta", (unsigned long long)r);
        f.cid = xstrdup(id);
    }
    vec_push(&c->d.files, f);
    int i = c->d.files.n - 1;
    files_upload(c);
    if (c->d.files.v[i].cid) want_picture(c, &c->d.files.v[i], true);
    compose_touch(c);
    compose_redraw(c);
}
static void complain(Composer *c, const char *text) { if (c->ui) ui_toast(c->ui, text, NULL, NULL, NULL); }
void file_add_path(Composer *c, const char *path, bool in_letter) {
    struct stat st;
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    char text[400];
    if (stat(path, &st)) {
        snprintf(text, sizeof text, errno == EACCES ? tr("You may not read “%.200s”. Ask its owner for permission.") : tr("“%.200s” is not there any more."), name);
        complain(c, text);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        snprintf(text, sizeof text, tr("“%.200s” is a folder. Pack it into one file, a .zip for example, and attach that."), name);
        complain(c, text);
        return;
    }
    file_push(c, (OutFile){.name = xstrdup(name), .type = xstrdup(compose_type_of(name)), .path = xstrdup(path), .size = (u64)st.st_size, .stamp = draft_stamp_of(&st)}, in_letter);
}
void file_add_data(Composer *c, const void *p, size_t n, const char *type, const char *name, bool in_letter) {
    OutFile f = {.name = xstrdup(name), .type = xstrdup(type), .size = n, .spot = SPOT_LOOK};
    buf_add(&f.data, p, n);
    file_push(c, f, in_letter);
}
void file_remove(Composer *c, int i) {
    if (i < 0 || i >= c->d.files.n) return;
    keep_taken(c->num, c->d.files.v[i].mark);
    draft_file_out(&c->d, i);
    compose_touch(c);
}
static void picture_out(const char *mime, const void *p, size_t n, char cid[64], void *user) {
    Composer *c = user;
    static int count;
    if (!str_istarts(mime, "image/") && photo_bare(p, n, NULL) == PHOTO_NONE) return; // it stays where it is. What calls itself something else may still be a photo
    u64 r;
    random_bytes(&r, sizeof r);
    snprintf(cid, 64, "%016llx@fosta", (unsigned long long)r);
    char name[64];
    snprintf(name, sizeof name, "%s %d.%s", tr("Picture"), ++count, ending_of(mime));
    OutFile f = {.name = xstrdup(name), .type = xstrdup(mime), .cid = xstrdup(cid), .size = n, .spot = SPOT_LOOK};
    buf_add(&f.data, p, n);
    vec_push(&c->d.files, f);
}
void files_from_text(Composer *c) {
    Editor *all[] = {c->ed, c->sig, c->quote};
    const int had = c->d.files.n;
    if (c->d.plain) return;
    for (int i = 0; i < 3; i++) if (all[i] && !editor_late(all[i]) && !letter_as_it_came(c, all[i])) {
        const int before = c->d.files.n;
        editor_pictures_out(all[i], picture_out, c);
        for (int k = before; all[i] == c->quote && k < c->d.files.n; k++) c->d.files.v[k].spot = SPOT_NOT_LOOKED; // somebody else's
    }
    for (int i = had; i < c->d.files.n; i++) { // not files_images: that goes by what was collected last, where these names do not stand yet
        const Pic *p = want_picture(c, &c->d.files.v[i], false);
        if (p && p->im) show_picture(c, p->key, p->im);
    }
    if (c->d.files.n > had) files_upload(c);
}
// The same for what goes out as it came: one's signature, a draft of another program. A logo would be seen by hardly anybody (927)
static bool raw_pictures_out(Composer *c, char **html) {
    Buf out = {0};
    const char *from = *html;
    for (const char *p = from; (p = strcasestr(p, "data:")); ) { // in whatever place it stands: an address may be another one, also in a style
        const size_t n = data_url_end(p, strlen(p), p > *html ? p[-1] : 0);
        char type[48], cid[64] = "";
        Buf data = {0};
        if (data_url(p, n, type, &data)) picture_out(type, data.p, data.n, cid, c);
        buf_free(&data);
        if (*cid) buf_add(&out, from, (size_t)(p - from)), buf_fmt(&out, "cid:%s", cid), from = p + n;
        p += MAX(n, (size_t)5);
    }
    if (!out.n) return false;
    buf_str(&out, from);
    free(*html), *html = out.p;
    return true;
}
void files_from_raw(Composer *c) {
    if (c->d.plain || c->redirect) return;
    const bool body = c->body_raw && letter_as_it_came(c, c->ed) && raw_pictures_out(c, &c->body_raw), sig = letter_as_it_came(c, c->sig) && raw_pictures_out(c, &c->sig_raw);
    if (body || sig) files_upload(c);
}
// and back: a template lies in no letter, where the name of a picture would mean something (928). Those that lie only on the server, as in a draft that was
// opened again, are fetched first (930)
typedef struct { Buf html; int left; bool lost; void (*done)(Buf *html, bool whole, void *user); void *user; } Inside;
typedef struct { Inside *in; char *name, *type; } InsideWait;
static bool picture_into(Buf *html, const char *name, const char *type, const void *data, size_t n) {
    const char *from = html->p, *at = strstr(from, name);
    if (!at) return true;
    if (!data || !n) return false;
    if (!str_istarts(type, "image/")) return true; // nobody draws it: its name stays, as before
    Buf b = {0}, out = {0};
    base64_encode(data, n, false, &b);
    for (; at; at = strstr(from, name)) buf_add(&out, from, (size_t)(at - from)), buf_fmt(&out, "src=\"data:%s;base64,", type), buf_add(&out, b.p, b.n), buf_ch(&out, '"'), from = at + strlen(name);
    buf_str(&out, from);
    buf_free(&b), buf_free(html);
    *html = out;
    return true;
}
static void inside_less(Inside *in) {
    if (--in->left) return;
    in->done(&in->html, !in->lost, in->user);
    buf_free(&in->html), free(in);
}
static void inside_here(const void *data, size_t n, const char *err, void *user) {
    InsideWait *w_ = user;
    if (!picture_into(&w_->in->html, w_->name, w_->type, err ? NULL : data, n)) w_->in->lost = true;
    inside_less(w_->in);
    free(w_->name), free(w_->type), free(w_);
}
void files_into(const Composer *c, Buf *html, void (*done)(Buf *html, bool whole, void *user), void *user) {
    Inside *in = xcalloc(1, sizeof *in);
    *in = (Inside){.html = *html, .left = 1, .done = done, .user = user};
    *html = (Buf){0};
    for (int i = 0; i < c->d.files.n && in->html.n; i++) {
        const OutFile *f = &c->d.files.v[i];
        char name[300];
        if (!f->cid || !*f->cid) continue;
        snprintf(name, sizeof name, "src=\"cid:%.280s\"", f->cid);
        if (!strstr(in->html.p, name)) continue;
        Buf data = {0};
        if (f->data.n) buf_add(&data, f->data.p, f->data.n);
        else if ((f->path || f->was) && !draft_bytes(f, &data)) buf_free(&data);
        Buf bare = {0};
        if (data.n && cfg.photo_place && f->spot != SPOT_STAYS && photo_bare(data.p, data.n, &bare) > PHOTO_NONE && bare.n) { buf_free(&data), data = bare, bare = (Buf){0}; } // perhaps it has not been looked at yet, and a template goes to the server as well
        buf_free(&bare);
        if (data.n || !f->blob) { if (!picture_into(&in->html, name, f->type, data.p, data.n)) in->lost = true; }
        else {
            InsideWait *w_ = xcalloc(1, sizeof *w_);
            *w_ = (InsideWait){in, xstrdup(name), xstrdup(f->type)};
            in->left++;
            mail_draft_blob(&c->d, i, inside_here, w_); // may answer at once
        }
        buf_free(&data);
    }
    inside_less(in);
}
static void picked(char **paths, int n, void *user) {
    intptr_t v = (intptr_t)user;
    Composer *c = compose_by_num((int)(v >> 1));
    if (n < 0 && c) complain(c, tr("Your desktop has no file dialog. Drag the file into the window instead."));
    for (int i = 0; c && i < n; i++) file_add_path(c, paths[i], v & 1);
}
void files_pick(Composer *c, bool pictures) { portal_open_files(true, picked, (void *)((intptr_t)c->num * 2 + pictures)); }

static void add_uris(Composer *c, const char *s, size_t n, bool in_letter) {
    char **paths;
    int k = uri_list_paths(s, n, &paths);
    for (int i = 0; i < k; i++) { file_add_path(c, paths[i], in_letter); free(paths[i]); }
    free(paths);
}
static void add_picture(Composer *c, const char *mime, const void *data, size_t n, bool in_letter) {
    char name[64], type[40];
    snprintf(type, sizeof type, "%.*s", (int)strcspn(mime, ";"), mime);
    const char *ext = strchr(type, '/');
    static int count;
    snprintf(name, sizeof name, "%s %d.%s", tr("Picture"), ++count, ext && !strcmp(ext, "/jpeg") ? "jpg" : ext ? ext + 1 : "png");
    file_add_data(c, data, n, type, name, in_letter);
}
static void pasted(const char *mime, const void *data, size_t n, void *user) {
    Composer *c = of_user(user);
    if (c && c->ui) ui_hold(c->ui, false);
    if (!c || !data || !n) return;
    if (str_starts(mime, "image/")) add_picture(c, mime, data, n, true);
    else add_uris(c, data, n, true);
}
void files_paste(Composer *c, UI *ui) {
    bool files = clip_has("text/uri-list"), picture = clip_has("image/*") && !clip_has("text/plain*") && !clip_has("UTF8_STRING");
    if ((!files && !picture) || !ui_key(ui, 'v', MOD_CTRL)) return;
    static const char *const want_files[] = {"text/uri-list", NULL}, *const want_picture_[] = {"image/png", "image/jpeg", "image/gif", "image/webp", "image/bmp", NULL};
    ui_hold(ui, true); // what is typed next belongs after it
    clip_get(files ? want_files : want_picture_, pasted, as_user(c));
}

// ── The cards ───────────────────────────────────────────────────
enum { GAP = 8, BIG = 20 << 20 };
static float card_h(UI *ui) { return 10 + 2 * ui_line(ui, 17); } // the name of a file, and its size
static int cards(const Composer *c) {
    int n = 0;
    for (int i = 0; i < c->d.files.n; i++) n += !c->d.files.v[i].cid;
    return n + c->d.as_attachment;
}
static int columns(float width) { return MAX(1, (int)((width + GAP) / (184 + GAP))); }
// Too much for our own server cannot be sent; more than most others take can, once the person has been asked
const char *files_too_much(const Composer *c, bool *stops, char *out, size_t n) {
    const Account *a = account_get(c->d.account);
    u64 all = files_total(c), one = 0;
    char size[32], most[32];
    for (int i = 0; i < c->d.files.n; i++) one = MAX(one, c->d.files.v[i].size);
    bool total = a && a->max_files > 0 && all > (u64)a->max_files, single = a && a->max_file > 0 && one > (u64)a->max_file;
    *stops = total || single;
    if (!*stops && all <= BIG) return NULL;
    size_text(size, sizeof size, total || !single ? all : one);
    if (*stops) {
        size_text(most, sizeof most, (u64)(total ? a->max_files : a->max_file));
        snprintf(out, n, total ? tr("%s in all, and your mail server takes %s at most. Send a link instead, or make them smaller.")
                               : tr("One file has %s, and your mail server takes %s at most. Send a link instead, or make it smaller."), size, most);
    } else snprintf(out, n, tr("%s in all. Many servers refuse letters over 25 MB: send a link instead, or make them smaller."), size);
    return out;
}
static bool heavy(const Composer *c) { bool stops; char s[768]; return files_too_much(c, &stops, s, sizeof s) != NULL; }
float files_height(Composer *c, float width) {
    int n = cards(c), rows = n ? (n + columns(width) - 1) / columns(width) : 0;
    float one = c->ui ? card_h(c->ui) + GAP : 52, h = rows > 2 ? 2.4f * one : (float)rows * one;
    return h + (heavy(c) ? 26 : 0) + (rows ? 4 : 0) + photos_height(c, width);
}
// Long names lose their middle, so that the end still says what they are
static void name_fit(UI *ui, Rect r, Type t, Color col, const char *s) {
    TextStyle st = ui_type(ui, t);
    int n = (int)strlen(s);
    if (text_width_l(ui->d, st, s, n) <= r.w) { ui_text(ui, r, t, col, -1, s); return; }
    const char *dot = strrchr(s, '.');
    int tail = dot && n - (dot - s) < 8 ? (int)(dot - s) : n;
    for (int i = 0; i < 4 && tail > 0; i++) tail = utf8_prev(s, tail);
    float tw = text_width_l(ui->d, st, s + tail, n - tail) + text_width_l(ui->d, st, "…", 3);
    int head = tail;
    while (head > 0 && text_width_l(ui->d, st, s, head) + tw > r.w) head = utf8_prev(s, head);
    ui_text(ui, r, t, col, -1, arena_printf(&ui->frame, "%.*s…%s", head, s, s + tail));
}
void files_view(Composer *c, UI *ui, Rect r) {
    const Theme *t = ui->t;
    int n = cards(c), cols = columns(r.w), rows = n ? (n + cols - 1) / cols : 0, gone = -1;
    const float said = photos_height(c, r.w);
    if (said > 0) photos_view(c, ui, cut_bottom(&r, said));
    if (heavy(c)) {
        Rect line = cut_bottom(&r, 26);
        bool stops;
        char text[768];
        files_too_much(c, &stops, text, sizeof text);
        Rect words = {line.x + 22, line.y, line.w - 22, 22};
        dl_icon(ui->d, IC_WARNING, line.x, line.y + 3, 16, stops ? t->danger : t->warn);
        ui_text(ui, words, T_SMALL, stops ? t->danger : t->text2, -1, text);
        ui_tooltip(ui, comp_id(c, "heavy"), words, text);
        ui_access(ui, comp_id(c, "heavy"), words, "status", text, NULL);
    }
    if (!n) return;
    r.h -= 4;
    const float cw = (r.w - (float)(cols - 1) * GAP) / (float)cols, high = card_h(ui), lh = ui_line(ui, 17);
    Scroll sc = ui_scroll_begin(ui, comp_id(c, "files"), r, (float)rows * (high + GAP) - GAP);
    // A bar that has stood still for long is looked at now and then: the window rests although the letter waits
    bool busy = false, stalled = c->going && ui->now - c->going_since > 10;
    u64 going = 0;
    int k = 0;
    const Email *whole = c->d.as_attachment ? email_get(c->d.forward_email) : NULL;
    if (c->d.as_attachment) { // the letter that goes along
        Rect b = {r.x, r.y - *sc.offset, cw, high};
        k++;
        Id id = ui_id(ui, "whole-letter");
        const char *title = whole && whole->subject && *whole->subject ? whole->subject : tr("(no subject)");
        const Addr *from = whole && whole->from.n ? &whole->from.v[0] : NULL;
        dl_rect(ui->d, b, ui_hit(ui, id, b).hover ? t->press : t->hover, 6);
        if (from) {
            char letters[12];
            addr_letters(from, letters);
            dl_stamp(ui->d, (Rect){b.x + 9, b.y + 6, 27, 32}, from->email, letters, 1, whole->date, contact_photo(from->email), t->dark);
        } else dl_icon(ui->d, IC_FILE_TEXT, b.x + 11, b.y + 11, 22, t->text2);
        ui_text(ui, (Rect){b.x + 46, b.y + 5, b.w - 54, lh + 1}, T_BODY, t->text, -1, title);
        ui_textf(ui, (Rect){b.x + 46, b.y + 5 + lh, b.w - 54, lh + 1}, T_SMALL, t->text2, -1, tr("Letter from %s"), from ? person_name(from->email, from->name) : "?");
        ui_access(ui, id, b, "file", title, tr("The whole letter, as a file"));
    }
    for (int i = 0; i < c->d.files.n; i++) {
        const OutFile *f = &c->d.files.v[i];
        if (f->cid) continue;
        Rect b = {r.x + (float)(k % cols) * (cw + GAP), r.y - *sc.offset + (float)(k / cols) * (high + GAP), cw, high};
        k++;
        Id id = ui_id(ui, "file-%d", i);
        Hit h = ui_hit(ui, id, b);
        dl_rect(ui->d, b, h.hover ? t->press : t->hover, 6);
        if (ui_focus_visible(ui, id)) {
            ui_focus_ring(ui, b, 6);
            if (ui_key(ui, KEY_DELETE, 0) || ui_key(ui, KEY_BACKSPACE, 0)) gone = i;
        }
        const Pic *p = is_picture(f->type) && f->size < (40u << 20) ? want_picture(c, f, false) : NULL;
        Rect pic = {b.x + 6, b.y + high / 2 - 16, 32, 32};
        if (p && p->im) { // filled, cut to the square
            float s = 32 / (float)MIN(p->im->w, p->im->h), iw = (float)p->im->w * s, ih = (float)p->im->h * s;
            dl_push_clip(ui->d, pic, 4);
            dl_image(ui->d, p->im, 0, (Rect){pic.x + (32 - iw) / 2, pic.y + (32 - ih) / 2, iw, ih}, 0, 1);
            dl_pop_clip(ui->d);
        } else dl_icon(ui->d, file_icon(f->type, f->name), pic.x + 5, pic.y + 5, 22, t->text2);
        bool up = uploading(f);
        busy |= up;
        if (up) going = going * 31 + (u64)(f->progress * 1e4f) + 1;
        Rect text = {b.x + 46, b.y + 5, b.w - 46 - 30, lh + 1};
        name_fit(ui, text, T_BODY, t->text, f->name);
        text.y += lh;
        char size[32];
        size_text(size, sizeof size, f->size);
        if (f->error) ui_text(ui, text, T_SMALL, t->danger, -1, f->error);
        else if (up) ui_progress(ui, (Rect){text.x, text.y + lh / 2 - 1.5f, text.w, 4}, f->progress > 0 ? f->progress : stalled ? 0 : -1);
        else ui_text(ui, text, T_SMALL, t->text2, -1, size);
        Rect x = {b.x + b.w - 30, b.y + 8, 28, 28};
        char tip[64];
        snprintf(tip, sizeof tip, "%s", up ? tr("Stop and remove") : tr("Remove"));
        if (ui_icon_button(ui, ui_id(ui, "file-x-%d", i), x, IC_CLOSE, tip, BTN_SMALL)) gone = i;
        if (f->error) {
            ui_tooltip(ui, id, b, can_again(f) ? tr("Click to try again") : f->error); // what never came cannot be sent up again
            if (h.clicked && can_again(f)) file_again(c, i);
        } else ui_tooltip(ui, id, b, f->name);
        if (h.double_clicked && (f->path || f->was)) open_path(f->path ? f->path : f->was);
        ui_access(ui, id, b, "file", f->name, f->error ? f->error : size);
    }
    ui_scroll_end(ui, &sc);
    if (going != c->going) c->going = going, c->going_since = ui->now;
    if (busy) ui_repaint_in(ui, stalled ? 2 : .08);
    if (gone >= 0) file_remove(c, gone);
}

// ── A drag over the letter ──────────────────────────────────────
// Two blocks of stamps lie on the sheet; the one under the pointer turns yellow
static void block(UI *ui, Rect r, bool on, Icon ic, const char *title, const char *hint) {
    const Theme *t = ui->t;
    Color ground = on ? t->accent : t->dark ? mix(t->sheet, t->text, .10f) : mix(t->sheet, t->text, .06f), ink = on ? t->on_accent : t->text;
    dl_rect(ui->d, r, ground, 2);
    int nx = MAX(2, (int)(r.w / 11)), ny = MAX(2, (int)(r.h / 11));
    for (int i = 0; i <= nx; i++) for (int k = 0; k < 2; k++) dl_circle(ui->d, r.x + r.w * (float)i / (float)nx, r.y + (k ? r.h : 0), 3, t->sheet);
    for (int i = 1; i < ny; i++) for (int k = 0; k < 2; k++) dl_circle(ui->d, r.x + (k ? r.w : 0), r.y + r.h * (float)i / (float)ny, 3, t->sheet);
    bool wide = r.h < 110;
    float x = r.x + 24, y = r.y + r.h / 2 - (wide ? 18 : 6);
    if (wide) { dl_icon(ui->d, ic, x, r.y + r.h / 2 - 14, 28, ink); x += 44; }
    else dl_icon(ui->d, ic, x, y - 42, 28, ink);
    ui_text(ui, (Rect){x, y - 2, r.x + r.w - x - 16, 24}, T_HEAD, ink, -1, title);
    ui_text(ui, (Rect){x, y + 20, r.x + r.w - x - 16, 20}, T_BODY, on ? ink : t->text2, -1, hint);
}
static void drop_into(Composer *c, UI *ui, Rect r) {
    bool files = ui_drag_over(ui, r, "text/uri-list"), picture = !files && ui_drag_over(ui, r, "image/*");
    Rect in = inset(r, 20, 20), top = in, low = in;
    if (!c->d.plain) {
        top.h = (in.h - 14) * .56f;
        low.y = top.y + top.h + 14, low.h = in.y + in.h - low.y;
    }
    bool letter = !c->d.plain && ui->my < (top.y + top.h + low.y) / 2;
    if (files || picture) {
        dl_rect(ui->d, r, with_alpha(ui->t->sheet, .97f), 10);
        if (!c->d.plain) block(ui, top, letter, IC_IMAGE, tr("Put into the letter"), tr("Shown where the cursor is"));
        block(ui, low, !letter, IC_ATTACH, tr("Attach"), tr("Sent along as files"));
    }
    size_t n;
    const void *data = ui_drop(ui, r, "text/uri-list", &n);
    if (data) add_uris(c, data, n, letter);
    else if ((data = ui_drop(ui, r, "image/*", &n)) && n > 4) { // its first bytes say which kind it is
        bool jpeg = !memcmp(data, "\xFF\xD8", 2), gif = !memcmp(data, "GIF8", 4), webp = !memcmp(data, "RIFF", 4);
        add_picture(c, jpeg ? "image/jpeg" : gif ? "image/gif" : webp ? "image/webp" : "image/png", data, n, letter);
    }
    if (data) c->focus_next = 3;
}
void files_drop(Composer *c, UI *ui, Rect r) {
    ui_drop_for(ui, 3ull << 60 | (u32)c->num);
    drop_into(c, ui, r);
    ui_drop_for(ui, 0);
}
