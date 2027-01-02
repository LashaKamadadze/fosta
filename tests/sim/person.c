// Who sits in front of it: writes a letter, with Encrypt or without, sends it, starts the program again when it has died. And
// the rules that must hold whatever happens
#define script_run script_run_plain
#define Letter ReaderLetter // person.h has a Letter of its own
#include "app/script.c"
#undef Letter
#undef script_run
#include <unistd.h>
#include "jmap.h"
#include "js.h"
#include "person.h"
#include "pim/pim.h"
#include "mail/engine.h"
#include "mail/store.h"
#include "mail/draft_json.h"
#include "app/prefs.h"
static void looks_up(void);
#define settle(t) (settle(t), looks_up()) // whatever he waits for, he sees what comes up on the screen meanwhile
bool email_live(int id); // mail/model.h

#define P (W->person)
#define CERTAIN ((i64)(W->mood.fs == FS_EXT4 ? 6 : 31) * SECOND) // after so long a rename is on the disk, unasked
bool setting_up;

// ── The words, and where they must never be ─────────────────────
static void word_new(Word *w) {
    static const char a[] = "bcdfghjkmnpqrstvwxz", b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 12; i++) w->text[i] = a[dice(R_PERSON, sizeof a - 1)];
    strcpy(w->shapes[0], w->text);
    for (int off = 0; off < 3; off++) { // the characters that do not depend on what stands beside it
        u8 in[18] = {0};
        char out[25] = "";
        memcpy(in + off, w->text, 12);
        for (int i = 0; i < 18; i += 3) { u32 v = (u32)in[i] << 16 | (u32)in[i + 1] << 8 | in[i + 2]; for (int k = 0; k < 4; k++) out[i / 3 * 4 + k] = b64[v >> (18 - 6 * k) & 63]; }
        int from = (off * 8 + 5) / 6, to = (off + 12) * 8 / 6;
        snprintf(w->shapes[1 + off], sizeof w->shapes[0], "%.*s", to - from, out + from);
    }
}
static bool holds(const void *p, size_t n, const Word *w) { for (int s = 0; s < SHAPES; s++) if (memmem(p, n, w->shapes[s], strlen(w->shapes[s]))) return true; return false; }
static bool cut_since(i64 at);
static bool noted_not(const Letter *l) { // the power went before the disk had noted that Encrypt is on, and that had been said, or there had not been the time to say it: no later run can know of it
    bool at_the_switch = false;
    for (int i = W->life - 1; i > 0 && i < COUNT(W->ends); i--) if (W->ends[i] >= l->on_at && W->ends[i] - l->on_at < SECOND) at_the_switch = true;
    return (l->told_open || at_the_switch) && cut_since(l->on_at);
}
void watch_bytes(const char *where, const void *p, size_t n) {
    if (setting_up || !n || !P) return;
    const bool disk = where[4] == 'd';
    if (!disk && W->all_photos && memmem(p, n, "GPSLatitude=", 12)) wrong("where the photo was taken goes to the server");
    for (int i = 0; i < P->letters; i++) for (int k = 0; k < P->l[i].words; k++) {
        const Word *w = &P->l[i].w[k];
        if ((disk || w->secret) && holds(p, n, w)) wrong(disk ? "a word of \"%s\" lies on the disk as it is: %s" : "\"%s\" is to be encrypted, and a word of it goes to the server as it is: %s", P->l[i].subject, w->text);
    }
    for (int i = 0; i < P->letters; i++) {
        const File *f = &P->l[i].file;
        if (f->data.n && (disk || (f->secret && !(f->open && noted_not(&P->l[i])))) && holds(p, n, &f->w)) /* open: the very same file had hung at this letter with Encrypt off, so the order for it was from before the switch, and no later run could know better. What came only after it never goes as it is */ wrong(disk ? "the file of \"%s\" lies on the disk a second time, as it is" : "\"%s\" is to be encrypted, and its file goes to the server as it is", P->l[i].subject);
        for (int k = 0; k < f->n_old; k++) if ((disk || f->old[k].secret) && holds(p, n, &f->old[k].w)) wrong(disk ? "the file of the letter before \"%s\" lies on the disk a second time, as it is" : "the letter before \"%s\" was to be encrypted, and its file goes to the server as it is", P->l[i].subject);
    }
}

static bool in_letter(const Letter *l, const void *p, size_t n) { // is there anything secret of it in there?
    for (int k = 0; k < l->words; k++) if (l->w[k].secret && holds(p, n, &l->w[k])) return true;
    return l->file.secret && holds(p, n, &l->file.w);
}

// ── Whose, and which version ────────────────────────────────────
// A letter that was taken back and is changed says so in its subject: "Letter abc", "Letter abc 2", "Letter abc 3"
static bool its(const Letter *l, const char *subject) { size_t n = strlen(l->subject); return subject && !strncmp(subject, l->subject, n) && (!subject[n] || subject[n] == ' '); }
static int version_in(const Letter *l, const char *subject) { return subject[strlen(l->subject)] ? CLAMP(atoi(subject + strlen(l->subject)), 1, GOS) : 1; }
static bool unsure_went(const Letter *l) { for (int g = 0; g < GOS; g++) if (l->told_unsure >> g & 1 && (l->go[g].arrived[0] || l->go[g].arrived[1])) return true; return false; }
static Letter *letter_of(const char *subject) { for (int i = 0; i < P->letters; i++) if (its(&P->l[i], subject)) return &P->l[i]; return NULL; }
static Go *go_of(Letter *l) { return &l->go[l->ver - 1]; } // the version that lies on the table
static bool cut_after(i64 at) { for (int i = 0; i < MIN(W->n_cuts, COUNT(W->cuts)); i++) if (W->cuts[i] >= at && W->cuts[i] - at < CERTAIN) return true; return false; } // the power went before that was on the disk by itself
static const char *soon_cut(const Go *v) { for (int i = 0; i < MIN(W->n_cuts, COUNT(W->cuts)); i++) if (W->cuts[i] >= v->back_at && W->cuts[i] - v->back_at < 31 * SECOND) return ", for the power went within 30 seconds after that"; return ""; }
#define TIME_ENOUGH ((W->met[F_SLOW] ? 30 : 5) * SECOND) // to bring an order to the disk. One write or fsync takes up to 4 s while it is slow
static bool order_lost(i64 at) { // the power went when what was written into local.log at that moment was not certain yet, and the program had not had the time to make it so
    for (int i = 0; i < MIN(W->n_cuts, COUNT(W->cuts)); i++) if (W->cuts[i] >= at && W->sures[i] <= at && W->cuts[i] - at < TIME_ENOUGH) return true;
    return false;
}
static bool given_lost(i64 from, i64 at) { // the same of one that was there from `from` on, and was given to the disk no sooner than `at`
    for (int i = 0; i < MIN(W->n_cuts, COUNT(W->cuts)); i++) if (W->cuts[i] >= at && W->sures[i] <= at && W->cuts[i] - from < TIME_ENOUGH) return true;
    return false;
}
static bool has_gone(const Letter *l) { return l->go[l->ver - 1].arrived[0] > l->go[l->ver - 1].before[0]; } // it has arrived since Send, or Send again, was pressed last
static bool has_it(const Letter *l) { const Go *v = &l->go[l->ver - 1]; return has_gone(l) || (v->again && v->arrived[0] && (!l->copy || v->arrived[1])); } // or an earlier try of this very version has arrived after all, at everybody's: then Send again finds it in Sent, and rightly sends nothing
static bool has_gone_out(const Letter *l) { const Go *v = &l->go[l->ver - 1]; return has_gone(l) || (l->copy && v->arrived[1] > v->before[1]); } // to anybody
static bool went_since(const Letter *l) { const Go *v = &l->go[l->ver - 1]; for (int i = 0; i < 1 + l->copy; i++) if (v->arrived[i] > (v->again ? v->then[i] : v->before[i])) return true; return false; } // after "Send again" out of doubt: what had arrived before that he was told of
static bool has_file(const Letter *l, const Buf *words) { return words->p && l->file.data.n && memmem(words->p, words->n, l->file.data.p, l->file.data.n); }

// ── What arrives ────────────────────────────────────────────────
void person_delivered(const Parted *g) {
    if (!P) return;
    if (P->things) { things_delivered(g); return; }
    char *subject = mail_header(&g->raw, "Subject"), *type = mail_header(&g->raw, "Content-Type");
    Letter *l = letter_of(subject);
    if (!l) { wrong("a letter goes out that nobody wrote: %s", subject ? subject : ""); goto end; }
    const int who = str_starts(g->to, "beka") ? 0 : 1, ver = version_in(l, subject);
    Go *v = &l->go[ver - 1];
    if (!l->pressed && l->ever && !v->back && !v->allowed[who] && !l->both) l->both = true, wrong("\"%s\" is open again as if it had not been sent, and is on its way as well", l->subject);
    if (!v->pressed) wrong("\"%s\" goes out, and Send was not pressed", subject);
    const Mail *m = &W->server->mails.v[g->mail - 1];
    for (int i = 0; i < m->n_kw && !who; i++) if (str_starts(m->kw[i], "fosta-part-")) { wrong("the copy of \"%s\" for Bcc goes to %s as well", l->subject, g->to); goto end; }
    // An earlier try that nobody knew the end of may still come, whatever becomes of the later one: that was said. It is known by its own submission, which is of its own letter on the server:
    // each Send puts one there, and those that were there when he pressed Send again are the earlier ones. Once for each of them and each person, and never for a later one
    for (int i = 0; i < l->n_earlier; i++) if (l->earlier[i].mail == g->mail && !l->earlier[i].came[who]) { l->earlier[i].came[who] = true; if (v->arrived[who] >= v->allowed[who]) v->allowed[who]++; break; }
    if (++v->arrived[who] > v->allowed[who]) wrong(l->both ? "\"%s\" is open again as if it had not been sent, and is on its way as well: so it was sent again, and arrives a second time at %s"
        : v->undone == 2 ? "\"%s\" was taken back while it waited for the connection, and it goes to %s all the same%s" : v->undone ? "\"%s\" was taken back, and that was shown, and it goes to %s all the same%s" : "\"%s\" arrives a second time at %s", l->subject, g->to, soon_cut(v));
    if (l->on != !!str_ifind(type, "multipart/encrypted")) wrong(l->on ? "\"%s\" goes out without being encrypted (%s)" : "\"%s\" goes out encrypted, and nobody wanted that (%s)", l->subject, type ? type : "");
    if (!l->on) {
        Buf words = {0};
        mail_words(&g->raw, &words);
        buf_ch(&words, 0);
        for (int i = 0; i < v->words; i++) if (!memmem(words.p, words.n, l->w[i].text, strlen(l->w[i].text))) { wrong("\"%s\" arrives without its word %d, %s", l->subject, i + 1, l->w[i].text); break; }
        for (int i = 0; i < P->letters; i++) for (int k = 0; &P->l[i] != l && k < P->l[i].typed; k++) if (memmem(words.p, words.n, P->l[i].w[k].text, strlen(P->l[i].w[k].text))) { wrong("\"%s\" arrives with a word that was typed for another letter", l->subject); break; }
        if (v->file && !has_file(l, &words)) wrong("\"%s\" arrives without its file, or with another", l->subject);
        if (!v->file && has_file(l, &words)) wrong("\"%s\" arrives with its file, which had been taken out", l->subject);
        buf_free(&words);
    }
end:
    free(subject), free(type);
}

void person_twice(int mail, double seconds) {
    char *subject = P && !setting_up ? mail_header(&W->server->mails.v[mail - 1].raw, "Subject") : NULL;
    const Letter *l = subject ? letter_of(subject) : NULL;
    free(subject);
    // After a power cut nobody may know of the first; and sent again out of doubt it is a new order, which leaves the late one of the old (jmap_send.c)
    if (l && !W->n_cuts && !l->decided) wrong("a draft is put on the server a second time, though the first, m%d, had been there for %.1f s, and the program had asked since", mail, seconds);
}

// ── A file beside the letter ────────────────────────────────────
static const char *path_named(const char *name) { static char p[100]; snprintf(p, sizeof p, "/home/sim/files/%s", name); return p; }
static const char *file_path(const Letter *l) { return path_named(l->file.name); }
// Called .scan: a picture would be put into the text, and these files lie beside it. A JPEG as small as they get: a frame of one pixel, and then the picture. Behind its first two bytes stands what the camera wrote
static const char SHOWS[] = "\xFF\xD8\xFF\xC0\0\x0B\x08\0\1\0\1\1\1\x11\0\xFF\xDA\0\x08\1\1\0\0\x3F\0", SAYS[] = "\xFF\xE1\0\x66http://ns.adobe.com/xap/1.0/\0<x exif:GPSLatitude=\"41,42.9N\" exif:GPSLongitude=\"44,49.6E\"/>          ";
_Static_assert(sizeof SAYS - 1 == 2 + 0x66);
static void file_put(const Letter *l) { // what lies on the disk. As a photo it has the place in it, and the letter is to have it without: f->data
    const File *f = &l->file;
    Bytes b = {0};
    if (W->all_photos) bytes_set(&b, f->data.p, 2), bytes_add(&b, SAYS, sizeof SAYS - 1), bytes_add(&b, f->data.p + 2, f->data.n - 2);
    else bytes_set(&b, f->data.p, f->data.n);
    disk_put(file_path(l), b.p, b.n, 0600);
}
static void file_new(Letter *l, int no) {
    static const char *const ends[] = {"pdf", "zip", "txt", "odt"};
    static const int sizes[] = {30, 3000, 40000, 300000};
    File *f = &l->file;
    const char more[2] = {l->anew ? l->subject[7] : 0}; // what he writes anew gets another file, and the one of before stays where it is
    if (l->anew) snprintf(f->was, sizeof f->was, "%s", f->name);
    snprintf(f->name, sizeof f->name, "file %d%s.%s", no + 1, more, ends[dice(R_PERSON, 4)]);
    word_new(&f->w);
    if (W->all_photos) snprintf(f->name, sizeof f->name, "file %d%s.scan", no + 1, more), bytes_set(&f->data, SHOWS, sizeof SHOWS - 1), bytes_add(&f->data, f->w.text, strlen(f->w.text));
    else bytes_set(&f->data, f->w.text, strlen(f->w.text));
    for (int n = 1 + dice(R_PERSON, sizes[dice(R_PERSON, 4)]); n > 0; n -= 8) { u64 v = dice64(R_PERSON); if (W->all_photos) v &= 0x7F7F7F7F7F7F7F7Full; bytes_add(&f->data, &v, 8); } // in a JPEG 0xFF would begin something else
    if (W->all_photos) bytes_add(&f->data, "\xFF\xD9", 2);
    f->after = dice(R_PERSON, l->words + 1);
    f->goes = !dice(R_PERSON, 3);
    file_put(l);
}

// ── What this seed is like ──────────────────────────────────────
static void plan(int i, Fault kind, int at, u32 arg) { W->plan[i] = (Plan){.kind = kind, .at = at, .arg = arg}; }
void choices_new(void);
// Drafts that after a start stood in the program and not on the server yet, or there and not in the program, for there was no connection: each has to be in both when all is at rest. Made once, before the
// first life, for all of them
typedef struct { int n; Letter v[40]; } Owed;
static Owed *owed;
void choices_play(void);
void person_new(bool sweep) {
    Person *p = W->person = w_alloc(sizeof *p);
    owed = w_alloc(sizeof *owed);
    p->kind = !sweep && !dice(R_PERSON, 12);
    if (W->all_moves) p->kind = 2;
    if (W->all_choices) p->kind = 3;
    if (W->all_cards || W->all_events) p->kind = 4;
    p->letters = sweep || dice(R_PERSON, 4) ? 1 : 2;
    for (int i = 0; i < p->letters; i++) {
        Letter *l = &p->l[i];
        snprintf(l->subject, sizeof l->subject, "Letter %c%c%c", 'a' + dice(R_PERSON, 26), 'a' + dice(R_PERSON, 26), 'a' + i);
        l->words = 2 + dice(R_PERSON, WORDS - 2);
        for (int k = 0; k < l->words; k++) word_new(&l->w[k]);
        l->encrypt = dice(R_PERSON, 3);
        l->encrypt_at = l->encrypt == 2 ? 1 + dice(R_PERSON, l->words) : 0;
        l->copy = !dice(R_PERSON, 4);
        l->ver = 1;
        if (!dice(R_PERSON, 3)) file_new(l, i);
        l->undo_after = dice(R_PERSON, 3) ? 0 : dice(R_PERSON, 3) ? between(R_PERSON, .1, 1.1) : between(R_PERSON, 1, 5); // a part of the time that there is for it; or later, where the program still offers it
    }
    static const double paces[] = {.03, .3, 1.2, 4};
    p->pace = paces[dice(R_PERSON, 4)];
    p->wait_first = dice(R_PERSON, 3) ? between(R_PERSON, 1, 4) : between(R_PERSON, 0, .3);
    p->quit_after = dice(R_PERSON, 4) ? 0 : between(R_PERSON, .1, 9);
    static const int undos[] = {0, 3, 5, 10};
    p->undo = undos[dice(R_PERSON, 4)];
    p->arm = dice(R_PERSON, 3) ? 1 : 0;
    char set[80];
    disk_put("/home/sim/config/fosta/settings", set, (size_t)snprintf(set, sizeof set, "undo_send = %d\n", p->undo), 0600);
    static const double stays[] = {1, .98, .9, .5};
    W->mood.stay = stays[dice(R_ORDER, 4)];
    W->mood.ranks = !dice(R_ORDER, 3);
    static const int slow[] = {0, 0, 0, 0, 1, 2};
    W->mood.slowness = slow[dice(R_TIME, 6)];
    W->mood.hiccups = !dice(R_TIME, 4);
    W->mood.short_io = !dice(R_NET, 3);
    W->mood.late = dice(R_NET, 3) ? 0 : .3;
    static const Fs often[] = {FS_EXT4, FS_EXT4, FS_BTRFS, FS_BTRFS, FS_ANY};
    W->mood.fs = W->only_fs ? (Fs)(W->only_fs - 1) : often[dice(R_DISK, 5)];
    W->mood.secret_slow = p->kind == 1 && dice(R_PERSON, 2) ? between(R_PERSON, .5, 6) : dice(R_PERSON, 5) ? 0 : between(R_PERSON, .05, 2);
    W->server->style = dice(R_SERVER, 2);
    W->server->chunks = !dice(R_SERVER, 4);
    static const double idles[] = {0, 0, .4, 5, 30, 75};
    W->mood.idle = idles[dice(R_NET, 6)];
    if (p->kind == 2) moves_new();
    if (p->kind == 3) choices_new();
    if (p->kind == 4) things_new();
    if (sweep) return;
    if (p->kind >= 2) W->mood.rot = false; else
    if ((W->mood.rot = !dice(R_ROT, 6) || W->all_rot)) server_post(5 + dice(R_ROT, 30));
    W->server->cranky = dice(R_SERVER, 8) ? 0 : .12;
    if (W->all_encrypt) { // every run is about the open version that lies on the server when Encrypt comes
        for (int i = 0; i < p->letters; i++) if (p->l[i].words > 2) p->l[i].encrypt = 2, p->l[i].encrypt_at = 2 + dice(R_FILE, p->l[i].words - 1);
        p->pace = dice(R_FILE, 2) ? 1.2 + 2 * dice(R_FILE, 3) : .1, p->arm = 0; // fast: no version has gone up yet, and only the copy on this disk can say that it is to be encrypted
        W->server->stubborn = dice(R_FILE, 4) ? between(R_FILE, .2, .9) : 0;
    }
    W->mood.requests = dice(R_FAULT, 3) ? 0 : .15;
    W->mood.doubt = dice(R_FAULT, 3) ? 0 : .8;
    W->server->forgets = dice(R_SERVER, 4) ? 0 : 3600 * SECOND; // what was uploaded and not used. RFC 8620, 6.1: not before an hour has passed
    if (W->all_files || (W->seed > 2000000 && !dice(R_FILE, 4))) { // a run about files. Not below two million: with these seeds defects are filed, and they stay as they were
        W->mood.files = true;
        static const double ups[] = {0, 2, 20, 60}; // milliseconds for a thousand bytes
        W->mood.up = ups[dice(R_FILE, 4)];
        if (dice(R_FILE, 2)) W->server->forgets = (i64)(between(R_FILE, 5, 300) * 1e9); // sooner than an hour a server may when it is full
        if (p->letters == 1 && dice(R_FILE, 3)) {
            p->letters = 2, p->l[1] = p->l[0], p->l[1].file = (File){0};
            Letter *l = &p->l[1];
            l->subject[strlen(l->subject) - 1] = 'b', l->undo_after = 0;
            for (int k = 0; k < l->words; k++) word_new(&l->w[k]);
        }
        const bool same = p->letters == 2 && dice(R_FILE, 3); // the same file for both, and then neither is encrypted: else nobody could say whose it is on the wire
        for (int i = 0; i < p->letters; i++) {
            File *f = &p->l[i].file;
            if (i && same) {
                snprintf(f->name, sizeof f->name, "%s", p->l[0].file.name), f->name[5] = '2';
                f->w = p->l[0].file.w, f->data = (Bytes){0}, bytes_set(&f->data, p->l[0].file.data.p, p->l[0].file.data.n), f->after = dice(R_FILE, p->l[i].words + 1), f->goes = false;
                file_put(&p->l[i]);
            } else if (!f->data.n || i) file_new(&p->l[i], i);
            if (same) p->l[i].encrypt = 0, p->l[i].encrypt_at = 0;
            f->out = dice(R_FILE, 3) ? 0 : dice(R_FILE, 2) ? between(R_FILE, .01, .6) : between(R_FILE, .6, 6);
        }
    }
    const int n = dice(R_FAULT, 4);
    if (W->all_rot) plan(PLANS - 1, F_KILL, 1 + dice(R_ROT, 60), (u32)dice64(R_ROT) & 0xFFFFFF);
    if (W->all_full && p->kind >= 3) plan(PLANS - 3, F_FULL, 1 + dice(R_ROT, 120), (u32)dice64(R_ROT) & 0xFFFFFF);
    if (W->all_slow) {
        const int at = 1 + dice(R_ROT, 150);
        plan(PLANS - 2, F_SLOW, at, 40 + (u32)dice(R_ROT, 57));
        if (dice(R_ROT, 4)) plan(PLANS - 1, dice(R_ROT, 2) ? F_CUT : F_KILL, at + 1 + dice(R_ROT, 40), (u32)dice64(R_ROT) & 0xFFFFFF);
    }
    for (int i = 0; i < n; i++) { // most of them end the program: that is what it is least ready for
        const int d = dice(R_FAULT, 10);
        const Fault kind = d < 4 ? F_KILL : d < 6 ? F_CUT : 1 + (Fault)dice(R_FAULT, F_KINDS - 1);
        plan(i, kind, 1 + dice(R_FAULT, dice(R_FAULT, 2) ? 40 : 200), (u32)dice64(R_FAULT) & 0xFFFFFF);
    }
}

// ── What stands on the screen ───────────────────────────────────
static bool there(const char *name, const char *role, double seconds) {
    Rect r;
    for (double end = now_s() + seconds;; settle(.02)) {
        if (app.ui && ui_access_find(app.ui, name, role, &r)) return true;
        if (now_s() >= end || app_run.quitting) return false;
    }
}
static void screen(void) {
    int n = 0;
    const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &n) : NULL;
    for (int i = 0; i < n; i++) say("on the screen: \"%s\" %s %s", v[i].name ? v[i].name : "", v[i].role ? v[i].role : "", v[i].value ? v[i].value : "");
    for (int i = 0; i < outbox_count(); i++) { OutItem o = outbox_at(i); say("in the outbox: \"%s\", state %d, doubt %d, begun %d, shown as %d (%s), copies %d", o.subject, o.state, o.doubt, o.begun, o.email, email_get(o.email) ? email_get(o.email)->jid : "", outbox_copies(o.email).id); }
}
static bool click(const char *name, const char *role);
static void sees(void);
static bool click(const char *name, const char *role) {
    if (!there(name, role, 3)) {
        screen();
        say("person: \"%s\" %s is not on the screen", name, role ? role : "");
        return false;
    }
    Rect r;
    ui_access_find(app.ui, name, role, &r);
    send_motion(r.x + r.w / 2, r.y + r.h / 2, 0);
    send_click(BTN_LEFT, 1, 0);
    return true;
}
static bool click_still(const char *name, const char *role) { // where it stays: a window that was just opened moves into its place
    Rect was = {0}, is = {0};
    for (int still = 0, i = 0; i < 60 && still < 6 && !app_run.quitting; i++) {
        settle(.05);
        still = app.ui && ui_access_find(app.ui, name, role, &is) && is.x == was.x && is.y == was.y ? still + 1 : 0, was = is;
    }
    return click(name, role);
}
static void sees(void);
static void types(const char *s) { // all of a word at once, as from another keyboard or a program that dictates
    headless_event(app.win, &(Event){.type = EV_TEXT, .text = s});
    taken(.02);
    sees();
}
static Composer *open_letter(const Letter *l) {
    for (int i = 0; i < app.composers.n; i++) { Composer *c = app.composers.v[i]; if (!c->dead && c->sent_at <= 0 && its(l, c->subject.p)) return c; }
    return NULL;
}
static bool opens_soon; // in this life he has read that the disk is slow, and that a letter opens in a moment: also while something else kept him
static void sees(void) { // what stands at a letter that was sent, also while he is busy with the next one
    opens_soon |= there("The disk is slow. The letter opens in a moment.", "alert", 0);
    for (int i = 0; i < P->letters; i++) {
        Letter *l = &P->l[i];
        const Composer *c = l->state == L_PRESSED ? open_letter(l) : NULL;
        const Composer *w = l->state == L_WRITING && l->on ? open_letter(l) : NULL;
        if (w && w->place != PLACE_TAB && there("The disk has not noted yet that Encrypt is on. If the computer goes off now, the letter may come back without it.", "status", 0)) l->told_open = true;
        const Composer *b = l->beside ? open_letter(l) : NULL;
        const Composer *b_ = l->state == L_NEW || l->beside_life == W->life ? NULL : open_letter(l); // at the start, or at the foot of the letter when it lies open
        if (b_ && b_->beside && (there("A newer version of this letter is in Drafts.", "alert", 0) || (b_->place != PLACE_TAB && there("A newer version of this letter is in Drafts.", "status", 0)))) l->beside++, l->beside_life = W->life, say("person: is told that a newer version of \"%s\" is in Drafts", l->subject);
        if (b && b->d.encrypt && b->place != PLACE_TAB && there("An unencrypted copy of this letter may be in Drafts. Look there, and delete it.", "status", 0)) l->told_copy = true;
        if (c) l->asked |= c->told || ((c->checking || c->seal_ask) && !c->hushed), l->noted |= c->unsent_shown;
    }
}
void person_last_look(void) { if (P && !setting_up && app.ui && !app_run.quitting) sees(); }
static void looks_up(void) { person_last_look(); }
static int words_in(const Letter *l, const char *text) { int n = 0; while (text && n < l->typed && strstr(text, l->w[n].text)) n++; return n; } // from the first on, without a gap
static int words_open(const Letter *l) { Composer *c = open_letter(l); Buf b = {0}; if (!c) return -1; editor_text(c->ed, &b); int n = words_in(l, b.p); buf_free(&b); return n; }
static bool in_outbox(const Letter *l, OutItem *out) { for (int i = 0; i < outbox_count(); i++) { OutItem o = outbox_at(i); if (its(l, o.subject)) { if (out) *out = o; return true; } } return false; }
static bool looking; // after a start: nothing is pressed before the person has seen what there is
static i64 ready_at, line_at; // since when the program knows in this life who writes; and since when it is through with connecting
static void power_goes(int at) { // SIM_AT: once in a run
    if (W->at != at || W->quiet_faults || W->n_cuts) return;
    say("person: the power goes in this very moment");
    life_ends(END_CUT);
}
// SIM_AT=still: the window stands still for two and a half seconds in the moment in which a letter goes into the outbox, as at the end of the program, and the disk is well meanwhile. Then
// nobody may read that the letter is not saved: that is said only when the disk has had the time, and the window as well
static void stands_still(void *user) {
    (void)user;
    for (int i = 0; P && !setting_up && W->at == 4 && i < P->letters; i++) {
        Letter *l = &P->l[i];
        if (l->state != L_PRESSED || l->stood == l->pressed || !in_outbox(l, NULL)) continue;
        l->stood = l->pressed;
        say("person: the window stands still");
        usleep(2500000);
    }
}
static void fronts_look(void);
static void note_kept(void) { // what the program calls kept it has to bring back; and what it tells is heard
    fronts_look();
    if (!ready_at && account_count() && account_at(0)->identities.n) ready_at = W->now;
    if (!account_count() || account_at(0)->state == ACC_CONNECTING || account_at(0)->state == ACC_ERROR) line_at = 0; // ERROR: the server has a problem (624)
    else if (!line_at) line_at = W->now;
    const Account *a = account_count() ? account_at(0) : NULL;
    if (a && a->error && strstr(a->error, "Bcc")) for (int i = 0; i < P->letters; i++) P->l[i].told_bcc |= P->l[i].state == L_PRESSED && P->l[i].copy;
    if (a && a->error && strstr(a->error, "unencrypted copy") && !P->told_open) P->told_open = true, say("person: is told: %s", a->error); // it excuses nothing
    for (int i = 0; i < P->letters; i++) {
        Letter *l = &P->l[i];
        Composer *c = open_letter(l);
        sees();
        if (l->state != L_WRITING) c = NULL;
        if (c && c->place != PLACE_TAB && there("Not saved: the disk is full", "status", 0)) l->unsaved_ver = l->ver; else if (c && keep_state(c->num) == KEEP_DONE) { l->unsaved_ver = 0; if (c->d.encrypt) l->told_open = false; }
        if (!looking) for (l->old = l->was_old; l->old < l->typed && l->w[l->old].life == W->life && l->w[l->old].typed < W->now - 9 * SECOND;) l->old++; // a letter is saved five seconds after the first change at the latest
        OutItem o;
        if (l->state == L_PRESSED && in_outbox(l, &o) && o.state == 2 && o.doubt) l->doubted = true;
        if (l->state == L_PRESSED && in_outbox(l, &o) && version_in(l, o.subject) == l->ver) {
            if (!l->out_at) l->out_at = W->now;
            if (mail_kept() && mail_sent_kept(mail_sent_as(o.id))) { if (!l->taken) l->taken_life = W->life, l->taken_at = W->now; l->taken = true; }
        }
        if (P->letters == 1 && l->state != L_NEW && !l->copied && !looking && l->typed) l->copied = disk_has_copy(l->w[0].typed + TIME_ENOUGH); // one from before the first word may have no subject either, and then nobody can tell whose it is; and while the disk is slow such a one is still being written long after; not right after a start: then the old store stands there as if it had the key
        if (l->taken && l->file.goes && !l->file.away && in_outbox(l, &o) && o.state != 2 && mail_kept() && (l->told_sent || W->now - l->pressed_last > CERTAIN)) l->file.away = true, disk_remove(file_path(l)), say("person: deletes \"%s\", it is on its way", l->file.name), power_goes(3);
        int waiting = 0, rests = 0; // rests: it says there that it was not sent, and it goes only when he says so. After a start that is shown until the copy of the letter is read, and then the letter is open instead
        for (int k = 0; k < outbox_count(); k++) if (its(l, outbox_at(k).subject)) { if (outbox_at(k).state == 2) rests++; else waiting++; }
        if (!rests || l->state != L_WRITING || !c || keep_state(c->num) != KEEP_DONE) l->twice_at = 0; else if (!l->twice_at) l->twice_at = W->now;
        if ((waiting + rests > 1 || (l->twice_at && W->now - l->twice_at > 10 * SECOND) || (waiting && !looking && (l->state == L_WRITING || (W->life > 1 && open_letter(l) && !open_letter(l)->sealing && !open_letter(l)->wait_files)))) && !l->both) l->both = true, wrong("\"%s\" is open again as if it had not been sent, and is on its way as well", l->subject); // the outbox was read later than the open letters, and Send had been pressed again
        if (!c || c->dirty || keep_state(c->num) != KEEP_DONE) continue;
        int n = words_open(l);
        if (n && c->changed_at * 1e9 < (double)l->w[n - 1].typed) continue; // the last word has not been noticed yet
        if (l->file.on && !l->file.leaves && !l->file.kept && c->d.files.n && !keep_bare(c->num) && (!l->typed || c->changed_at * 1e9 >= (double)l->file.w.typed)) l->file.kept = true;
        // One in four who tidy up does it already then: "Saved here" stands there. Where it says "A file has no copy. Leave it where it is" he leaves it: that is not called kept (keep_bare)
        if (l->file.kept && !l->file.away && ((W->at == 3 && W->all_full) || (l->file.goes && hash_bytes(&W->seed, sizeof W->seed, 1131) % 4 == 0))) l->file.away = true, disk_remove(file_path(l)), say("person: deletes \"%s\", the letter is saved", l->file.name), power_goes(3);
        if (n > l->kept) l->kept = n, l->kept_at = W->now, say("person: \"%s\" is called kept with %d words", l->subject, n);
    }
}

// ── What is told has to be true ─────────────────────────────────
// Every text that says that something was refused, failed or is gone is held against what the simulator knows. One that is not in this table
// breaks the rule as well: whoever writes a new one says here when it is true
int person_sends(int mail) {
    char *subject = P && !setting_up && mail > 0 && mail <= W->server->mails.n ? mail_header(&W->server->mails.v[mail - 1].raw, "Subject") : NULL;
    Letter *l = subject ? letter_of(subject) : NULL;
    free(subject);
    if (!l) return 0;
    const Mail *m = &W->server->mails.v[mail - 1];
    bool part = false; // the copy for dato. Without one they go together
    for (int i = 0; i < m->n_kw; i++) part |= str_starts(m->kw[i], "fosta-part-");
    l->air[part]++;
    return (int)(l - P->l) * 2 + part + 1;
}
void person_answered(int sends) { Letter *l = &P->l[(sends - 1) / 2]; l->air[(sends - 1) % 2]--, l->air_life[(sends - 1) % 2] = W->life; }
static bool lately(i64 at, double seconds) { return at && (double)(W->now - at) < seconds * 1e9; }
static bool sealed_here(const Letter *l) { // among the copies from when it was sent, of whatever version
    const Composer *c = open_letter(l);
    char name[80];
    for (int rev = 0; c && *c->d.letter && rev <= c->d.rev; rev++) for (int i = 0; i < 3; i++) { kept_back_name(c->d.letter, rev, i, name); if (jmap_kept_has(name)) return true; }
    for (int i = 0; c && i < c->d.files.n; i++) if (mail_kept_there(c->d.files.v[i].kept) || mail_kept_there(c->d.files.v[i].blob)) return true; // brought from the open draft
    return false;
}
static bool still_there(const Letter *l, bool here) { // the file: where it lay, or on the server. here: what the program itself has of it; the name of an upload from before Encrypt it does not know any more
    if (disk_find(file_path(l)) >= 0 || (here && sealed_here(l))) return true;
    for (int i = 0; i < P->letters; i++) { // the same bytes went up for another letter: what lies on the server may be that one's
        const Letter *o = &P->l[i];
        if (o != l && l->file.data.n && o->file.data.n == l->file.data.n && !memcmp(o->file.data.p, l->file.data.p, o->file.data.n)) return false;
    }
    for (int i = 0; i < W->server->blobs.n && !here && !l->anew; i++) { const Blob *b = &W->server->blobs.v[i]; if (b->data.n == l->file.data.n && !memcmp(b->data.p, l->file.data.p, b->data.n) && (!W->server->forgets || b->at + W->server->forgets > W->now)) return true; } // anew: or that of the letter written in its place
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        if (m->gone || !l->file.data.n) continue;
        Buf b = {0};
        mail_words(&m->raw, &b);
        const bool has = has_file(l, &b);
        buf_free(&b);
        if (has) return true;
    }
    return false;
}
#define SAYS(x) str_ifind(text, x)
#define T_ (W->person ? W->person->things : NULL)
static const char *things_untrue(const char *text);
static const char *untrue(const char *text, Letter *l) { // NULL: it is so. l: whose letter it is said of, or NULL
    bool any_gone = false, any_back = false, any_copy = false, any_there = false, any_here = false;
    for (int i = 0; i < P->letters; i++) {
        const Letter *k = &P->l[i];
        for (int g = 0; g < GOS; g++) any_gone |= k->go[g].arrived[0] || k->go[g].arrived[1];
        any_back |= k->wants_back != 0;
        any_copy |= k->copy && k->go[k->ver - 1].arrived[1] <= k->go[k->ver - 1].before[1];
        any_there |= k->file.data.n && (SAYS(k->file.name) || (SAYS("This file") && (!l || k == l))) && still_there(k, SAYS("This file is no longer there") || SAYS("This file cannot be read"));
        any_there |= *k->file.was && SAYS(k->file.was) && disk_find(path_named(k->file.was)) >= 0;
        any_here |= k->file.data.n && SAYS(k->file.name) && disk_find(file_path(k)) >= 0;
    }
    if (T_) { const char *is = things_untrue(text); if (!is || *is) return is; }
    if (SAYS("localhost ") || SAYS("There is no connection") || SAYS("There is no network connection") || SAYS("You are offline")) 
        return lately(W->bad_wire, 300) || (SAYS("stays open") && account_count() && account_at(0)->state != ACC_OK) ? NULL : "nothing had been wrong with the connection for five minutes"; // open: a server that is in trouble will do for that
    if (W->all_busy && SAYS("serverUnavailable") && !SAYS("The draft was not saved")) return "a server that was busy for some minutes has cost the person an order"; // a draft that is not saved yet stays, and goes up again (stays, jmap_send.c)
    if (SAYS("The server is busy") || SAYS("The server has a problem") || SAYS("takes no more letters") || SAYS("serverUnavailable")) return lately(W->bad_server, 1200) ? NULL : "the server had not said so";
    if (SAYS("does not say whether it has all of this letter") || SAYS("The server gave no answer to this")) return lately(W->bad_server, 3600) ? NULL : "it had answered everything"; // (1192)
    if (SAYS("cannot tell whether it arrived")) {
        const Go *v = l ? go_of(l) : NULL;
        const bool copy = SAYS("Bcc copy");
        // Only the first doubt of a letter is tested: an order whose answer never came stays without one
        if (l && l->air[copy] <= 0 && l->air_life[copy] == W->life) return "the server's answer had come";
        if (l && !l->air[copy] && !l->air_life[copy] && l->life == W->life) return "nobody had been asked to send it";
        if (l && (SAYS("It has gone to beka") ? !v->arrived[0] : SAYS("It has gone to") && !v->arrived[1])) return "he had not got it";
        if (l && SAYS("Bcc copy for") && !SAYS("Bcc copy for dato")) return "he was not in Bcc";
        return l && SAYS("The letter itself went out") && !v->arrived[0] ? "beka had not got it" : NULL;
    }
    if (SAYS("You took this letter back")) return any_back ? NULL : "nobody had taken one back"; // which one: the Undo on the screen is that of the letter sent last
    if (SAYS("was to be signed or encrypted") || SAYS("closed before this letter was ready to go")) return l && !l->on ? "it was not to be" : l && !l->hurt && !W->met[F_FULL] ? "the program had had the time to keep what it had made" : NULL; // on a full disk there is no room for that
    if (SAYS("This file cannot be read")) return any_there ? "it can" : NULL; // neither where it was taken from nor in a copy of ours
    if (SAYS("is no longer there") || SAYS("file is no longer on the server")) return any_there ? "it is" : NULL;
    if (SAYS("keyring is locked")) return "there is no keyring here";
    if (SAYS("the disk is full and cannot note it")) return W->met[F_FULL] ? NULL : "it never was"; // (1125)
    if (SAYS("called this letter off, but the disk is slow")) return W->met[F_FULL] || W->met[F_SLOW] || W->mood.hiccups ? NULL : "the disk was well";
    if (SAYS("has not noted yet that a file was taken out")) return W->met[F_FULL] || W->met[F_SLOW] || W->mood.hiccups ? NULL : "the disk was well";
    if (SAYS("has not noted yet that Encrypt is on")) return W->met[F_FULL] || W->met[F_SLOW] || W->mood.hiccups ? NULL : "the disk was well";
    if (SAYS("is not saved on the disk yet")) return W->met[F_FULL] || W->met[F_SLOW] || W->mood.hiccups || W->mood.slowness > 1 ? NULL : "the disk was well";
    if (SAYS("The disk is slow")) return W->met[F_SLOW] || W->mood.hiccups ? NULL : "it was not";
    if (SAYS("The disk is full")) return W->met[F_FULL] ? NULL : "it never was";
    if (SAYS("cannot tell whether it is still the same")) return (W->met[F_FULL] || W->n_cuts) && W->life > 1 ? NULL : "the disk had taken everything"; // the order was on it, and what is known of the letter was not
    if (SAYS("does not answer one of your changes")) return W->met[F_REQ_SILENT] + W->met[F_REQ_LATE] + W->met[F_DOWN] > 1 ? NULL : "it had answered"; // (1130)
    if (SAYS("waiting letters cannot be opened") || SAYS("holds only until Fosta closes")) return W->met[F_FULL] ? NULL : "the disk had never failed"; // (638, 647)
    if (SAYS("is not on this computer")) return any_here ? "it is" : NULL;
    if (SAYS("has changed since it was attached")) return "nobody changes a file here";
    if (SAYS("lost what was uploaded") || SAYS("lost a letter before sending")) return W->server->forgets && W->server->forgets < 3600 * SECOND ? NULL : "the server had forgotten nothing"; // (588)
    if (SAYS("already been sent") || SAYS("the letter has been sent")) return any_gone ? NULL : "nothing had gone out";
    if (SAYS("finished letter is no longer on this computer")) return !l || l->hurt || W->met[F_FULL] || go_of(l)->filed ? NULL : "the disk had never been full"; // filed: let be, and with that it goes; a power cut right then forgets only that
    if (SAYS("A newer version of this letter is in Drafts")) { for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead && app.composers.v[i]->beside) return NULL; return "no letter came back older"; }
    if (SAYS("unencrypted copy of this draft") || SAYS("is in Drafts, unencrypted")) {
        for (int i = 0; i < W->server->mails.n; i++) if (!W->server->mails.v[i].gone && mail_has(&W->server->mails.v[i], "$draft")) return NULL;
        return lately(W->bad_server, 300) ? NULL : "there is none"; // else it could not find out, and rather says so
    }
    if (SAYS("The server refused this")) { // whoever asks why finds it in the log: a file that went up was forgotten there twice
        if (!(l ? W->refused && W->refused >= l->w[0].typed : lately(W->refused, 1200))) return "the server had refused nothing";
        return l && SAYS("An earlier try may have arrived") && !l->doubted && !go_of(l)->arrived[0] && !go_of(l)->arrived[1] ? "there had been no doubt about one" : NULL;
    }
    if (SAYS("gone from the keyring")) return "it had been there"; // also after a power cut: a key is certain before anything is sealed with it (565, 612)
    if (SAYS("Not everybody in Bcc has this letter") || SAYS("went out, but not to everybody")) return any_copy ? NULL : "everybody has it";
    if (SAYS("could not be checked for a location")) return lately(W->bad_wire, 300) || lately(W->bad_server, 300) ? NULL : "nothing had been wrong"; // the file is on the server, and has to be fetched for that: it is looked at again when there is a line
    if (SAYS("could not be uploaded") || SAYS("Try it again or remove it")) return lately(W->bad_wire, 300) || lately(W->bad_server, 300) ? NULL : "nothing had been wrong";
    if (SAYS("password for dato@example.org was not found")) return P->choices && (!P->choices->up || W->met[F_FULL]) ? NULL : "it had been saved"; // the program was killed before the keyring had it, or a full disk took neither it nor the list without that account, and this was said
    if (SAYS("password for ana@example.org was not found")) return P->kind == 1 ? NULL : "it had been saved long ago"; // first_day asks more
    if (SAYS("has a problem just now")) return lately(MAX(W->bad_wire, W->bad_server), 540) ? NULL : "nothing had been wrong for 540 s"; // as long as an account may say so (listens)
    if (SAYS("is still connecting")) return ready_at && W->now - ready_at > 2 * SECOND && line_at && W->now - line_at > 2 * SECOND ? "it was" : NULL; // it knows them from the disk before the line is there (566)
    if (SAYS("closes the connection after every answer")) return W->all_closes || (W->mood.idle > 0 && W->mood.idle < 1) ? NULL : "it does not"; // one that waits for less than a second is as good as that: nothing could follow over the same one
    return "the simulator does not know when that is so: say it in untrue(), person.c";
}
static void hears(Letter *l, const char *text) {
    static u64 heard[300]; // in this life
    static int n;
    if (!text || !*text) return;
    const u64 key = hash_str(text) + (l ? (u64)(l - P->l + 1) * 64 + (u64)l->ver : 0) + (l ? (u64)l->decided * 1024 + (u64)l->pressed : 0);
    for (int i = 0; i < n; i++) if (heard[i] == key) return;
    if (n < COUNT(heard)) heard[n++] = key;
    say("person: is told: %s", text);
    for (int i = 0; i < P->letters; i++) if ((strstr(text, "the disk is full and cannot note it") || strstr(text, "the disk is slow and has not noted it yet")) && strstr(text, P->l[i].subject)) P->l[i].told_unsure |= 1u << (version_in(&P->l[i], strstr(text, P->l[i].subject)) - 1); // of that version, and no other
    for (int i = 0; i < P->letters; i++) P->l[i].told_open |= strstr(text, "has not noted yet that Encrypt is on") && strstr(text, P->l[i].subject) && P->l[i].state == L_WRITING && P->l[i].on;
    for (int i = 0; i < P->letters; i++) if (strstr(text, "The connection broke while this letter was being sent") && strstr(text, P->l[i].subject)) P->l[i].told_doubt = W->now;
    OutItem old;
    if (l && !l->newer && strstr(text, "A newer version of this letter is in Drafts") && in_outbox(l, &old)) l->newer = version_in(l, old.subject);
    const char *why = untrue(text, l);
    if (why) wrong("the person is told \"%s\", and %s", text, why);
}
static bool of_trouble(const char *s) {
    static const char *const words[] = {" not ", "lost what", "no longer", "refused", "wrong", "offline", "problem", "busy", "already", "too late", "is no ", "closed", "stopped", "takes no more", "short", "is full"};
    for (int i = 0; i < COUNT(words); i++) if (str_ifind(s, words[i])) return true;
    return false;
}
static void listens(void) {
    static i64 odd_since; // a message is of the frame before, and one of the letters may have come out well this moment: it is wrong when it still stands there a second later
    bool odd = false;
    const Account *a = account_count() ? account_at(0) : NULL;
    if (a) hears(NULL, a->error);
    // It may go on saying so until it has tried again: with no line after 90 s at the latest, with a server that will not after 450 s (jmap_backoff), and a try may take 60 s
    if (a && a->state == ACC_OFFLINE && !lately(W->bad_wire, 180)) wrong("the person is still told \"%s\", and nothing has been wrong with the connection for 180 s", a->error ? a->error : "");
    if (a && a->state == ACC_ERROR && !lately(MAX(W->bad_wire, W->bad_server), 540)) wrong("the person is still told \"%s\", and nothing has been wrong for 540 s", a->error ? a->error : "");
    for (int i = 0; i < outbox_count(); i++) { OutItem o = outbox_at(i); if (o.state == 2) hears(letter_of(o.subject), o.error); }
    for (int i = 0; i < app.composers.n; i++) {
        const Composer *c = app.composers.v[i];
        if (c->dead || !letter_of(c->subject.p)) continue;
        hears(NULL, c->seal_error);
        for (int k = 0; k < c->d.files.n; k++) hears(letter_of(c->subject.p), c->d.files.v[k].error);
    }
    int n = 0;
    const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &n) : NULL;
    Letter *sent = NULL; // whose "Sent to" it is, where that is plain: nobody is named in it
    int fresh = 0;
    for (int k = 0; k < P->letters; k++) if (P->l[k].state == L_PRESSED && P->l[k].pressed_last > W->now - 90 * SECOND) sent = &P->l[k], fresh++;
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "alert") && v[i].name && strstr(v[i].name, "is not saved on the disk yet")) { for (int k = 0; k < P->letters; k++) P->l[k].told_unsaved |= P->l[k].state == L_PRESSED && !P->l[k].told_sent && strstr(v[i].name, P->l[k].subject); }
        else if (fresh == 1 && str_eq(v[i].role, "alert") && v[i].name && (str_starts(v[i].name, "Sent to ") || str_starts(v[i].name, "Will be sent"))) {
        if (!sent->told_sent) say("person: is told that \"%s\" is sent", sent->subject);
        const bool first = !sent->told_sent;
        sent->told_sent = true;
        if (first) power_goes(1);
    }
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "alert") && v[i].name && of_trouble(v[i].name)) {
        const char *s = v[i].name, *rest = strstr(s, "was not sent yet. ");
        if (rest) s = rest + 18;
        Letter *l = NULL;
        for (int k = 0; k < P->letters; k++) if (strstr(s, P->l[k].subject)) l = &P->l[k];
        OutItem o = {0};
        if (strstr(s, "etters could not be sent") || strstr(s, "etters may not have") || strstr(s, "omething went wrong with")) { // so many as failed
            int bad = 0;
            for (int k = 0; k < P->letters; k++) bad += P->l[k].asked_at || P->l[k].decided || (in_outbox(&P->l[k], &o) && o.state == 2);
            for (int k = 0; T_ && k < outbox_count(); k++) bad += outbox_at(k).state == 2; // answers
            odd |= bad < 2;
            if (odd && !odd_since) odd_since = W->now;
            if (bad < 2 && W->now - odd_since > SECOND) wrong("the person is told \"%s\", and there are %d such letters", s, bad);
        } else if (l && (strstr(s, "could not be sent") || strstr(s, "may not have arrived"))) {
            if (!l->decided && !l->undos && in_outbox(l, &o) && (o.state != 2 || o.doubt != !!strstr(s, "may not"))) wrong("the person is told \"%s\", and the outbox says something else, state %d%s", s, o.state, o.doubt ? ", in doubt" : "");
        } else hears(NULL, s);
    }
    if (!odd) odd_since = 0;
}

// ── A letter that is not where it belongs is told of, and in time ─
static bool lies_in_sent(const Letter *l) { // this version of it, on the server
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        if (m->gone || mail_has(m, "$draft")) continue;
        bool part = false;
        for (int k = 0; k < m->n_kw; k++) part |= str_starts(m->kw[k], "fosta-part-");
        char *s = part ? NULL : mail_header(&m->raw, "Subject");
        const bool is = s && its(l, s) && version_in(l, s) == l->ver;
        free(s);
        if (is) return true;
    }
    return false;
}
#define TOLD_IN 180 // seconds. What can hold a letter up in silence is one request that nobody answers (60 s; after that it says that there is no connection), the 15 s in which
                    // the server may still be at a letter that was asked about, and a slow line: 98 s at most in 6,700 seeds. Pauses are longer, and are told
static const char *in_the_dark(const Letter *l) { // it is not where it belongs, and nothing says so. What of it
    OutItem o;
    const Account *a = account_count() ? account_at(0) : NULL;
    if (l->state != L_PRESSED || l->both || l->be || open_letter(l)) return NULL; // let be: the person knows, and judge looks for the copy
    const Go *v = &l->go[l->ver - 1];
    if (in_outbox(l, &o)) return o.state != 1 || o.offline || (a && (a->state != ACC_OK || (a->error && *a->error))) ? NULL : "is on its way, and nothing says what holds it up"; // it has failed, is in doubt, has its time still to come, or says that it waits
    if (!has_it(l) || (l->copy && !l->told_bcc && v->arrived[1] <= (v->again ? 0 : v->before[1]))) return "has not reached everybody, and nobody is told";
    return lies_in_sent(l) ? NULL : "has arrived, there is no copy of it in Sent, and nobody is told";
}
static void in_time(void) {
    for (int i = 0; i < P->letters; i++) {
        Letter *l = &P->l[i];
        const char *what = in_the_dark(l);
        if (!what) { l->dark = 0; continue; }
        if (!l->dark) l->dark = W->now;
        if (W->now - l->dark > TOLD_IN * SECOND) wrong("\"%s\" %s, for %d s", l->subject, what, TOLD_IN), l->both = true;
    }
}
static bool dark(void) { for (int i = 0; i < P->letters; i++) if (P->l[i].dark) return true; return false; }

// ── Send once more ──────────────────────────────────────────────
static char its_open[80]; // the letter whose message is meant: several may stand there, and the one of another letter brings that one, with its question before all else
static bool the_open(Rect *r) { // of the message that names it, and not "Open in a new window"
    int n = 0;
    char name[100];
    snprintf(name, sizeof name, "“%s”", its_open);
    const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &n) : NULL;
    for (int k = 0; k < n; k++) if (str_eq(v[k].role, "alert") && v[k].name && strstr(v[k].name, name))
        for (int i = 0; i < n; i++) if (str_eq(v[i].name, "Open") && str_eq(v[i].role, "button") && inside(v[k].r, v[i].r.x + 1, v[i].r.y + 1)) return *r = v[i].r, true;
    return false;
}
static void press_open(void) {
    Rect was = {0}, is = {0};
    for (int still = 0, i = 0; i < 60 && still < 6 && !app_run.quitting; i++) settle(.05), still = the_open(&is) && is.x == was.x && is.y == was.y ? still + 1 : 0, was = is;
    if (app_run.quitting || !the_open(&is)) return;
    send_motion(is.x + is.w / 2, is.y + is.h / 2, 0), send_click(BTN_LEFT, 1, 0), settle(.3);
}
static bool was_doubt;
static void came_back(Letter *l, bool doubt);
static void nudge(void) { // a letter that stays open says why ("There is no connection, send it later"): Send is pressed again after a while
    for (int i = 0; i < P->letters && !looking; i++) {
        Letter *l = &P->l[i];
        Composer *c = l->state == L_PRESSED && W->now - l->pressed_last > 8 * SECOND ? open_letter(l) : NULL;
        if (!c || c->sealing || c->wait_files) continue;
        if (l->wants_back && l->wants_back >= l->pressed_last && !in_outbox(l, NULL)) { came_back(l, was_doubt || (l->told_doubt && l->told_doubt > l->pressed_last)); l->rests = true; continue; } // he had taken it back, and the disk was so slow that it opens only now, while he is busy with another one: he leaves it at that, and does not send it
        if (has_gone(l) || in_outbox(l, NULL)) continue;
        if (c->checking && l->beside && c->d.encrypt && there("Send anyway", "button", 0)) { // it asks, for the newer one lies there in the open: he has read it now, and wants both
            say("person: \"%s\" goes all the same, and the open copy stays in Drafts", l->subject);
            l->told_copy = true;
            click("Send anyway", "button");
            l->pressed_last = W->now;
            settle(.3);
            continue;
        }
        say("person: \"%s\" is still open, Send once more%s%s", l->subject, c->d.files.n && c->d.files.v[0].error ? ". Its file: " : "", c->d.files.n && c->d.files.v[0].error ? c->d.files.v[0].error : "");
        l->pressed_last = W->now, l->life = W->life, l->told_sent = l->told_unsaved = false;
        if (c->subject.p) l->ver = version_in(l, c->subject.p); // it may have come back later than the outbox was read
        if (l->words < go_of(l)->words) l->words = l->typed = go_of(l)->words; // and with the words that it had in that version
        if (W->n_cuts && words_open(l) >= l->promised) go_of(l)->words = MIN(go_of(l)->words, words_open(l)); // and without what the power took: he sends what he sees
        for (int k = 0; k < 2; k++) if (go_of(l)->allowed[k] <= go_of(l)->arrived[k]) go_of(l)->allowed[k] = go_of(l)->arrived[k] + 1;
        go_of(l)->back = false;
        Rect at;
        snprintf(its_open, sizeof its_open, "%s", c->subject.p ? c->subject.p : "");
        if (c->hushed && c->told && the_open(&at)) { // it could not go, and says so in a message, for the person was writing another one (530)
            press_open();
            if (!app_run.quitting && (c = open_letter(l)) && c->hushed && the_open(&at)) press_open(); // another message came, and it moved under the pointer
            if (!app_run.quitting && (c = open_letter(l)) && (c->hushed || c->place == PLACE_TAB) && !the_open(&at)) click_still(c->subject.p, "tab"), settle(.3); // the message has had its time; the letter's tab says it still
            if (!app_run.quitting && (c = open_letter(l)) && (c->hushed || c->place == PLACE_TAB) && !the_open(&at)) click_still(c->subject.p, "tab"), settle(.3); // and once more: the message went in the moment of the first click
            if (app_run.quitting) return;
            if (!(c = open_letter(l))) continue;
            W->did[7]++;
            if (c->hushed || c->place == PLACE_TAB) { screen(); wrong("\"%s\" was not sent and said so, and \"Open\" does not bring it", l->subject); return; }
        }
        compose_step_up(c);
        settle(.1);
        if (there("Keep writing", "button", 0)) click("Keep writing", "button"); // that it was not sent, and why, has been read
        send_key("ctrl+enter");
    }
}
static void lives(double seconds) { // goes on, and looks
    for (double end = now_s() + seconds; now_s() < end && !app_run.quitting;) { loop_step(MIN(.1, MAX(end - now_s(), .001))); note_kept(); if (!looking) listens(), in_time(); }
}

// ── Writing ─────────────────────────────────────────────────────
static struct { int num; bool asks; i64 at; } fronts[16]; // the letters that stand in front, and since when; asks: with the question before Send over all
static void fronts_look(void) {
    for (int i = 0; i < COUNT(fronts); i++) {
        bool is = false;
        for (int k = 0; k < app.composers.n && fronts[i].num; k++) { const Composer *c = app.composers.v[k]; is |= c->num == fronts[i].num && !c->dead && c->place != PLACE_TAB && !c->win; }
        if (!is) fronts[i].num = 0;
        for (int k = 0; k < app.composers.n && is; k++) { const Composer *c = app.composers.v[k]; if (c->num == fronts[i].num && c->checking != fronts[i].asks) fronts[i].asks = c->checking, fronts[i].at = W->now; }
    }
    for (int k = 0; k < app.composers.n; k++) {
        const Composer *c = app.composers.v[k];
        int at = -1;
        for (int i = 0; i < COUNT(fronts); i++) if (fronts[i].num == c->num) { at = -2; break; } else if (!fronts[i].num) at = i;
        if (at >= 0 && !c->dead && c->place != PLACE_TAB && !c->win) fronts[at].num = c->num, fronts[at].asks = c->checking, fronts[at].at = W->now;
    }
}
static bool just_in_front(const Letter *l) { // another one has come this very moment: whoever begins to type then has not seen it yet, and nobody could have known that he would
    bool any = false, old = false;
    for (int k = 0; k < app.composers.n; k++) {
        const Composer *c = app.composers.v[k];
        if (c->dead || its(l, c->subject.p) || c->place == PLACE_TAB || c->win) continue;
        any = true; // not seen there yet: even newer
        for (int i = 0; i < COUNT(fronts); i++) if (fronts[i].num == c->num) old |= fronts[i].asks == c->checking && W->now - fronts[i].at > SECOND / 2;
    }
    return any && !old;
}
static const char *other_in_front(const Letter *l) { // which could not go, and says so: the person had put it aside
    for (int i = 0; i < app.composers.n; i++) { const Composer *c = app.composers.v[i]; if (!c->dead && !its(l, c->subject.p) && c->place != PLACE_TAB && !c->win) return ", for another letter had come in front by itself"; }
    return "";
}
// Not before the keyring has answered: what was done while it was closed is brought into the store in one go then, once in a run, and nobody can put anything there meanwhile (jmap_db_unlock)
bool window_up(void) { extern bool jmap_key_answered(void); return !setting_up && P && app.ui && !app_run.quitting && jmap_key_answered(); }
static void arm(void) {
    if (W->armed_at >= 0) return;
    W->armed_at = W->effects, say("from here on the plans count");
    if (W->all_busy) W->busy_from = W->now + (i64)(between(R_FILE, 0, 20) * 1e9), W->busy_to = W->busy_from + (i64)(between(R_FILE, 30, 300) * 1e9);
}
static bool encrypt_on(Letter *l) {
    bool menu = false;
    for (int i = 0; i < 6 && !menu; i++) { if (i) lives(2); for (int k = 0; k < 40 && there("Undo", "button", 0); k++) lives(.5); menu = click("More", "button") && click("Sign and encrypt", "menuitem") && there("Encrypt", "switch", 0); } // "Sent to ..." may lie over the button for some seconds
    if (!menu || !click("Encrypt", "switch")) { screen(); return false; }
    send_key("esc");
    Composer *c = open_letter(l);
    if (!c || !c->d.encrypt) { screen(); return false; }
    l->on = true, l->on_at = W->now;
    if (W->all_encrypt && !W->quiet_faults && W->armed_at >= 0 && W->life < 4 && dice(R_FILE, 2)) for (int i = 0; i < PLANS; i++) if (!W->plan[i].kind || W->plan[i].done) { // the copy on the disk still is the one from before the switch, for a second or two
        W->plan[i] = (Plan){.kind = F_KILL, .at = W->effects - W->armed_at + 1 + dice(R_FILE, 5), .arg = (u32)dice64(R_FILE) & 0xFFFFFF};
        break;
    }
    say("person: Encrypt is on for \"%s\"", l->subject);
    if (!click("Letter", "text")) return false;
    send_key("ctrl+end"); // the click fell somewhere into the words
    return true;
}
static void others_aside(const Composer *c) { for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i] != c && !app.composers.v[i]->dead) app.composers.v[i]->place = PLACE_TAB; } // each field is there once
static void to_front_(const Letter *l, int tries) { // two may be open after a start, or it was put aside to look at Sent
    Composer *c = open_letter(l);
    if (!c || (app.composers.n < 2 && c->place != PLACE_TAB)) return;
    others_aside(c);
    compose_step_up(c);
    settle(.4);
    Rect was = {0};
    for (int i = 0, still = 0; i < 60 && still < 4 && !app_run.quitting; i++) { // until it stands where it stays
        if (!(c = open_letter(l))) return;
        still = c->body.w > 0 && c->body.x == was.x && c->body.y == was.y && c->body.w == was.w ? still + 1 : 0, was = c->body;
        settle(.05);
    }
    if (app_run.quitting || !(c = open_letter(l))) return;
    if (tries && *other_in_front(l)) { to_front_(l, tries - 1); return; } // another one came in that moment, and asks something: a person sees that, and does not click into it
    if (!(c->body.w > 0)) return;
    send_motion(c->body.x + c->body.w / 2, c->body.y + MIN(c->body.h / 2, 40), 0); // by its place: both have a field called "Letter"
    send_click(BTN_LEFT, 1, 0);
    send_key("ctrl+end");
}
static void to_front(const Letter *l) { to_front_(l, 3); }
static void takes_out(Letter *l) {
    File *f = &l->file;
    lives(f->out);
    f->out = 0;
    int n = 0;
    const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &n) : NULL;
    for (int i = 0; i + 1 < n; i++) if (str_eq(v[i].name, "Remove") && str_eq(v[i + 1].role, "file")) {
        const Rect r = v[i].r;
        const Composer *c = open_letter(l);
        if (!c || !c->d.files.n) return;
        say("person: takes \"%s\" out again, %.0f%% of it had gone up", f->name, c->d.files.v[0].progress * 100);
        f->kept = false, f->leaves = true; // from here on it may come back with it or without: that it is out is noted beside the copy
        send_motion(r.x + r.w / 2, r.y + r.h / 2, 0);
        send_click(BTN_LEFT, 1, 0);
        settle(.1);
        if (!(c = open_letter(l)) || app_run.quitting) return;
        if (c->d.files.n) { screen(); wrong("the file could not be taken out%s", other_in_front(l)); return; }
        f->on = f->kept = f->leaves = false, f->never = dice(R_FILE, 2);
        W->did[6]++;
        if (!click("Letter", "text")) return;
        send_key("ctrl+end");
        return;
    }
    say("person: the file is not to be seen, so it stays");
}
static void attaches(Letter *l) {
    File *f = &l->file;
    Composer *c = open_letter(l);
    char line[160];
    if (c && *other_in_front(l) && just_in_front(l)) say("person: another letter has come in front at that moment: to \"%s\" again", l->subject), to_front(l), c = open_letter(l);
    if (!c || !(c->body.w > 0)) return;
    if (f->away) say("person: fetches the file again from elsewhere"), file_put(l), f->away = false;
    f->open |= !l->on, f->secret = l->on, f->w.typed = W->now;
    if (W->at == 3 && W->all_full && f->data.n > 50000 && !W->met[F_FULL]) { // the disk has room for words, and none for this file
        say("person: from now on the disk has room for %zu bytes", f->data.n / 2);
        W->disk.full_until = W->now + 300 * SECOND, W->disk.room = f->data.n / 2, W->met[F_FULL]++;
    }
    snprintf(line, sizeof line, "drop %d %d %s", (int)(c->body.x + c->body.w / 2), (int)(c->body.y + MIN(c->body.h / 2, 40)), file_path(l));
    script_command(line);
    settle(.1);
    c = open_letter(l);
    for (int i = 0; i < 20 && c && !c->d.files.n && !app_run.quitting; i++) settle(.1), c = open_letter(l);
    if (!c) return;
    f->on = c && c->d.files.n == 1;
    say("person: attaches \"%s\", %zu bytes: %s", f->name, f->data.n, f->on ? "there" : "not there");
    if (!f->on && !app_run.quitting) { screen(); wrong("the file could not be attached%s", other_in_front(l)); }
    if (f->on && f->out > 0) takes_out(l);
}
static void goes_on_writing(Letter *l) {
    l->state = L_WRITING;
    to_front(l);
    while (l->typed < l->words && !app_run.quitting) {
        if (l->encrypt && !l->on && l->typed >= l->encrypt_at && !encrypt_on(l)) { wrong("Encrypt could not be switched on%s", other_in_front(l)); return; }
        if (l->file.data.n && !l->file.never && !l->file.on && l->typed >= l->file.after) attaches(l);
        Word *w = &l->w[l->typed];
        w->secret = l->on;
        w->typed = W->now, w->life = W->life;
        l->typed++;
        types(w->text), types(" ");
        for (int i = 0; i < 3 && open_letter(l) && words_open(l) < l->typed && !app_run.quitting; i++) {
            if (!i) {
                bool else_ = false;
                for (int k = 0; k < app.composers.n; k++) { Buf b = {0}; editor_text(app.composers.v[k]->ed, &b); buf_ch(&b, 0); else_ |= strstr(b.p, w->text) != NULL; buf_free(&b); }
                if (!else_ && *other_in_front(l) && just_in_front(l)) say("person: another letter has come in front at that moment: to \"%s\" again", l->subject), to_front(l);
                else if (else_ || *other_in_front(l)) wrong(else_ ? "a word typed for \"%s\" stands in another letter, which had come in front by itself" : "a word typed for \"%s\" is lost, for another letter had come in front by itself", l->subject);
                word_new(w); // it is not looked for any more
            }
            to_front(l);
            if (there("Keep writing", "button", 0)) click("Keep writing", "button"), to_front(l);
            types(w->text), types(" ");
        }
        lives(P->pace * between(R_PERSON, .5, 1.5));
    }
    if (l->encrypt && !l->on && !encrypt_on(l)) { wrong("Encrypt could not be switched on%s", other_in_front(l)); return; }
    for (int i = 0; i < 2 && l->file.data.n && !l->file.never && !l->file.on && !app_run.quitting; i++) attaches(l);
}
static bool aside(void) { for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->place != PLACE_TAB) return false; return true; } // nothing is open but tabs
static void draft_before(Letter *l) { // the end came after its subject and before the first word that he calls kept: the draft of that lies in Drafts, for him to see, when he begins anew. Only drafts that are there now count, each word later is asked for as ever
    const Mailbox *b = account_count() ? box_role(account_at(0)->id, ROLE_DRAFTS) : NULL;
    const List all = b ? mail_list(&(Query){.box = b->id, .account = b->account}) : (List){0};
    for (int i = 0; i < all.n && !l->stays; i++) {
        const Email *e = email_get(all.v[i]);
        char *mark = e && e->message_id && its(l, e->subject) ? mark_in(e->message_id) : NULL;
        if (mark) snprintf(l->thrown, sizeof l->thrown, "%.24s", mark), l->stays = true;
        free(mark);
    }
}
static bool writes(Letter *l) {
    if (W->life > 1) draft_before(l);
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead && app.composers.v[i]->sent_at <= 0) app.composers.v[i]->place = PLACE_TAB;
    for (double end = now_s() + 60; now_s() < end && !app_run.quitting && !aside();) lives(.2); // the one before it has gone from the screen
    cmd_run(cmd_by_slug("compose"));
    const int mine = app.composers.n ? app.composers.v[app.composers.n - 1]->num : 0; // the one he writes now: one that was taken back may open beside it meanwhile, and is the last one then
    settle(.2);
    if (P->arm == 0) arm();
    types("beka@example.org"), send_key("enter");
    settle(.05);
    for (int i = 0; i < 3 && compose_by_num(mine) && !compose_by_num(mine)->d.to.n && !app_run.quitting; i++) { // another letter may have come in front meanwhile, for it could not go
        Composer *c = compose_by_num(mine);
        say("person: nothing stands in To, once more");
        others_aside(c), compose_step_up(c), settle(.4);
        if (click("To", "text")) types("beka@example.org"), send_key("enter"), settle(.05);
    }
    for (int k = 0; k < 40 && there("Undo", "button", 0); k++) lives(.5); // what it says lies over the letter's foot
    for (int i = 0; l->copy && i < 6 && !app_run.quitting; i++) { // likewise; and a field that is left empty goes away again
        Composer *c = compose_by_num(mine);
        if (!c || c->d.bcc.n) break;
        if (i) others_aside(c), compose_step_up(c), settle(.4);
        if (!c->f[FL_BCC].shown) { if (!click("Add Bcc", "button")) return false; } else if (i && !click("Bcc", "text")) return false;
        settle(.1);
        if (c->f[FL_BCC].shown) types("dato@example.org"), send_key("enter"), settle(.05);
    }
    if (!click("Subject", NULL)) return false;
    types(l->subject);
    if (!click("Letter", "text")) return false;
    goes_on_writing(l);
    return true;
}
static void presses(Letter *l) {
    if (app_run.quitting) return;
    const Composer *c = open_letter(l);
    if (!c || c->d.to.n != 1 || c->d.bcc.n != l->copy || c->d.files.n != l->file.on) {
        screen();
        wrong("the person did not manage to write it down: %d in To, %d in Bcc, %d files%s", c ? c->d.to.n : -1, c ? c->d.bcc.n : -1, c ? c->d.files.n : -1, other_in_front(l));
        return;
    }
    say("person: Send, \"%s\", version %d%s", l->subject, l->ver, l->copy ? ", with one in Bcc" : "");
    arm();
    to_front(l);
    if (app_run.quitting) return;
    Go *v = go_of(l);
    for (int i = 0; i < 2; i++) {
        if (v->doubt) v->allowed[i]++; else if (!v->allowed[i] || (v->back && v->allowed[i] <= v->arrived[i])) v->allowed[i] = v->arrived[i] + 1;
        v->before[i] = v->arrived[i];
    }
    l->told_sent = l->told_unsaved = l->told_bcc = l->hurt = l->asked = l->noted = l->no_time = false, l->noted_at = l->noted_for = 0;
    v->pressed = true, v->back = v->again = false, v->words = l->typed, v->file = l->file.on;
    v->loose += v->doubt;
    for (int i = 0; v->doubt && i < W->server->mails.n; i++) { // gone ones as well: one can have been submitted before that
        const Mail *m = &W->server->mails.v[i];
        char *name = mail_header(&m->raw, "Subject");
        bool known = !its(l, name) || version_in(l, name) != l->ver;
        for (int k = 0; k < l->n_earlier; k++) known |= l->earlier[k].mail == m->id;
        if (!known && l->n_earlier < COUNT(l->earlier)) l->earlier[l->n_earlier++].mail = m->id;
        free(name);
    }
    v->doubt = l->undo_tried = l->rests = l->be = false, l->asked_at = 0;
    l->taken = false, l->out_at = 0; // what the outbox had of an earlier time says nothing about this one
    l->pressed = l->pressed_last = W->now, l->noted_at = l->noted_for = 0, l->state = L_PRESSED, l->ever = true, l->life = W->life;
    if (W->all_full && W->life == 1 && !W->met[F_FULL]) { // what the disk knows of the letter may be older than what was done with it then
        int at = W->armed_at < 0 ? 0 : W->effects - W->armed_at;
        static const Fault then[] = {F_REQ_BUSY, F_FULL, F_REQ_ANSWER, F_KILL};
        for (int i = 0; i < COUNT(then); i++) at += 1 + dice(R_ROT, i ? 12 : 40), plan(i, then[i], at, ((u32)dice64(R_ROT) & 0xFFFF) * 291 + 157); // full: without any room, and for longer than a minute
    }
    send_key("ctrl+enter");
    settle(.1);
}

// ── Undo, and the letter that failed or is in doubt ─────────────
static void more_trouble(void) { // what was just done is a new moment to be killed in
    if (W->quiet_faults || !chance(R_FAULT, .5)) return;
    for (int i = 0; i < PLANS; i++) if (!W->plan[i].kind || W->plan[i].done) {
        plan(i, dice(R_FAULT, 3) ? F_KILL : dice(R_FAULT, 3) ? F_CUT : F_FULL + (Fault)dice(R_FAULT, 3), W->effects - W->armed_at + 1 + dice(R_FAULT, dice(R_FAULT, 2) ? 6 : 40), (u32)dice64(R_FAULT) & 0xFFFFFF);
        say("trouble is to come: %s", FAULTS[W->plan[i].kind]);
        return;
    }
}
static bool was_doubt; // when the button was pressed it was said that nobody knows
// "Try again" stands on more than one thing: on a banner, and above a letter that is shown as plain text. The one that is meant stands in one line with "Take back"
static bool button_at(const char *button, Rect *is) {
    Rect back;
    if (!app.ui || !ui_access_find(app.ui, button, "button", is)) return false;
    if (strcmp(button, "Try again")) return true;
    int n = 0;
    const AccessNode *v = ui_access_nodes(app.ui, &n);
    if (!ui_access_find(app.ui, "Take back", "button", &back)) return false;
    for (int i = 0; i < n; i++) if (str_eq(v[i].name, button) && str_eq(v[i].role, "button") && fabsf(v[i].r.y - back.y) < 4) { *is = v[i].r; return true; }
    return false;
}
static bool in_sent(const Letter *l, const char *button) { // as a person does it: Sent, the letter, the button
    char row[80];
    OutItem o;
    if (!in_outbox(l, &o)) return false;
    snprintf(row, sizeof row, "To beka@example.org, %s", o.subject);
    if (there("Keep writing", "button", 0)) click("Keep writing", "button");
    others_aside(NULL); // a sheet may lie over the list
    cmd_run(cmd_by_slug("go-inbox")), settle(.1);
    cmd_run(cmd_by_slug("go-sent")), settle(.4);
    for (int nth = 0, missed = 0;; nth++) { // two may have this name, for it was sent twice
        int n = 0, k = 0, at = -1;
        there(row, "listitem", 1);
        const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &n) : NULL;
        for (int i = 0; i < n && at < 0; i++) if (str_eq(v[i].name, row) && str_eq(v[i].role, "listitem") && k++ == nth) at = i;
        if (at < 0) return false;
        const Rect r = v[at].r;
        send_motion(r.x + r.w / 2, r.y + r.h / 2, 0);
        send_click(BTN_LEFT, 1, 0);
        Rect was = {0}, is;
        for (int still = 0, i = 0; i < 60 && still < 6 && !app_run.quitting; i++) { // until it stands where it stays: what comes above it later moves it
            settle(.05);
            if (!button_at(button, &is)) { still = 0; continue; }
            still = is.x == was.x && is.y == was.y ? still + 1 : 0, was = is;
        }
        if (!there(o.subject, "heading", 0) && missed++ < 3) { nth--; continue; } // the list moved under the pointer, and another letter is open: that one is not meant
        if (button_at(button, &is)) break;
    }
    if (!there(button, "button", 0) || !in_outbox(l, &o)) return false; // it may have been settled meanwhile
    was_doubt = o.doubt;
    Rect no;
    if (!o.again && !o.doubt && button_at("Try again", &no)) { screen(); wrong("\"%s\" cannot go as it is, and there is a button to try it", l->subject); return false; }
    if (str_eq(button, "Take back")) letter_of(l->subject)->taking = o.doubt, letter_of(l->subject)->wants_back = W->now;
    more_trouble();
    if (strcmp(button, "Try again")) return click(button, "button");
    Rect r;
    if (!button_at(button, &r)) return false;
    send_motion(r.x + r.w / 2, r.y + r.h / 2, 0), send_click(BTN_LEFT, 1, 0);
    return true;
}
// It lies open again: everything that was in it has to be there. Then it is left at that, sent as it is, or changed and sent
static void came_back(Letter *l, bool doubt) {
    settle(.05), note_kept(); // he sees it when it has been drawn, and reads what is said together with it: that the full disk could not note it
    Composer *c = open_letter(l);
    Go *v = go_of(l);
    say("person: \"%s\" is open again, taken back%s", l->subject, doubt ? " while nobody knew whether it had gone" : "");
    int open = words_open(l);
    if (open < v->words) say("person: only %d of %d words", open, v->words), settle(1), open = words_open(l), c = open_letter(l);
    if (!c) return;
    if (open < v->words) wrong("\"%s\" was taken back, and has %d of its %d words", l->subject, open, v->words);
    if (c->d.files.n != v->file) wrong("\"%s\" was taken back, and has %d files instead of %d", l->subject, c->d.files.n, v->file);
    if (c->d.encrypt != l->on) wrong("\"%s\" was taken back, and Encrypt is %s", l->subject, l->on ? "off" : "on");
    if (!doubt) for (int i = 0; i < 2; i++) {
        if (v->arrived[i] > (v->again ? v->then[i] : v->before[i]) + v->loose) wrong(l->waited ? "\"%s\" was taken back while it waited for the connection, as if it had not gone, and has arrived at %s" : "\"%s\" was taken back as if it had not gone, and has arrived at %s", l->subject, i ? "dato's" : "beka's");
        v->allowed[i] = v->arrived[i];
    }
    v->back = true, l->back_at = v->back_at = W->now, l->be = false;
    v->doubt = doubt;
    if (!doubt) v->undone = l->waited ? 2 : 1, l->undos++;
    l->state = L_WRITING, l->pressed = l->out_at = 0, l->taken = false;
    l->kept = l->old = l->was_old = 0, l->file.kept = false; // from here on it is kept anew, by the composer
    W->did[doubt]++, l->taking = false;
    power_goes(2);
}
static void what_now(Letter *l) {
    const int what = dice(R_PERSON, 3);
    if (app_run.quitting || !open_letter(l)) return;
    if (!what || l->ver == GOS) { l->rests = true; say("person: leaves it at that"); return; }
    if (what == 1) { // changed
        char more[8];
        l->ver++;
        snprintf(more, sizeof more, " %d", l->ver);
        Composer *c = open_letter(l);
        others_aside(c);
        compose_step_up(c);
        settle(.3);
        if (l->words < WORDS) word_new(&l->w[l->words]), l->words++;
        if (!click_still("Subject", NULL)) return;
        send_key("end");
        if (l->ver > 2) send_key("backspace"), send_key("backspace");
        types(more);
        settle(.05);
        if (!click("Letter", "text")) return;
        send_key("ctrl+end");
        goes_on_writing(l);
        c = open_letter(l);
        if (app_run.quitting) return;
        if (!c || version_in(l, c->subject.p) != l->ver) { screen(); wrong("the subject could not be changed: %s%s", c && c->subject.p ? c->subject.p : "", other_in_front(l)); return; }
    }
    W->did[what == 1 ? 4 : 5]++;
    presses(l);
}
static bool opens(const Letter *l, double seconds) { for (double end = now_s() + seconds; now_s() < end && !open_letter(l) && !app_run.quitting;) settle(.05); return open_letter(l) && !app_run.quitting; }
static void undoes(Letter *l) {
    OutItem o;
    if (l->undo_tried || !P->undo || !(l->undo_after > 0) || W->now < l->pressed + (i64)(l->undo_after * P->undo * 1e9) || !in_outbox(l, &o) || o.state == 2) return; // 2: failed or in doubt, see decides
    l->undo_tried = true, l->waited = o.state == 1;
    say("person: Undo, \"%s\", state %d%s", l->subject, o.state, o.offline ? ", no connection" : "");
    more_trouble();
    was_doubt = false, l->wants_back = W->now;
    if (!o.state && l->life == W->life && !W->met[F_SLOW] && !there("Undo", "button", .5)) { // it says "Sent to ..." with that button for as long as there is time, unless something else was said since
        bool alone = true;
        for (int i = 0; i < P->letters; i++) alone &= &P->l[i] == l || (P->l[i].pressed_last < l->pressed && P->l[i].back_at < l->pressed); // taking another one back takes this away as well (540)
        if (alone && in_outbox(l, &o) && !o.state) { screen(); wrong("\"%s\" was just sent, and there is no \"Undo\"", l->subject); }
    }
    if (there("Undo", "button", 0)) click("Undo", "button");
    else if (!in_sent(l, "Take back")) return;
    if (!opens(l, 1) && !(W->met[F_SLOW] && opens(l, 59))) { // the disk may have turned slow only just now
        say("person: it does not come back"); return; } // it opens when the disk has noted that it does not go
    came_back(l, was_doubt); // it may have come into doubt while the person looked for it, and then it says so
    lives(P->pace);
    what_now(l);
}
static bool sent_known(void) { const Mailbox *b = account_count() ? box_role(account_at(0)->id, ROLE_SENT) : NULL; return b && b->jid && *b->jid != '#'; } // the server's, not one that was made here for a letter that has just been sent
static void decides(Letter *l) {
    OutItem o;
    if (!in_outbox(l, &o) || o.state != 2 || l->decided >= 4) { l->asked_at = 0; return; }
    if (o.rests) return; // it opens in a moment, and has no button until then
    if (!o.email && o.begun) return; // what stands in Sent of it is the server's own letter, and that is still to be fetched
    if (!sent_known() && !o.email) return; // right after a start: there is no Sent to look in yet. As soon as there is one, this is asked again; and judge looks at the end
    if (!l->asked_at) l->asked_at = W->now + (i64)(between(R_PERSON, .3, 15) * 1e9);
    if (W->now < l->asked_at) return;
    l->asked_at = 0, l->decided++;
    Decision d = dice(R_PERSON, D_COUNT);
    if ((d == D_BE && !o.doubt) || (d == D_BACK && o.begun)) d = D_AGAIN;
    if (d == D_AGAIN && !o.again) d = o.begun ? D_LEAVE : D_BACK; // there is no such button (581)
    static const char *const names[] = {"nothing", "Send again", "Take back", "Let it be"};
    const bool doubt = o.doubt, copies = strstr(o.error ? o.error : "", "Bcc copy"), rest = strstr(o.error ? o.error : "", "It has gone to"); // copies: only that for Bcc is in doubt; rest: dato has his, and that for To is in doubt
    say("person: \"%s\" %s (%s): %s", l->subject, doubt ? "is in doubt" : "has failed", o.error ? o.error : "", names[d]);
    if (d == D_LEAVE) { l->decided = 9; return; }
    Go *v = go_of(l), was = *v;
    if (d == D_AGAIN) v->again = true, v->then[0] = v->arrived[0], v->then[1] = v->arrived[1];
    if (d == D_AGAIN) for (int i = 0; i < 2; i++) {
        if (doubt && !(i == 0 && copies) && !(i == 1 && rest)) v->allowed[i]++;
        if (v->back) v->allowed[i] = v->arrived[i] + (i == 0 || l->copy); // it had been taken back, and now it is to go after all
        if (i == 0 && !copies) v->before[i] = v->arrived[i]; // whether dato has his it knows, and may not say
    }
    if (d == D_AGAIN) v->back = false, v->undone = 0;
    if (d == D_BE) l->be = true, v->filed++;
    const int backs = mail_taken_back();
    bool pressed = in_sent(l, d == D_AGAIN && !doubt ? "Try again" : names[d]);
    if (!pressed && !app_run.quitting) settle(1), pressed = in_sent(l, d == D_AGAIN && !doubt ? "Try again" : names[d]); // the list moved under the pointer, for another letter came
    if (!pressed) {
        if (app_run.quitting) return;
        OutItem now;
        if (!in_outbox(l, &now) || now.state != 2) { memcpy(was.arrived, v->arrived, sizeof was.arrived), *v = was, l->be = false; return; } // it has gone after all, in this very moment
        screen();
        wrong("\"%s\" is %s, and there is no \"%s\"%s", l->subject, doubt ? "in doubt" : "refused", names[d], now.email ? "" : ": nothing of it stands in Sent, for another with this subject does");
        return;
    }
    l->taking = d == D_BACK && doubt; // it lives on; and it opens when the disk has noted that
    if (d != D_BACK) { W->did[d == D_AGAIN ? 2 : 3]++, l->pressed_last = W->now, l->told_sent = l->told_unsaved = false; settle(.3); return; }
    l->waited = false;
    if (!opens(l, W->met[F_SLOW] ? 60 : 3) && !app_run.quitting && there("Take back", "button", 0)) say("person: nothing happens, once more"), in_sent(l, "Take back"); // the button had moved under the pointer
    if (!app_run.quitting && mail_taken_back() == backs && !in_outbox(l, NULL) && v->arrived[0]) { say("person: it has arrived after all, and the button had gone before the finger came"); l->taking = false; return; } // nothing was taken back (1101)
    if (!opens(l, 3) && !(W->met[F_SLOW] && opens(l, 60))) { if (!app_run.quitting) screen(), wrong("\"%s\" was taken back, and does not open", l->subject); return; }
    came_back(l, doubt);
    lives(P->pace);
    what_now(l);
}
static void lives_on(double seconds) { // lives, and does what is to be done about letters that were sent
    for (double end = now_s() + seconds; now_s() < end && !app_run.quitting;) {
        lives(MIN(.2, end - now_s()));
        nudge();
        for (int i = 0; i < P->letters && !app_run.quitting; i++) if (P->l[i].state == L_PRESSED && !P->l[i].both) { undoes(&P->l[i]); if (P->l[i].state == L_PRESSED) decides(&P->l[i]); }
    }
}

// ── The end of it: everything has had its time ──────────────────
static bool at_rest(void) {
    for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).state != 2) return false;
    for (int i = 0; i < P->letters; i++) if (P->l[i].asked_at) return false; // the person is still thinking
    for (int i = 0; i < P->letters; i++) { const Letter *l = &P->l[i]; if (l->state == L_PRESSED && !l->both && !has_gone(l) && !in_outbox(l, NULL) && open_letter(l)) return false; } // Send is still to be pressed again: a file goes up only when there is a connection
    for (int i = 0; i < app.composers.n; i++) { const Composer *c = app.composers.v[i]; if (!c->dead && (c->sealing || c->wait_files || c->sent_at > 0 || c->dirty || c->taking.n)) return false; }
    for (int i = 0; i < outbox_count(); i++) { const OutItem o = outbox_at(i); if (!o.begun && !o.email && account_count() && account_at(0)->sync < 1) return false; } // it will stand in Sent as soon as the mailboxes are known (594)
    return !engine_pending() && mail_kept() && account_count() && account_at(0)->state == ACC_OK;
}
static void opened(const Letter *l) { // what arrived encrypted is opened as its reader would, and has every word
    for (int i = 0; l->on && i < W->server->out.n; i++) {
        const Parted *g = &W->server->out.v[i];
        char *subject = mail_header(&g->raw, "Subject");
        const bool mine = its(l, subject);
        const Go *v = mine ? &l->go[version_in(l, subject) - 1] : NULL;
        free(subject);
        if (!mine) continue;
        Mime *m = mime_parse((const char *)g->raw.p, g->raw.n);
        CryptoResult r = {0};
        Buf words = {0};
        if (m) pgp_open(m, NULL, &r);
        if (!r.decrypted) wrong("\"%s\" arrives, and %s cannot open it: %s", l->subject, g->to, r.error);
        else mail_words(&(Bytes){(u8 *)r.plain.p, r.plain.n, r.plain.cap}, &words);
        buf_ch(&words, 0);
        for (int k = 0; r.decrypted && k < v->words; k++) if (!memmem(words.p, words.n, l->w[k].text, strlen(l->w[k].text))) { wrong("\"%s\" arrives encrypted without its word %d, %s", l->subject, k + 1, l->w[k].text); break; }
        if (r.decrypted && v->file && !has_file(l, &words)) wrong("\"%s\" arrives encrypted without its file, or with another", l->subject);
        if (m) mime_free(m);
        buf_free(&words), buf_free(&r.plain);
    }
}
static void judge(Letter *l) {
    if (l->state == L_NEW) return;
    OutItem o = {0};
    const Go *v = go_of(l);
    const bool out = in_outbox(l, &o), came = has_it(l) || (l->be && !out); // let be: the person has said so, and it is not asked for
    const int open = words_open(l);
    say("person: \"%s\", version %d: arrived %d of %d and %d of %d, outbox %d %s, open with %d of %d words, pressed %d%s", l->subject, l->ver, v->arrived[0], v->allowed[0], v->arrived[1], v->allowed[1], out ? o.state : -1, out && o.error ? o.error : "", open, l->typed, l->pressed > 0, l->be ? ", let be" : "");
    // Somebody who was to get it has not, and it is not said
    const bool said = out && o.state == 2 && o.error && *o.error;
    if (l->both) { W->came[came ? 0 : 3]++; return; } // from there on two of the same name are under way, and nothing more can be said of the one
    W->came[came ? 0 : said && o.doubt ? 1 : said ? 2 : 3]++;
    if (out && o.state == 2 && !said) wrong("\"%s\" has failed, and nobody is told why", l->subject);
    if (l->pressed && open < 0 && !said && !l->be && (!came || (l->copy && v->arrived[1] <= (v->again ? 0 : v->before[1]) && !l->told_bcc))) {
        if (out) wrong("\"%s\" still waits to be sent, %.0f s after the last trouble", l->subject, (double)(W->now - P->calm_at) / 1e9);
        else wrong("\"%s\" is nowhere: it did not arrive, the outbox does not have it, it is not open", l->subject);
    }
    if (l->rests && open < 0) wrong("\"%s\" was taken back and left open, and is not open any more", l->subject);
    if (out && o.state == 2 && !o.begun && !o.email) wrong("\"%s\" has failed or is in doubt, and stands nowhere in Sent%s", l->subject, sent_known() ? "" : ", for that mailbox is not known even now");
    if (has_gone(l) && out && !said) wrong("\"%s\" has arrived, and the outbox still waits to send it, state %d", l->subject, o.state);
    if (said && !o.doubt && has_gone(l)) wrong("\"%s\" has arrived, and the program says that it was not sent: %s", l->subject, o.error);
    if (l->pressed && has_gone(l) && open >= 0 && !said && !(l->undos && l->file.away) && !(l->told_doubt && l->told_doubt > l->pressed_last)) wrong("\"%s\" has arrived, and lies open as if it had not", l->subject);
    if (l->pressed && open >= 0 && !has_gone(l) && !out) { screen(); wrong(l->file.away ? "\"%s\" cannot be sent: the person deleted its file when it was on its way, and what the program had of it is gone" : "\"%s\" stays open however often Send is pressed", l->subject); }
    opened(l);
    // Its words are still here, whichever way it went
    if (said && !o.begun) {
        Draft d = {0};
        if (!mail_unsend(o.id, &d)) wrong("\"%s\" cannot be taken back out of the outbox", l->subject);
        else {
            int n = MAX(words_in(l, d.text), words_in(l, d.html));
            if (n < v->words) wrong("\"%s\" comes back out of the outbox with %d of its %d words", l->subject, n, v->words);
            if (d.files.n != v->file) wrong("\"%s\" comes back out of the outbox with %d files instead of %d", l->subject, d.files.n, v->file);
            if (d.encrypt != l->on) wrong(l->on ? "\"%s\" comes back out of the outbox, and Encrypt is off" : "\"%s\" comes back out of the outbox, and Encrypt is on", l->subject);
        }
        draft_free(&d);
    }
    if (open >= 0 && open < l->typed) wrong("\"%s\" is open with %d of its %d words", l->subject, open, l->typed);
    // Of what is to be encrypted nothing open is left on the server
    for (int i = 0; l->on && i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        if (m->gone || (l->beside && l->told_copy && mail_has(m, "$draft"))) continue;
        for (int k = 0; k < l->typed; k++) if (holds(m->raw.p, m->raw.n, &l->w[k])) { wrong("\"%s\" is encrypted, and an open version of it is still on the server, letter m%d", l->subject, m->id); break; }
    }
    // One copy in Sent of each version, and no more. Of a version he has read that the full disk could not note that he took it back, and that it may still be sent: when that one went after all, the draft of what he wrote instead stays
    int in[GOS] = {0}, drafts = 0, n_lines = 0;
    bool later = false; // he had changed it after he took it back, and then the old one went out of the outbox all the same: what he wrote last stays in Drafts, and he knows of it
    char lines[20][25] = {0};
    int late = 0; // jmap_send.c: if the answer to that is lost, at worst a draft is there twice
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        char *s = mail_header(&m->raw, "Subject");
        if (m->gone) { late += m->late && s && its(l, s); free(s); continue; }
        bool part = false; // of a letter in several parts, one for Bcc: never shown (jmap_sync.c)
        for (int k = 0; s && k < m->n_kw; k++) part |= str_starts(m->kw[k], "fosta-part-");
        char *name = mail_has(m, "$draft") ? mail_header(&m->raw, "Message-ID") : NULL;
        bool mine = s && its(l, s) && !(name && l->stays && strstr(name, l->thrown)), seen = false;
        if (mine && name && !part) { // by the mark that all versions of one draft have
            const char *mark = name + (*name == '<');
            for (int k = 0; k < n_lines; k++) seen |= !strncmp(lines[k], mark, 24);
            if (!seen && n_lines < COUNT(lines)) snprintf(lines[n_lines++], 25, "%.24s", mark);
            if (l->newer && version_in(l, s) > l->newer && (!later || seen)) { later = true; free(name), free(s); continue; }
            if (seen && l->beside && W->n_cuts && W->server->kept_one) { free(name), free(s); continue; } // the newer draft beside which it opened: the server had refused to delete the versions before that one, and the power took the note of it. Whoever writes on in it takes them away
        }
        free(name);
        if (mine && part && !m->late && !said) wrong("the copy of \"%s\" for Bcc stays on the server", l->subject);
        if (mine && !part) { late += m->late; if (mail_has(m, "$draft")) drafts++; else in[version_in(l, s) - 1] += !m->late; }
        free(s);
    }
    if (l->newer && l->ver <= l->newer && !later && !said && l->pressed) wrong("a version of \"%s\" after %d was in Drafts when the outbox had the older one, and it is there no more", l->subject, l->newer);
    for (int i = 0; i < GOS; i++) if (in[i] > MAX(MAX(l->go[i].allowed[0], l->go[i].arrived[0]), 1) + l->go[i].filed) wrong("\"%s\" lies in Sent %d times", l->subject, in[i]);
    if (l->be && !out && !in[l->ver - 1] && !late) wrong("\"%s\" was in doubt, the person let it be, and it does not lie in Sent%s", l->subject, W->server->kept_one ? ", for the server had once refused to move it" : "");
    if (l->pressed && has_gone(l) && !said && !(open >= 0 && l->told_doubt && l->told_doubt > l->pressed_last) && drafts > late + unsure_went(l) + l->beside + (l->beside && W->n_cuts)) wrong("\"%s\" has arrived, and a draft of it is still there%s", l->subject, l->decided || l->undos ? ", after it had been taken back or sent again" : l->doubted ? ", after it had been in doubt" : W->server->kept_one ? ", for the server had once not deleted when it was asked to" : "");
}
static bool open_there(void) { // of a letter that is encrypted now an open version still lies on the server
    for (int i = 0; i < P->letters; i++) for (int k = 0; P->l[i].on && !P->l[i].both && k < P->l[i].typed; k++)
        for (int j = 0; j < W->server->mails.n; j++) { const Mail *m = &W->server->mails.v[j]; if (!m->gone && holds(m->raw.p, m->raw.n, &P->l[i].w[k])) return true; }
    return false;
}
static bool left_over(void) { // what the server had refused to delete, or had not answered, is tried again, with pauses that grow to five minutes
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        bool part = false; // the copy for Bcc
        for (int k = 0; k < m->n_kw; k++) part |= str_starts(m->kw[k], "fosta-part-");
        char *subject = m->gone || !(part || mail_has(m, "$draft")) ? NULL : mail_header(&m->raw, "Subject");
        const Letter *l = subject ? letter_of(subject) : NULL;
        free(subject);
        if (l && (part || has_gone(l)) && !in_outbox(l, NULL)) return true;
    }
    return false;
}
static bool mirrors(bool say_it) { // what is on the server stands in the list, and nothing else. Drafts have their own ways: those of a letter that is on its way are hidden
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        char id[24];
        bool other = mail_has(m, "$draft"); // or of a letter in several parts: never shown (jmap_sync.c)
        for (int k = 0; k < m->n_kw; k++) other |= str_starts(m->kw[k], "fosta-part-");
        snprintf(id, sizeof id, "m%daaaa", m->id);
        const Email *e = model_find(account_at(0)->id, id);
        if (other || m->gone == !(e && email_live(e->id))) continue;
        if (!say_it) return false;
        wrong(m->gone ? "a letter is no longer on the server, and still in the list: %s" : "a letter lies on the server, and is not in the list: %s", id);
    }
    return true;
}
static void rests(void) { // until nothing moves any more, or it has taken too long
    P->calm_at = P->calm_at ? P->calm_at : W->now + (i64)(between(R_PERSON, 20, 90) * 1e9);
    while (W->now < P->calm_at && !app_run.quitting) lives_on(.5);
    if (!W->quiet_faults) { W->quiet_faults = true; for (int i = 0; i < PLANS; i++) W->plan[i].done = true; say("person: no more trouble from here on"); }
    W->down_until = MIN(W->down_until, W->now), W->disk.full_until = MIN(W->disk.full_until, W->now), W->disk.slow_until = MIN(W->disk.slow_until, W->now);
    int still = 0;
    for (double end = now_s() + 1500; now_s() < end && still < 6 && !app_run.quitting;) { lives_on(1); still = at_rest() ? still + 1 : 0; }
    if (app_run.quitting) return;
    lives(30); // whatever would come a second time has time to do so
}
static bool others_open(const Letter *l) { for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead && !its(l, app.composers.v[i]->subject.p)) return true; return false; } // it would become a draft: that is not played yet
static void goes_on(double seconds);
static void ends_program(void) {
    say("person: ends the program");
    P->quit_at = W->now;
    app_quit_sure(true);
    for (double end = now_s() + 1500; now_s() < end && !app_run.quitting;) if (P->kind == 2) goes_on(1); else lives(1); // it waits for the letter, or until the disk has it for certain. Who moves letters hears other things (goes_on)
    if (!app_run.quitting) screen(), wrong("the program was to end, and does not");
}

static bool in_drafts(const Letter *l, int n) { // on the server, with the first n words. 0: nothing had been promised, and then no draft is the one that is meant
    if (n <= 0) return false;
    for (int i = 0; i < W->server->mails.n; i++) {
        const Mail *m = &W->server->mails.v[i];
        if (m->gone || !mail_has(m, "$draft")) continue;
        Buf b = {0};
        mail_words(&m->raw, &b);
        const bool is = words_in(l, b.p) >= n;
        buf_free(&b);
        if (is) return true;
    }
    return false;
}
static void anew(Letter *l) {
    say("person: writes it anew");
    l->anew = true;
    if (l->file.data.n && l->file.n_old < (int)(sizeof l->file.old / sizeof *l->file.old)) l->file.old[l->file.n_old].w = l->file.w, l->file.old[l->file.n_old++].secret = l->file.secret && !l->told_open && !(l->file.open && noted_not(l)); // told_open: that it may come back without Encrypt has been said
    l->beside = l->beside_life = l->newer = 0, l->told_copy = false;
    l->state = L_NEW, l->pressed = l->asked_at = 0, l->typed = 0, l->out_at = 0, l->told_unsure = 0, l->unsaved_ver = 0, l->told_open = l->on = l->doubted = l->taking = l->copied = l->taken = l->ever = l->undo_tried = l->rests = l->be = false, l->kept = l->old = l->was_old = l->decided = l->undos = 0, l->subject[7] = l->subject[7] == 'z' ? 'a' : (char)(l->subject[7] + 1);
    memset(l->go, 0, sizeof l->go), l->ver = 1;
    l->air[0] = l->air[1] = l->air_life[0] = l->air_life[1] = 0, l->dark = 0, l->hurt = false;
    l->file.on = l->file.secret = l->file.kept = l->file.promised = l->file.leaves = l->file.open = false;
    if (l->file.away) l->file.data.n = 0;
    else if (l->file.data.n) file_new(l, (int)(l - P->l)); // another one: what he had written before lies in Drafts, perhaps open, and its file with it
    l->words = MIN(l->words, FIRST);
    for (int k = 0; k < l->words; k++) memset(&l->w[k], 0, sizeof l->w[k]), word_new(&l->w[k]);
}
static bool draft_shown(const Letter *l) {
    const Mailbox *b = account_count() ? box_role(account_at(0)->id, ROLE_DRAFTS) : NULL;
    const List all = b ? mail_list(&(Query){.box = b->id, .account = b->account}) : (List){0};
    bool is = false;
    for (int i = 0; i < all.n; i++) { const Email *e = email_get(all.v[i]); is |= e && its(l, e->subject); }
    return is;
}
// After a new start: what has come back?
static void toast_over(void) { settle(.3); for (int k = 0; k < 60 && there("Undo", "button", 0); k++) lives(.5); }
static bool twice_open(Letter *l) {
    int same = 0;
    for (int i = 0; i < app.composers.n; i++) same += !app.composers.v[i]->dead && its(l, app.composers.v[i]->subject.p);
    if (same < 2) return false;
    wrong("\"%s\" is open %d times after the start", l->subject, same);
    for (int i = app.composers.n; i-- > 0 && same > 1;) if (!app.composers.v[i]->dead && its(l, app.composers.v[i]->subject.p)) compose_drop(app.composers.v[i]), same--;
    toast_over(); // the Undo of that is not the one of Send
    return true;
}
static bool cut_since(i64 at) { for (int i = 0; i < MIN(W->n_cuts, COUNT(W->cuts)); i++) if (W->cuts[i] >= at) return true; return false; } // not only the last end: a life in between may have been over before he could look
// The copy was older than the draft: both are there. The newer one has to be there at the end too, with every word, whatever becomes of this one. And it has to be said: at the start, and at the letter for as
// long as it lies open, but for a full disk, which says something of its own there
static void beside_is(Letter *l) {
    const Composer *c = open_letter(l);
    if (!c || !c->beside) return;
    for (int i = 0; i < 20 && l->beside_life != W->life && c == open_letter(l); i++) sees(), settle(.05);
    if (c == open_letter(l) && l->beside_life != W->life && c->place != PLACE_TAB && !c->d.encrypt && keep_state(c->num) != KEEP_FAILED) wrong("\"%s\" came back older than the draft of it, and nobody says that a newer one is there", l->subject);
    const int open = words_open(l);
    int most = 0;
    for (int i = 0; i < W->server->mails.n; i++) { // the one that is meant, by its mark: another one may be on its way out, for Encrypt was switched on in it
        const Mail *m = &W->server->mails.v[i];
        char *name = m->gone || !mail_has(m, "$draft") ? NULL : mail_header(&m->raw, "Message-ID");
        Buf b = {0};
        if (name && strstr(name, c->beside)) mail_words(&m->raw, &b), most = MAX(most, words_in(l, b.p));
        free(name), buf_free(&b);
    }
    if (most > open && owed->n < COUNT(owed->v)) owed->v[owed->n] = *l, owed->v[owed->n++].typed = most;
}
static void looks(Letter *l) {
    if (l->state == L_NEW || l->both) return;
    OutItem first; // the outbox says that it was not sent: then it opens in a moment
    for (const double from = now_s(); now_s() < from + (W->met[F_SLOW] ? 60 : 25) && !open_letter(l) && !(in_outbox(l, &first) && !(first.state == 2 && l->state == L_WRITING)) && !(l->pressed && has_it(l)) && !app_run.quitting;) settle(.05);
    beside_is(l);
    if (open_letter(l) || l->state == L_PRESSED || l->ever) lives(2 + 3 * W->mood.secret_slow); // the outbox may be read a little later than the letters that were open
    // It was on its way when he looked, and has been called off since, for only the copy has its file: it opens when the disk has noted that, and he is told so
    for (const double from = now_s(); now_s() < from + (opens_soon ? 60 : 4) && l->state == L_PRESSED && !open_letter(l) && !in_outbox(l, NULL) && !has_it(l) && !app_run.quitting;) settle(.05);
    if (app_run.quitting || l->both) return;
    for (int i = owed->n; i-- > 0;) { // the older copy lay open beside that draft, and now the letter itself is open with all of its words: from here on it is the one that he goes on with, and its draft goes its ways
        const Composer *c = open_letter(l);
        if (c && !c->beside && str_eq(owed->v[i].subject, l->subject) && words_open(l) >= owed->v[i].typed) owed->v[i] = owed->v[--owed->n];
    }
    twice_open(l);
    OutItem o = {0};
    const bool out = in_outbox(l, &o), was_back = l->state == L_WRITING && l->ever && (l->ver > 1 || go_of(l)->back); // taken back in the life before, and that was seen
    for (int i = 0; out && o.state == 2 && !l->newer && i < W->server->mails.n; i++) { // whether the program says so or not: he had changed it, and that version lies in Drafts
        const Mail *m = &W->server->mails.v[i];
        char *s = m->gone || !mail_has(m, "$draft") ? NULL : mail_header(&m->raw, "Subject");
        if (s && its(l, s) && version_in(l, s) > version_in(l, o.subject)) l->newer = version_in(l, o.subject), say("person: a later version of \"%s\" than that in the outbox lies in Drafts", l->subject);
        free(s);
    }
    const bool at_once = l->told_unsure >> (l->ver - 1) & 1; // he has read "the disk is full and cannot note it" at this very version. Else it opens only when that is certain
    const int open = words_open(l), kept = l->promised;
    say("person: \"%s\" after the start: open with %d words, %d were kept, outbox %d %s", l->subject, open, kept, out ? o.state : -1, out && o.error ? o.error : "");
    if (out && o.state == 2) l->be = false, l->asked |= !o.doubt; // it says that this one was not sent
    if (open >= 0 && out && o.state == 2 && was_back) { // both, and neither goes by itself
        say("person: it is open, and in the outbox as well");
        l->both = true;
        return;
    }
    // Or its file is nowhere but in the copy, for the disk was full: then it opens, and it is said that nobody knows (623)
    bool warned = false; // by its name, as the bar says it
    int seen = 0;
    const AccessNode *v = app.ui ? ui_access_nodes(app.ui, &seen) : NULL;
    for (int k = 0; k < seen; k++) warned |= str_eq(v[k].role, "alert") && v[k].name && strstr(v[k].name, l->subject) && strstr(v[k].name, "The connection broke while this letter was being sent");
    // Or it had been taken back in doubt, Send was pressed again, and the end came before that was an order: what has left since is an earlier try, and of that he had been told
    // (785). What the outbox had right after this start may be the one that was taken back
    bool earlier = go_of(l)->loose && !(l->taken && l->taken_life == l->life);
    for (int i = 0; i < 2; i++) earlier &= go_of(l)->arrived[i] <= go_of(l)->before[i] + go_of(l)->loose;
    const bool knew = (go_of(l)->back && go_of(l)->doubt) || (l->told_doubt && l->told_doubt > l->pressed_last); // or it had been taken back in doubt, and that was read, in a life before the last one
    if (open >= 0 && !out && (l->taking || warned || earlier || knew)) go_of(l)->doubt = true; // the program ended in the moment when it was taken back while in doubt: then it is right that it lies open
    else if (open >= 0 && (out || l->be || (l->pressed && went_since(l)))) { wrong("\"%s\" is open again as if it had not been sent, and is on its way as well", l->subject); l->both = true; return; }
    l->taking = false;
    if (open < 0 && out && was_back) { // the outbox has it again, in the version that it had there
        if (at_once && o.state != 2) for (int i = 0; i < 2; i++) go_of(l)->allowed[i] = MAX(go_of(l)->allowed[i], go_of(l)->before[i] + 1); // what Send had allowed, and no start allows more
        if (o.state != 2 && !at_once) { wrong(l->waited ? "\"%s\" was taken back while it waited for the connection; after the start it is on its way again%s" : "\"%s\" was taken back, and that was shown; after the start it is on its way again%s", l->subject, soon_cut(go_of(l))); l->both = true; return; }
        l->ver = version_in(l, o.subject), l->typed = l->words = go_of(l)->words;
        l->state = L_PRESSED, l->pressed = l->pressed_last = W->now, l->noted_at = l->noted_for = 0, l->rests = false;
        return;
    }
    if (open < 0 && out && version_in(l, o.subject) != l->ver) {
        if (l->taken) wrong("\"%s\" was sent in version %d, and after the start the outbox has version %d", l->subject, l->ver, version_in(l, o.subject));
        l->ver = version_in(l, o.subject), l->typed = l->words = go_of(l)->words;
        return;
    }
    if (open < 0 && (out || (l->pressed && has_it(l)) || l->be)) return; // it is on its way, or has gone: judged at the end
    // Nor where the power went so soon after the first word that the disk could not have it yet, and it had taken no copy of the letter, for it was full: nothing had been called kept, and what goes up is the version before that word
    const bool too_soon = W->last_end == END_CUT && W->met[F_FULL] && W->ended - l->w[0].typed < TIME_ENOUGH;
    const int had = W->last_end == END_QUIT && P->quit_at > l->w[0].typed ? l->typed : MAX(kept, W->met[F_SLOW] || too_soon ? 0 : 1); // the program ended by itself: then all of it has to be there. Else what he was told is kept, and one word: but not that on a slow disk, for which a moment after the last word may be too soon
    // He ended the program while it waited to go, and what is still open then is saved and closed: it has to stand in Drafts, whole. Not with Encrypt: then an open one on the server is to go
    if (open < 0 && !out && !has_it(l) && !l->on && P->quit_at > l->w[0].typed && (in_drafts(l, had) || draft_shown(l))) {
        bool line = true; // all the while
        for (double end = now_s() + 4 + 2 * W->mood.secret_slow; now_s() < end && !draft_shown(l) && !app_run.quitting;) lives(1), line &= account_count() && account_at(0)->state == ACC_OK && account_at(0)->sync >= 1;
        if (app_run.quitting) return;
        const bool shown = draft_shown(l), there = in_drafts(l, had);
        if (!shown && line) { wrong("\"%s\" was saved as a draft when the program ended, and does not stand in Drafts", l->subject); return; }
        say("person: \"%s\" %s", l->subject, !shown ? "was saved as a draft, and Drafts can show it only when there is a connection" : there ? "stands in Drafts, as it was when the program ended" : "stands in Drafts, and waits for the connection");
        if (had > 0 && (!shown || !there) && owed->n < COUNT(owed->v)) owed->v[owed->n] = *l, owed->v[owed->n++].typed = had; // whole, and not only its name
        anew(l);
        return;
    }
    if (open < 0 && l->taken && go_of(l)->loose && go_of(l)->arrived[0] && lies_in_sent(l)) { say("person: \"%s\" had arrived by an earlier try, and lies in Sent", l->subject); l->be = true; return; } // it was in doubt, taken back and sent again right before the end
    if (open < 0 && l->taken) { wrong("\"%s\" was in the outbox, and after the start it is nowhere", l->subject); anew(l); return; }
    // Taken back in doubt, and the end came while it was being changed, before that was called kept: but it had arrived as it was. That version lies in Sent (584)
    if (open < 0 && was_back && kept <= 0 && l->ver > 1 && !go_of(l)->pressed && l->go[l->ver - 2].doubt && l->go[l->ver - 2].arrived[0]) l->ver--, l->typed = l->words = go_of(l)->words;
    // Or it was in doubt, taken back and sent once more as it was, and an earlier try had arrived: it lies in Sent, and by that the program knows
    if (open < 0 && (was_back || go_of(l)->before[0]) && go_of(l)->arrived[0]) { go_of(l)->before[0] = go_of(l)->before[1] = 0; l->state = L_PRESSED, l->pressed = l->pressed_last = W->now, l->noted_at = l->noted_for = 0, l->rests = false; return; } // it had gone, and was given back all the same; the program knows it by now
    if (open < 0 && l->copied && !was_back) { wrong("\"%s\" had a copy on the disk for certain, and after the start it is nowhere", l->subject); anew(l); return; }
    if (open < 0 && was_back && (at_once || (l->unsaved_ver == l->ver && W->met[F_FULL]))) { say("person: the power went right after it was taken back"); anew(l); return; }
    if (open < 0 && was_back) { wrong("\"%s\" was taken back, and after the start it is nowhere", l->subject); anew(l); return; }
    if (open < 0 && kept > 0) { wrong("\"%s\" was called kept with %d words, and after the start it is nowhere", l->subject, kept); anew(l); return; }
    if (open >= 0 && open < kept) { wrong("\"%s\" was called kept with %d words, and comes back with %d", l->subject, kept, open); return; }
    const bool healthy = !W->met[F_FULL] && !W->met[F_SLOW] && !W->met[F_CUT] && W->mood.secret_slow < 2 && W->mood.slowness < 2 && !W->mood.hiccups;
    if (l->was_old && open < l->was_old && healthy && !in_drafts(l, l->was_old)) { wrong("%d words of \"%s\" were older than 9 seconds, and after the start %d are there", l->was_old, l->subject, MAX(open, 0)); return; }
    if (open < 0) { // it was never kept: the person writes it anew, with other words
        anew(l);
        return;
    }
    Composer *c = open_letter(l);
    i64 had_time = 0; // to bring it to the disk: a program that does not run writes nothing, and with the power its copy in memory goes too
    for (int i = 0; i < W->life && i < (int)COUNT(W->ends); i++) had_time += MAX(W->ends[i] - MAX(W->starts[i], l->on_at), 0);
    if (l->on && !c->d.encrypt && (cut_after(l->on_at) || (W->n_cuts && W->cuts[(W->n_cuts - 1) % COUNT(W->cuts)] >= l->on_at && had_time < TIME_ENOUGH))) say("person: Encrypt had been switched on just before the power went"), l->on = false;
    // The program was killed within a second of the switch: until then it does not say that the disk takes long, and what only memory had of it the power took later
    if (l->on && !c->d.encrypt && noted_not(l)) { say("person: Encrypt is off, as the program had said it might be"); anew(l); return; }
    if (l->on && !c->d.encrypt) { wrong("\"%s\" comes back, and Encrypt is off", l->subject); return; }
    if (c->d.encrypt) l->on = true; // the switch had been pressed, and the end came before we saw it
    if (!c->d.files.n && l->file.promised) { wrong("\"%s\" was called kept with its file, and comes back without it", l->subject); return; }
    l->file.on = c->d.files.n > 0;
    // The last words may be missing: they are typed again
    compose_step_up(c);
    settle(.3);
    // Sent, by all that the person saw, and it lies open again: that has to be said, or he believes that it has gone (778). Not where the program had no time to note that Send was pressed
    const bool noted = c->unsent_shown; // it stands above the words, and has been drawn
    bool undone = false; // the Undo that stood there was that of another letter
    for (int i = 0; i < P->letters; i++) undone |= P->l[i].wants_back >= l->pressed_last;
    if (noted) say("person: is told that \"%s\" was not sent", l->subject);
    if (l->state == L_PRESSED && !noted && !l->noted && !l->asked && !warned && !l->taking && !undone && !l->no_time) wrong("\"%s\" was sent, by all that the person saw, and lies open again without a word", l->subject);
    if (l->state == L_WRITING && noted && !W->n_cuts && !l->just_back && !l->told_unsure && !(l->noted_at && (W->met[F_FULL] || W->met[F_SLOW] || l->noted_for < 4 * SECOND))) wrong("the person is told that \"%s\" was not sent, and nobody had wanted that", l->subject);
    if (noted) l->noted_at = W->now; // noted_for goes on over all lives, until Send is pressed again. it takes two seconds to be read, and room on the disk to be remembered: until then it is said once more
    l->ver = version_in(l, c->subject.p);
    l->typed = l->was_old = l->old = open;
    if (go_of(l)->back) { // as it was before it was changed
        if (open < go_of(l)->words && at_once) l->words = MAX(l->words, go_of(l)->words);
        else if (open < go_of(l)->words) { wrong("\"%s\" was taken back, and comes back with %d of its %d words", l->subject, open, go_of(l)->words); return; }
        else l->words = open;
    }
    if (!click("Letter", "text")) { wrong("the letter that came back cannot be written in"); return; }
    send_key("ctrl+end");
    if (l->state == L_PRESSED) l->state = L_WRITING, l->pressed = 0; // it was not sent: Send is pressed again
}
static i64 last_moment(void) { return W->n_cuts ? W->cuts[(W->n_cuts - 1) % COUNT(W->cuts)] : 0; }
static void first_day(void) { // an account is added, and the program soon ended: the next start knows the password
    if (!P->starts++) {
        engine_add_account("ana@example.org", "Ana Test", "http://localhost:8080/jmap/session", "ana", "ana-secret", false);
        arm();
        settle(between(R_PERSON, 0, 2));
        ends_program();
        return;
    }
    P->calm_at = W->now, W->quiet_faults = true, W->down_until = MIN(W->down_until, W->now);
    for (double end = now_s() + 1500; now_s() < end && account_count() && account_at(0)->state != ACC_OK && account_at(0)->state != ACC_AUTH;) lives(1); // until it has signed in, or says that it cannot: between two tries it waits up to some minutes
    const Account *a = account_count() ? account_at(0) : NULL;
    if (!a && W->met[F_CUT]) return; // a new file has its name for certain only after some seconds
    if (!a) wrong("the account that was added is gone");
    else if (a->state != ACC_OK && (W->last_end != END_QUIT || P->quit_took > 7.9 || W->met[F_FULL]) && a->error && *a->error) return; // killed in the middle, or it took longer than the 8 seconds that are promised (486); and it says so
    else if (a->state != ACC_OK) wrong("after the first start the program does not know its password any more%s: %s", P->password == 0 || P->password_at > P->quit_at + SECOND * 95 / 100 ? ", its saving had not begun when it ended" : P->password == 1 ? ", it was being saved" : "", a->error ? a->error : "");
}
void person_plays(void) {
    for (int i = 0; i < P->letters; i++) {
        Letter *l = &P->l[i];
        l->dark = 0;
        l->hurt |= l->state == L_PRESSED && W->first_end - MAX(l->pressed_last, l->wants_back) < TIME_ENOUGH; // or the end came while it was being taken back. The first end: what followed may have been over in a moment, once or twice
        l->just_back = l->state == L_WRITING && (l->just_back || (l->back_at && W->first_end - l->back_at < TIME_ENOUGH));
        l->promised = l->kept, l->was_old = l->old;
        if (l->noted_at) l->noted_for += MAX(W->ended - l->noted_at, 0), l->noted_at = W->now; // as long as the program has run since it was said, over all its lives. The time in between does not count: nobody could read or remember anything then
        // What the outbox had is there after a power cut if it was brought to the disk (that the model of the disk knows), and it has to be brought there within some seconds
        if (W->last_end == END_CUT && !l->told_sent && (l->told_unsaved || (l->out_at >= W->log_sure && last_moment() - MAX(l->out_at, W->began) < TIME_ENOUGH) || (l->out_at && given_lost(l->out_at, l->taken_at)))) l->taken = false; // told_unsaved: he has read "This letter is not saved on the disk yet", and nothing else since
        if (!l->taken) l->out_at = 0;
        l->no_time |= l->state == L_PRESSED && !l->told_sent && (l->told_unsaved || W->met[F_FULL] || (W->hows[l->life] != END_QUIT && ((W->ended == W->ends[l->life] && W->disk.slow_until >= W->ended - 5 * SECOND) /* each step takes up to 4 s, and there are dozens */ || W->ends[l->life] - l->pressed_last < (W->met[F_SLOW] ? 30 : 1 + 2 * W->mood.secret_slow) * SECOND || cut_after(l->pressed_last) || order_lost(l->pressed_last)))); // on a full disk the letter is there as it was before Send, and that it was to go has no room
        for (int g = 0; g < l->ver; g++) for (int k = 0; k < 2; k++) if (l->told_unsure >> g & 1) l->go[g].allowed[k] = MAX(l->go[g].allowed[k], l->go[g].before[k] + (k == 0 || l->copy)); // of this version he has read "the disk is full and cannot note it. Keep Fosta open until there is room, or the letter may still be sent"
        l->file.promised = l->file.on && l->file.kept, l->file.leaves = false, l->asked_at = 0;
        // A deletion waits 12 s for its Undo (HOLD in act.c), and is in memory only: a program that dies meanwhile has not done it, and the draft lies in Drafts for the person to see (579)
        l->stays |= *l->thrown && W->last_end != END_QUIT && W->ended - l->thrown_at < 12 * SECOND + (W->last_end == END_CUT ? TIME_ENOUGH : SECOND);
        if (!l->stays) *l->thrown = 0;
    }
    W->first_end = 0;
    loop_before_sleep(stands_still, NULL);
    settle(.05);
    if (P->kind == 2) { moves_play(); return; }
    if (P->kind == 3) { choices_play(); return; }
    if (P->kind == 4) { things_play(); return; }
    if (P->kind == 1) { first_day(); if (!app_run.quitting) life_ends(END_DONE); return; }
    if (!P->starts++) lives(P->wait_first);
    else {
        looking = true;
        for (int i = 0; i < P->letters && !app_run.quitting; i++) looks(&P->l[i]);
        looking = false;
        lives(4 + 2 * W->mood.secret_slow); // what comes back late comes back before the person goes on
        for (int i = 0; i < P->letters && !app_run.quitting; i++) if (!P->l[i].both) twice_open(&P->l[i]);
        for (int i = app.composers.n; i-- > 0;) { // the end came before the first word: the letter is begun anew, under the same subject, and this one would be there beside it
            Composer *c = app.composers.v[i];
            const Letter *l = c->dead ? NULL : letter_of(c->subject.p);
            if (!c->dead && (!l || l->state == L_NEW)) {
                say("person: throws away what has not even a %s", l ? "word" : "subject");
                Letter *of = letter_of(c->subject.p);
                if (of && c->d.mark && !of->stays) snprintf(of->thrown, sizeof of->thrown, "%.24s", c->d.mark), of->thrown_at = W->now;
                compose_drop(c), toast_over();
            }
        }
    }
    for (int i = 0; i < P->letters && !app_run.quitting; i++) {
        Letter *l = &P->l[i];
        if (l->both || l->rests) continue;
        if (l->state == L_NEW) { if (!writes(l) && !app_run.quitting) { screen(); wrong("the letter could not be written"); return; } }
        else if (l->state == L_WRITING) goes_on_writing(l);
        if (l->state == L_WRITING) presses(l);
        // One person in six presses Send and ends the program in the next moment, with the letter still being encrypted, or its file on the way (778). By the seed, not by chance: the others stay as they were
        const u64 haste = hash_bytes(&W->seed, sizeof W->seed, 778);
        if (haste % 6 == 0 && i == P->letters - 1 && !P->quit_done && l->state == L_PRESSED && !others_open(l) && !app_run.quitting) {
            static const double pauses[] = {0, 0, .1, .3, .6, 1.5};
            P->quit_done = true;
            lives(pauses[haste / 6 % 6]);
            if (app_run.quitting) return;
            sees();
            if (l->asked) continue; // it did not go, and that was seen: an open letter would become a draft
            ends_program();
            return;
        }
        if (l->undo_after > 0) lives_on(P->undo * MAX(1, l->undo_after) + .5);
    }
    if (P->quit_after > 0 && !P->quit_done && !app_run.quitting) {
        lives_on(P->quit_after);
        for (int i = 0; i < 100 && app.composers.n && !app_run.quitting; i++) lives_on(1);
        P->quit_done = true;
        if (!app.composers.n) { ends_program(); return; } // an open letter would become a draft: that is not played yet
    }
    rests();
    if (app_run.quitting) return;
    for (int i = 0; i < 90 && (left_over() || open_there()) && !app_run.quitting; i++) lives(10);
    if (app_run.quitting) return;
    while (dark() && !app_run.quitting) lives(5);
    if (app_run.quitting) return;
    for (int i = 0; i < P->letters; i++) judge(&P->l[i]);
    for (int i = 0; i < owed->n; i++) {
        const Letter *l = &owed->v[i];
        if (!in_drafts(l, l->typed)) wrong("\"%s\" stood in Drafts after a start and waited for the connection, and the server never got its %d words", l->subject, l->typed);
        else if (!draft_shown(l)) wrong("\"%s\" was saved as a draft when the program ended, and does not stand in Drafts even now", l->subject);
    }
    for (int i = 0; i < 100 && account_count() && !mirrors(false); i++) lives(3); // an answer that never comes is waited for a minute
    if (account_count()) mirrors(true);
    life_ends(END_DONE);
}

// ── From one account into another ───────────────────────────────
// SIM_MOVES=1. Some letters lie in two accounts, of two servers or of one session, and the person takes them from the one into the other, copies them, changes his mind, stars them, puts them
// into the trash and ends the program, under all the faults. The rules: at no moment is a letter in neither (moves_gone, at every deletion that a server does); at rest both servers have
// what he wants, once, whole, and with the star it has, unless something was refused, and then it was said; what the program shows is what the servers have; and what he did is there after a start
enum { M_LETTERS = 8, M_BOXES = 5 };
typedef struct { int far, box; } Spot;
typedef struct { Spot at[2]; int n; bool star; } Want;   // where it is to be: once, or with a copy
typedef struct { char subject[20]; Bytes raw; Want want; bool loose; i64 at, full_to; } Piece_; // loose: nobody can say any more what has to come of it: refused, or a power cut has taken the order. at: when something was done with it last; full_to: the disk took nothing then, and until that moment
struct Moves {
    Piece_ v[M_LETTERS];
    int letters, steps, step;
    double pace;
    bool told;         // something did not go, and it was said: from then on he takes nothing back
    u32 acting, told_of; // in the middle of doing something with these; of these it was said that they did not go
    int told_n;        // and of so many without their names
    u32 counted;       // these were taken for some of them
    i64 alive;         // when the program was there last
    bool twice;        // that some lie in both
    char done[60];     // the last thing, for the log
};
#define V (W->person->moves)
void moves_new(void) {
    Moves *v = V = w_alloc(sizeof *v);
    P->letters = 0;
    server_far(dice(R_PERSON, 2));
    W->far->style = W->far->shared ? W->server->style : dice(R_SERVER, 2);
    W->far->cranky = W->server->cranky, W->far->chunks = W->server->chunks;
    W->server->line_ends = !dice(R_SERVER, 4), W->far->line_ends = !dice(R_SERVER, 3); // as James: a letter that is taken in is two or four bytes longer then
    v->letters = 1 + dice(R_PERSON, M_LETTERS);
    v->steps = 1 + dice(R_PERSON, 10);
    static const double paces[] = {0, .05, .5, 3, 20};
    v->pace = paces[dice(R_PERSON, COUNT(paces))];
    for (int i = 0; i < v->letters; i++) {
        Piece_ *x = &v->v[i];
        Buf b = {0};
        snprintf(x->subject, sizeof x->subject, "News %d", i);
        buf_fmt(&b, "From: Beka Test <beka@example.org>\r\nTo: ana@example.org\r\nSubject: %s\r\nDate: Tue, 29 Dec 2026 0%d:15:00 +0000\r\n", x->subject, i % 8);
        if (dice(R_PERSON, 5)) buf_fmt(&b, "Message-ID: <news%d@example.org>\r\n", dice(R_PERSON, 6) ? i : 0); // some have none, and some the same one
        const bool parts = i % 2 && (W->server->line_ends || W->far->line_ends); // only such letters are written anew there
        if (parts) buf_str(&b, "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"p\"\r\n\r\n--p\r\n");
        buf_fmt(&b, "Content-Type: text/plain; charset=utf-8\r\n\r\nHello Ana, this is letter %d.\r\n", i);
        for (int k = dice(R_PERSON, 3) ? 0 : dice(R_PERSON, 400); k > 0; k--) buf_fmt(&b, "Line %d of it, which makes it longer.\r\n", k);
        if (parts) buf_str(&b, "--p\r\nContent-Type: application/octet-stream; name=f.bin\r\nContent-Transfer-Encoding: base64\r\n\r\nQUIA/w==\r\n--p--\r\n");
        bytes_set(&x->raw, b.p, b.n);
        x->want = (Want){.at = {{!dice(R_PERSON, 4), 0}}, .n = 1};
        server_letter(x->want.at[0].far, b.p, b.n, 0);
        buf_free(&b);
    }
}
// What a server with the mood "adds line ends" makes of a letter, done again here, by the server's own rule and not by the program's: where it has parts, an empty line after the head, and one at the end, unless they are there
static void with_ends(const Bytes *a, Buf *out) {
    const char *p = (const char *)a->p, *head = memmem(p, a->n, "\r\n\r\n", 4);
    if (head && !memmem(p, (size_t)(head - p), "multipart/", 10)) head = NULL;
    const size_t h = head ? (size_t)(head - p) + 4 : a->n;
    buf_add(out, p, h);
    if (!head) return;
    if (a->n < h + 2 || memcmp(p + h, "\r\n", 2)) buf_add(out, "\r\n", 2);
    buf_add(out, p + h, a->n - h);
    if (memcmp(out->p + out->n - 4, "\r\n\r\n", 4)) buf_add(out, "\r\n", 2);
}
static bool same_raw(const Bytes *a, const Bytes *b) { // also when one of them, or both, have been through such a server
    if (a->n == b->n && !memcmp(a->p, b->p, a->n)) return true;
    if (!W->server->line_ends && !W->far->line_ends) return false;
    Buf x = {0}, y = {0};
    with_ends(a, &x); with_ends(b, &y);
    const bool same = x.n == y.n && !memcmp(x.p, y.p, x.n);
    buf_free(&x); buf_free(&y);
    return same;
}
void moves_gone(const Mail *m) { // a server deletes this one
    if (!V) return;
    for (int f = 0; f < 2; f++) {
        const Server *s = f ? W->far : W->server;
        for (int i = 0; i < s->mails.n; i++) if (!s->mails.v[i].gone && same_raw(&s->mails.v[i].raw, &m->raw)) return;
    }
    char *what = mail_header(&m->raw, "Subject");
    wrong("a letter is in neither account any more: \"%s\"", what ? what : "");
    free(what);
}
static Account *acc_at(int far) { for (int i = 0; i < account_count(); i++) if (str_eq(account_at(i)->email, "ana@example.org") == !far) return account_at(i); return NULL; }
static int box_at_(int far, int box) { char id[2] = {(char)('a' + box), 0}; const Account *a = acc_at(far); return a ? model_box_id(a->id, id) : 0; }
static int shown(const Piece_ *x, Want *w, int *ids) { // as the program shows it; how many
    int n = 0;
    *w = (Want){0};
    for (int i = 1, none = 0; none < 64; i++) {
        const Email *e = email_get(i);
        none = email_known(i) ? 0 : none + 1;
        if (!e || !str_eq(e->subject, x->subject)) continue;
        for (int b = 0; b < e->boxes.n; b++, n++) {
            const Mailbox *in = box_get(e->boxes.v[b]);
            if (n < 2 && in) w->at[n] = (Spot){in->account != acc_at(0)->id, *in->jid - 'a'}, ids[n] = e->id;
        }
        w->star |= (e->flags & F_STAR) != 0;
    }
    w->n = n;
    return n;
}
static bool spot_eq(Spot a, Spot b) { return a.far == b.far && a.box == b.box; }
static bool want_eq(const Want *a, const Want *b) {
    if (a->n != b->n) return false;
    if (a->n == 2) return (spot_eq(a->at[0], b->at[0]) && spot_eq(a->at[1], b->at[1])) || (spot_eq(a->at[0], b->at[1]) && spot_eq(a->at[1], b->at[0]));
    return a->n != 1 || (spot_eq(a->at[0], b->at[0]) && a->star == b->star);
}
static bool one_for_two(const Want *has, const Want *want) { return want->n == 2 && spot_eq(want->at[0], want->at[1]) && has->n == 1 && spot_eq(has->at[0], want->at[0]); } // a letter is moved to where a copy of it lies: one is enough
static const char *want_text(const Want *w) { static char t[4][80]; static int k; char *s = t[k = (k + 1) % 4]; int n = snprintf(s, 80, "%d:", w->n); for (int i = 0; i < MIN(w->n, 2); i++) n += snprintf(s + n, 80 - (size_t)n, " %s/%c", w->at[i].far ? "far" : "ana", 'a' + w->at[i].box); if (w->star) snprintf(s + n, 80 - (size_t)n, " star"); return s; }
static int named_in(const char *text) { for (int i = 0; V && i < V->letters; i++) { char name[40]; snprintf(name, sizeof name, "“%s”", V->v[i].subject); if (strstr(text, name)) return i; } return -1; }
static void things_told(const char *what);
void __real_model_says(int account, const char *what);
void __wrap_model_says(int account, const char *what) { __real_model_says(account, what); if (T_ && what) things_told(what); } // it calls account_say in its own file, and nobody here would hear it
void __real_account_say(Account *a, const char *what);
static void things_told(const char *what);
void __wrap_account_say(Account *a, const char *what) { // each sentence, also when the next one takes its place at once. It excuses the letters that it is about, and no others
    __real_account_say(a, what);
    if (what && str_ifind(what, "gone back to an older state")) wrong("the person is told that the server has gone back to an older state, and no server here ever does"); // then all that waits for it is given up
    if (T_ && what) things_told(what);
    if (!V || !what) return;
    const int i = named_in(what), n = atoi(what);
    const bool no = str_ifind(what, "could not be moved") || str_ifind(what, "could not be copied") || str_ifind(what, "cannot say whether a copy");
    if (!no) return;
    say("person: is told: %s", what);
    V->told = true;
    if (i < 0) { V->told_n += MAX(n, 1); return; }
    if (V->counted >> i & 1) V->told_n++, V->counted &= ~(1u << i); // it has a sentence of its own, which came a moment later: it was another one
    V->told_of |= 1u << i;
}
static void goes_on(double seconds) { // and hears what is said
    for (double end = now_s() + seconds; now_s() < end && !app_run.quitting;) {
        loop_step(MIN(.1, MAX(end - now_s(), .001)));
        if (V) V->alive = W->now;
        for (int i = 0; i < account_count(); i++) if (account_at(i)->error && str_ifind(account_at(i)->error, "here as well") && !V->twice) say("person: is told: %s", account_at(i)->error), V->twice = V->told = true;
    }
}
static bool excused(int i, const Want *is) { // was it said of this one?
    if (V->told_of >> i & 1) return true;
    if (V->twice && is->n > V->v[i].want.n) return true;
    if (!V->told_n) return false;
    V->told_n--, V->told_of |= 1u << i, V->counted |= 1u << i;
    return true;
}
static bool up(bool line) { // both accounts are there, with all that the disk had of them; line: and connected
    for (int f = 0; f < 2; f++) { const Account *a = acc_at(f); if (!a || !a->loaded || (line && (a->state != ACC_OK || a->sync < 1)) || !box_at_(f, 1)) return false; }
    return true;
}
static bool servers_have(const Piece_ *x, Want *w) { // false: something there is not whole
    *w = (Want){0};
    for (int f = 0; f < 2; f++) {
        const Server *s = f ? W->far : W->server;
        for (int i = 0; i < s->mails.n; i++) {
            const Mail *m = &s->mails.v[i];
            if (m->gone || !same_raw(&m->raw, &x->raw)) continue;
            for (int b = 0; b < M_BOXES; b++) if (m->boxes & 1u << b) { if (w->n < 2) w->at[w->n] = (Spot){f, b}; w->n++; }
            w->star |= mail_has(m, "$flagged");
        }
    }
    return true;
}
static void check_shown(const char *when) {
    for (int i = 0; i < V->letters && !app_run.quitting; i++) {
        Piece_ *x = &V->v[i];
        Want is;
        int ids[2];
        shown(x, &is, ids);
        if (x->loose || want_eq(&is, &x->want)) continue;
        for (int k = 0; k < 3 && !(V->told_of >> i & 1) && !V->told_n && !V->twice; k++) { // it may have jumped back this very moment, and is told of in the next
            const double t = now_s();
            goes_on(1);
            if (now_s() - t < 1.3) break; // else the program stood still, for the disk did, and has not said it yet
        }
        if (excused(i, &is)) x->loose = true;
        else { wrong("%s \"%s\" is shown as %s, and is to be %s, after: %s", when, x->subject, want_text(&is), want_text(&x->want), V->done); return; }
    }
}
static void judge_moves(void) {
    for (int f = 0; f < 2; f++) { // nothing but whole letters, and all of them shown
        const Server *s = f ? W->far : W->server;
        for (int i = 0; i < s->mails.n; i++) {
            const Mail *m = &s->mails.v[i];
            bool known = m->gone;
            char id[24];
            for (int k = 0; k < V->letters && !known; k++) known = same_raw(&m->raw, &V->v[k].raw);
            if (!known) { wrong("a letter came over that is not as it was"); return; }
            for (int k = 0; !m->gone && k < m->n_kw; k++) if (str_starts(m->kw[k], "$fosta-came-")) { wrong("a letter still bears the mark of an order that is over: %s m%daaaa", f ? "far" : "ana", m->id); return; }
            snprintf(id, sizeof id, "m%daaaa", m->id);
            const Email *e = model_find(acc_at(f)->id, id);
            if (m->gone == (e && email_live(e->id))) { wrong(m->gone ? "a letter is no longer on the server, and still in the list: %s %s" : "a letter lies on the server, and is not in the list: %s %s", f ? "far" : "ana", id); return; }
        }
    }
    for (int i = 0; i < V->letters; i++) {
        Piece_ *x = &V->v[i];
        Want has, is;
        int ids[2];
        servers_have(x, &has), shown(x, &is, ids);
        say("at rest: \"%s\" wanted %s, on the servers %s, shown %s%s", x->subject, want_text(&x->want), want_text(&has), want_text(&is), x->loose ? ", loose" : "");
        if (!has.n) wrong("\"%s\" is nowhere", x->subject);
        else if (has.n != is.n || !want_eq(&has, &is)) wrong("\"%s\" is shown as %s, and the servers have %s", x->subject, want_text(&is), want_text(&has));
        else if (!x->loose && !want_eq(&has, &x->want) && !one_for_two(&has, &x->want) && !excused(i, &has)) wrong("\"%s\" is %s at rest, and was to be %s", x->subject, want_text(&has), want_text(&x->want));
        else if (has.n > (x->loose || V->told_of >> i & 1 || V->twice ? 4 : 2)) wrong("\"%s\" lies there %d times", x->subject, has.n); // one that he was told could not be deleted counts, too
    }
}
static bool same_want(const Want *a, const Want *b) { return want_eq(a, b) && a->star == b->star; }
static void did(const Want *was) { // it is done, and an order for it lies on the disk, if that took it
    for (int k = 0; k < V->letters; k++) if (!same_want(&was[k], &V->v[k].want)) V->v[k].at = W->now, V->v[k].full_to = disk_full() ? W->disk.full_until : 0;
    V->acting = 0;
}
static void act_once(void) {
    static Want before[M_LETTERS]; static const char *named; static bool can_redo; static Want after[M_LETTERS]; // of the last thing, for Undo; not over a restart
    Moves *v = V;
    const int i = dice(R_PERSON, v->letters), what = dice(R_PERSON, 20);
    Piece_ *x = &v->v[i];
    Want is;
    int ids[2] = {0};
    shown(x, &is, ids);
    const int far = is.n ? is.at[0].far : 0, to = box_at_(!far, dice(R_PERSON, 3) ? 0 : 4);
    Want was[M_LETTERS];
    for (int k = 0; k < v->letters; k++) was[k] = v->v[k].want;
    const char *last = act_last();
    if (what < 7 && is.n == 1 && x->want.n == 1 && !x->loose) {
        snprintf(v->done, sizeof v->done, "move %d to %s", i, far ? "ana" : "far");
        say("person: %s", v->done);
        v->acting = 1u << i;
        act_move(ids, 1, to);
        x->want.at[0] = (Spot){!far, *box_get(to)->jid - 'a'};
    } else if (what < 9) { // several at once, all that lie there. Sent ones stay where they are when others go
        int all[M_LETTERS], n = 0;
        snprintf(v->done, sizeof v->done, "move many to %s", far ? "ana" : "far");
        say("person: %s", v->done);
        for (int k = 0; k < v->letters; k++) { Want w; int id[2]; if (shown(&v->v[k], &w, id) == 1 && w.at[0].far == far && w.at[0].box != 4 && v->v[k].want.n == 1 && !v->v[k].loose) all[n++] = id[0], v->acting |= 1u << k, v->v[k].want.at[0] = (Spot){!far, *box_get(to)->jid - 'a'}; }
        if (n) act_move(all, n, to);
    } else if (what < 11 && is.n == 1 && x->want.n == 1 && !x->loose) {
        snprintf(v->done, sizeof v->done, "copy %d to %s", i, far ? "ana" : "far");
        say("person: %s", v->done);
        v->acting = 1u << i;
        act_copy(ids, 1, to);
        x->want.at[1] = (Spot){!far, *box_get(to)->jid - 'a'}, x->want.n = 2;
    } else if (what < 15 && last && last == named && !v->told) {
        snprintf(v->done, sizeof v->done, "undo %.40s", last);
        say("person: %s", v->done);
        for (int k = 0; k < v->letters; k++) if (!same_want(&v->v[k].want, &before[k])) v->acting |= 1u << k;
        act_undo(NULL, 0);
        for (int k = 0; k < v->letters; k++) after[k] = v->v[k].want, v->v[k].want = before[k];
        named = NULL, can_redo = true;
        did(was);
        return;
    } else if (what < 16 && can_redo && !v->told) {
        snprintf(v->done, sizeof v->done, "redo");
        say("person: %s", v->done);
        for (int k = 0; k < v->letters; k++) if (!same_want(&v->v[k].want, &after[k])) v->acting |= 1u << k;
        act_redo(NULL, 0);
        for (int k = 0; k < v->letters; k++) before[k] = v->v[k].want, v->v[k].want = after[k];
        named = act_last(), can_redo = false;
        did(was);
        return;
    } else if (what < 18 && is.n == 1 && x->want.n == 1 && !x->loose) {
        snprintf(v->done, sizeof v->done, "star %d", i);
        say("person: %s", v->done);
        v->acting = 1u << i;
        act_flag(ids, 1, F_STAR, !is.star);
        x->want.star = !is.star;
    } else if (what < 19 && is.n == 1 && x->want.n == 1 && !x->loose && is.at[0].box != 1) {
        snprintf(v->done, sizeof v->done, "trash %d", i);
        say("person: %s", v->done);
        v->acting = 1u << i;
        act_trash(ids, 1);
        x->want.at[0].box = 1;
    } else { // the one account is full for a while
        Server *s = dice(R_PERSON, 2) ? W->far : W->server;
        if (!W->quiet_faults && !dice(R_PERSON, 2)) s->full = W->now + (i64)(between(R_PERSON, 1, 60) * 1e9), say("person: %s is full for %.0f s", s == W->far ? "far" : "ana", (double)(s->full - W->now) / 1e9);
    }
    if (act_last() != last) { memcpy(before, was, sizeof was); named = act_last(); can_redo = false; }
    did(was);
}
void moves_play(void) {
    Moves *v = V;
    const bool first = !P->starts++;
    for (int i = 0; i < v->letters; i++) { // only of what he did in that very moment, or just before the power went, or while the disk was full to the end of that run, nobody can say what has come of it
        Piece_ *x = &v->v[i];
        x->loose |= (v->acting >> i & 1) || (x->full_to && v->alive < x->full_to + 10 * SECOND);
        for (int k = 0; k < MIN(W->n_cuts, COUNT(W->cuts)); k++) x->loose |= x->at && W->cuts[k] >= x->at && W->cuts[k] - x->at < 60 * SECOND; // also when a life in between was over before he could look
        // What a slow disk had not taken when that run ended waits in memory for the next one, which puts it into the file as the first thing it does (store.c). If the power goes just then, it has never been on the disk
        for (int k = 0; W->met[F_SLOW] && k < MIN(W->n_cuts, COUNT(W->cuts)); k++) {
            int l = W->life - 1; // the run in which he did it. Where those after it were over as soon, it was still in memory after them
            bool soon = x->at && W->cuts[k] - W->lit[k] < 5 * SECOND;
            while (l > 0 && W->starts[l] > x->at) { if (W->ends[l] < W->cuts[k]) soon &= W->ends[l] - W->starts[l] < 5 * SECOND; l--; }
            x->loose |= soon && l > 0 && W->ends[l] <= W->lit[k] && W->ends[l] - x->at < 30 * SECOND;
        }
        x->full_to = 0;
    }
    v->acting = 0;
    if (first && !W->far->shared) engine_add_account("dato@example.org", "Dato Test", "http://localhost:8080/jmap/session", "dato", "dato-secret", false);
    for (double end = now_s() + 1500; now_s() < end && !up(first) && !app_run.quitting;) goes_on(.5);
    if (!up(first)) { wrong("the accounts do not come up"); return; }
    goes_on(first ? 5 : 1);
    if (first) {
        check_shown("at first");
        goes_on(40); // that there are two accounts is certain on the disk
        arm();
    } else {
        check_shown("after the start");
    }
    while (v->step < v->steps && !app_run.quitting) {
        v->step++;
        act_once();
        check_shown("at once");
        goes_on(v->pace * between(R_PERSON, .2, 2));
        if (!dice(R_PERSON, 12) && !app_run.quitting) { ends_program(); return; }
    }
    P->calm_at = P->calm_at ? P->calm_at : W->now + (i64)(between(R_PERSON, 5, 90) * 1e9);
    while (W->now < P->calm_at && !app_run.quitting) goes_on(.5);
    if (app_run.quitting) return;
    W->quiet_faults = true;
    for (int i = 0; i < PLANS; i++) W->plan[i].done = true;
    say("person: no more trouble from here on");
    W->down_until = MIN(W->down_until, W->now), W->disk.full_until = MIN(W->disk.full_until, W->now), W->disk.slow_until = MIN(W->disk.slow_until, W->now);
    W->far->full = W->server->full = 0;
    int still = 0;
    for (double end = now_s() + 4000; now_s() < end && still < 6 && !app_run.quitting;) goes_on(1), still = up(true) && !engine_pending() ? still + 1 : 0;
    if (app_run.quitting) return;
    if (still < 6) { for (int i = 0; i < account_count(); i++) say("account %s: state %d, %s", account_at(i)->email, account_at(i)->state, account_at(i)->error ? account_at(i)->error : ""); wrong("%d orders still wait after more than an hour", engine_pending()); return; }
    goes_on(700); // whatever would come a second time has time to do so, and what another program has done is seen
    if (!app_run.quitting) judge_moves(), life_ends(END_DONE);
}

#include "cards.h"

// ── What the window writes itself ───────────────────────────────
// SIM_CHOICES=1. The person changes settings, teaches the spelling words, lets pictures of senders load, sets, changes and takes away the lock, colours an account, signs in to another one and removes it,
// under all the faults. Each kind of choice has a number that only grows, and the program one that it says is certain. The rules: after a start each stands where it was last, or, when the power went or the disk
// was full, at any that came after the last certain one, and never at something in between: no lock that opens with neither passphrase, no account that is there and has lost its mail or its password
static const char *const C_NAMES[C_N] = {"the quiet hours", "the senders whose pictures load", "the learned words", "the colour of the account", "the lock", "the second account"};
#define C (P->choices)
void choices_new(void) {
    C = w_alloc(sizeof *C);
    P->letters = 0;
    server_far(false);
    C->steps = 3 + dice(R_PERSON, 25);
    static const double paces[] = {0, .02, .3, 2};
    C->pace = paces[dice(R_PERSON, COUNT(paces))];
}
static const char *pass_no(int n) { static char p[30]; snprintf(p, sizeof p, "passphrase %d", n); return p; }
static bool locks(int n) { return n % 3 != 0; } // each third takes it away
static Account *dato(void) { for (int i = 0; i < account_count(); i++) if (str_eq(account_at(i)->email, "dato@example.org")) return account_at(i); return NULL; }
static Account *ana(void) { for (int i = 0; i < account_count(); i++) if (str_eq(account_at(i)->email, "ana@example.org")) return account_at(i); return NULL; }
static bool stands(int what, int n) { // does the program show choice n of this?
    char t[40];
    switch (what) {
    case C_QUIET: { const char *is = setting_get("sim.choice"); return n ? cfg.quiet_from == n && cfg.quiet_to == n && is && atoi(is) == n : cfg.quiet_from <= 0 && !is; } // both kinds of a setting, and they go together
    case C_SENDER: snprintf(t, sizeof t, "sender%d@example.net", n); return (!n || sender_allowed(t)) && sender_allowed_count() == n;
    case C_WORD: { Buf b = {0}; late_read("/home/sim/config/fosta/words.txt", &b); int lines = 0; for (size_t i = 0; i < b.n; i++) lines += b.p[i] == '\n'; buf_free(&b); return lines == n; }
    case C_COLOUR: return !ana() || (n ? ana()->color == 0x102030u + (u32)n : ana()->color < 0x102031u || ana()->color > 0x1020ffu);
    case C_LOCK: return locks(n) ? lock_enabled() && lock_check(pass_no(n)) : !lock_enabled();
    default: return (dato() != NULL) == (n % 2 == 1);
    }
}
static void lock_told(void *user, int why) {
    const int n = (int)(intptr_t)user;
    say("person: %s, choice %d: %s", C_NAMES[C_LOCK], n, why ? strerror(why) : "certain");
    if (!why) C->sure[C_LOCK] = MAX(C->sure[C_LOCK], n);
    else if (W->met[F_FULL] && n == C->asked[C_LOCK]) while (C->asked[C_LOCK] > C->sure[C_LOCK] && !stands(C_LOCK, C->asked[C_LOCK])) C->asked[C_LOCK]--; // he is told that it was not saved, and the one before holds
    else if (!W->met[F_FULL]) wrong("the lock could not be saved, and the disk was well: %s", strerror(why));
}
static void chooses(int what) {
    char t[40];
    if (what == C_COLOUR && !ana()) return;
    if (what == C_QUIET && W->now - C->at[what] > SECOND * 6 / 10) C->quiet_n = C->asked[what];
    if (what == C_ACCOUNT) C->up &= C->asked[what] % 2 == 1;
    const int n = ++C->asked[what];
    C->at[what] = W->now, C->life[what] = W->life, C->acting = 1 + what;
    say("person: %s, choice %d", C_NAMES[what], n);
    if (what == C_QUIET) snprintf(t, sizeof t, "%d", n), cfg.quiet_from = cfg.quiet_to = n, setting_set("sim.choice", t);
    else if (what == C_SENDER) snprintf(t, sizeof t, "sender%d@example.net", n), sender_allow(t, true);
    else if (what == C_WORD) { snprintf(t, sizeof t, "word"); for (int k = 0, m = n; k < 4; k++, m /= 26) t[4 + k] = (char)('a' + m % 26); t[8] = 0; spell_learn(t); }
    else if (what == C_COLOUR) account_set(ana()->id, NULL, 0x102030u + (u32)n);
    else if (what == C_LOCK) lock_set(locks(n) ? pass_no(n) : NULL, lock_told, (void *)(intptr_t)n);
    else if (n % 2) engine_add_account("dato@example.org", "Dato Test", "http://localhost:8080/jmap/session", "dato", "dato-secret", false);
    else if (dato()) account_remove(dato()->id);
    C->acting = 0;
    if (what == C_LOCK && W->disk.full_until > W->now) return; // the disk may have refused it by now, while the passphrase was still being turned into its key: he hears of that in a moment (lock_told)
    if (!stands(what, n)) wrong("%s does not stand at once at choice %d", C_NAMES[what], n);
}
static void looks_after(void) {
    const bool unsaid = W->met[F_FULL];
    for (int i = 0; i < C_N; i++) {
        // The settings gather for .2 s before they are written, and the window may be a moment late. What was chosen in the last moment may be what the kill came into
        const bool fresh = C->acting == 1 + i || (i == C_QUIET && C->life[i] && W->ends[C->life[i]] - C->at[i] < SECOND * 6 / 10);
        bool cut = false;
        for (int k = 0; k < MIN(W->n_cuts, COUNT(W->cuts)); k++) cut |= C->at[i] && W->cuts[k] >= C->at[i];
        const int low = cut || unsaid ? C->sure[i] : fresh ? MAX(C->sure[i], i == C_QUIET ? C->quiet_n : C->asked[i] - 1) : C->asked[i];
        int is = -1;
        for (int n = C->asked[i]; n >= 0 && is < 0; n--) if (stands(i, n)) is = n;
        if (is < 0 && i == C_QUIET) say("quiet from %d to %d, and beside it %s; it was to be %d", cfg.quiet_from, cfg.quiet_to, setting_get("sim.choice"), C->asked[i]);
        if (is < 0) { wrong("%s stands after the start at nothing that was ever chosen", C_NAMES[i]); return; }
        if (i == C_ACCOUNT && is % 2 && C->asked[i] % 2 == 0 && is > low) is = C->asked[i] - 1; // there or not, and no more than that can be seen
        if (is < low && !(i == C_ACCOUNT && (low - is) % 2 == 0)) { wrong("%s stands after the start at choice %d; %d was the last, and %d was certain%s%s", C_NAMES[i], is, C->asked[i], C->sure[i], cut ? ", the power went" : "", unsaid ? ", the disk was full" : ""); return; }
        if (i == C_ACCOUNT) is = MAX(is, low);
        C->asked[i] = is, C->at[i] = 0, C->life[i] = 0, C->quiet_n = MIN(C->quiet_n, C->asked[C_QUIET]), C->sure[i] = MIN(C->sure[i], is);
    }
    C->acting = 0;
    if (dato() && dato()->state == ACC_AUTH && C->up && !W->met[F_FULL]) wrong("the second account is there after the start, and its password is gone");
}
extern int lock_rounds; // app/lock.c
void choices_play(void) {
    lock_rounds = 10;
    if (P->starts++) looks_after(); else arm();
    if (app_run.quitting || W->failed[0]) return;
    app.locked = false;
    lives(P->wait_first);
    for (; C->step < C->steps && !app_run.quitting; C->step++) {
        chooses(dice(R_PERSON, C_N));
        lives(C->pace * between(R_PERSON, .2, 2));
        C->up |= dato() && dato()->state == ACC_OK && !dato()->unsaved && !jmap_secret_saving();
        for (int i = 0; i < C_N; i++) if (i != C_LOCK && i != C_ACCOUNT && !W->met[F_SLOW] && !W->met[F_FULL] && C->at[i] && W->now - C->at[i] > CERTAIN) C->sure[i] = C->asked[i];
        if (!dice(R_PERSON, 14)) { ends_program(); return; }
    }
    if (app_run.quitting) return;
    W->quiet_faults = true;
    for (int i = 0; i < PLANS; i++) W->plan[i].done = true;
    W->down_until = MIN(W->down_until, W->now), W->disk.full_until = MIN(W->disk.full_until, W->now), W->disk.slow_until = MIN(W->disk.slow_until, W->now);
    const double last = now_s() + 1500;
    do { // a line that breaks in the last second comes back within the same time
        while (now_s() < last && !app_run.quitting && (mail_removing() || (dato() && dato()->state != ACC_OK && dato()->state != ACC_AUTH))) lives(1);
        lives(W->met[F_FULL] ? 25 : 1); // what a full disk refused is tried again every ten seconds
    } while (now_s() < last && !app_run.quitting && (mail_removing() || (dato() && dato()->state != ACC_OK && dato()->state != ACC_AUTH)));
    if (mail_removing()) wrong("the account is still being removed after 25 minutes");
    if (dato() && dato()->state != ACC_OK && dato()->state != ACC_ERROR && (C->up || dato()->state != ACC_AUTH)) wrong("the second account does not come up: %s", dato()->error ? dato()->error : "without a word");
    for (int i = 0; i < C_N; i++) if (!stands(i, C->asked[i])) wrong("%s does not stand at the last choice at the end", C_NAMES[i]);
    if (!W->failed[0]) life_ends(END_DONE);
}
#undef C

// ── The life in which everything is prepared ────────────────────
void person_setup(void) {
    char err[CRYPT_ERR] = "";
    settle(.05);
    if (!pgp_generate("Ana Test", "ana@example.org", "", err) || !pgp_generate("Beka Test", "beka@example.org", "", err) || !pgp_generate("Dato Test", "dato@example.org", "", err)) sim_bug("no keys: %s", err);
    engine_add_account("ana@example.org", "Ana Test", "http://localhost:8080/jmap/session", "ana", "ana-secret", false);
    for (double end = now_s() + 60; now_s() < end && !(account_at(0)->state == ACC_OK && !engine_pending());) settle(.1);
    if (account_at(0)->state != ACC_OK) sim_bug("the account does not come up: %s", account_at(0)->error);
    settle(10);
    app_quit();
}
void script_run(const char *path);
void script_run(const char *path) { (void)path; if (setting_up) person_setup(); else person_plays(); }
