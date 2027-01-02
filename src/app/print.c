// A conversation on paper: laid out on pages of the size used here, looked at
// in a dialog, then saved as a PDF or handed to lp.
#include "app/reader.h"
#include "app/shell.h"
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

#define SIDE 68.0f       // margins, in CSS pixels (96 to the inch)
#define TOP 60.0f
#define FOOT 76.0f
// A page is 9 MB as a picture, and a long conversation has hundreds. So each is packed as soon as it is drawn, beside the window, and only those that are looked at are open
typedef struct { Image *im; Buf png; bool busy, seen, dropped; } Page; // busy: a job has it
enum { OPEN_PAGES = 6 }; // drawn, and not packed yet: then the next one waits
#define INK 0xFF17202Cu
#define SOFT 0xFF55606Eu
#define RULE 0xFFC9D0D8u

static struct {
    int one;             // the letter that can be printed alone
    bool open, only_one, laid_out, again;
    int thread;
    Vec(Letter *) letters;
    DocBox *box;
    int lost_times;
    Vec(bool) there; int turn; // of letters: it is ready; and which one is looked at next
    Vec(Page *) pages;
    double since;
    float w, h, scale;   // of a page
    bool us_paper;
    // How far the layout got
    int at;              // letter
    float offset;        // in its text
    float files;         // and in the names of its files: what is above that stands on a page already
    bool head_done;
    float subject_h;
    char subject[600];
    u32 serial;
} p;

// ── Collecting ──────────────────────────────────────────────────
static void page_free(Page *g) {
    if (g->busy) { g->dropped = true; return; } // its job frees it
    if (g->im) image_free(g->im);
    buf_free(&g->png);
    free(g);
}
typedef struct { Page *page; Image *im; Buf png; } Pack; // im: what is made of a packed one
static void pack_run(void *user) {
    Pack *k = user;
    if (k->page->png.n) k->im = png_decode((const u8 *)k->page->png.p, k->page->png.n);
    else png_encode(k->page->im->px, k->page->im->w, k->page->im->h, k->page->im->w, &k->png);
}
static void pack_done(void *user) {
    Pack *k = user;
    Page *g = k->page;
    g->busy = false;
    if (k->im) g->im = k->im, g->im->opaque = true; else g->png = k->png;
    if (g->dropped) page_free(g);
    free(k);
    views_repaint();
}
static void page_job(Page *g) { // packs it, or opens it again
    Pack *k = xcalloc(1, sizeof *k);
    k->page = g, g->busy = true;
    work_post(pack_run, pack_done, k);
}
static void pages_tidy(void) { // in each frame, before anything is drawn: those out of sight are closed
    for (int i = 0; i < p.pages.n; i++) {
        Page *g = p.pages.v[i];
        if (g->seen && !g->im && !g->busy) page_job(g);
        if (!g->seen && g->im && g->png.n && !g->busy) image_free(g->im), g->im = NULL;
        g->seen = false;
    }
}
static int pages_open(void) { int n = 0; for (int i = MAX(p.pages.n - 2 * OPEN_PAGES, 0); i < p.pages.n; i++) n += !p.pages.v[i]->png.n; return n; } // drawn, and not packed yet
static void pages_drop(void) {
    for (int i = 0; i < p.pages.n; i++) page_free(p.pages.v[i]);
    vec_free(&p.pages);
}

static void start_over(void) {
    pages_drop();
    p.at = 0;
    p.offset = 0;
    p.there.n = p.turn = 0;
    p.head_done = p.laid_out = false;
    p.since = now_s();
    p.serial++;
}

static void letters_drop(void) {
    for (int i = 0; i < p.letters.n; i++) letter_free(p.letters.v[i]);
    p.letters.n = 0;
    doc_box_free(p.box);
    p.box = NULL;
}

static void leave(void) {
    pages_drop();
    letters_drop();
    vec_free(&p.letters); vec_free(&p.there);
    u32 serial = p.serial;
    memset(&p, 0, sizeof p);
    p.serial = serial + 1;
}

static void collect(void) {
    letters_drop();
    const Thread *t = thread_get(p.thread);
    for (int i = t ? t->emails.n - 1 : -1; i >= 0; i--) { // newest first here, turned around below
        const Email *e = email_get(t->emails.v[i]);
        if (!e || (p.only_one ? e->id != p.one : e->flags & F_DRAFT)) continue;
        Letter *l = letter_new(e->id);
        l->paper = true;
        l->original = true; // ink on white, whatever the window looks like
        vec_push(&p.letters, l);
    }
    for (int i = 0, k = p.letters.n - 1; i < k; i++, k--) {
        Letter *l = p.letters.v[i];
        p.letters.v[i] = p.letters.v[k];
        p.letters.v[k] = l;
    }
    start_over();
}

// LC_PAPER says it; without it the clock does, since en_US is the language of
// many computers that stand elsewhere
static bool letter_sized_paper(void) {
    const char *set = getenv("LC_PAPER");
    if (set && *set) return strstr(set, "_US") || strstr(set, "_CA") || strstr(set, "_MX") || strstr(set, "_PH");
    const char *zone = getenv("TZ");
    char link[256];
    if (!zone || !*zone) {
        ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
        link[MAX(n, 0)] = 0;
        zone = link;
    }
    static const char *const there[] = {"America/New_York", "America/Chicago", "America/Denver", "America/Los_Angeles", "America/Phoenix", "America/Detroit",
                                        "America/Anchorage", "America/Toronto", "America/Vancouver", "America/Edmonton", "America/Halifax", "America/Winnipeg",
                                        "America/Mexico_City", "Pacific/Honolulu", "Asia/Manila"};
    for (int i = 0; i < COUNT(there); i++) if (strstr(zone, there[i])) return true;
    return false;
}

void print_thread(int thread) {
    if (!thread_get(thread)) return;
    leave();
    p.open = true;
    p.thread = thread;
    p.one = reader_meant(thread);
    p.us_paper = letter_sized_paper();
    p.w = p.us_paper ? 816 : 794;
    p.h = p.us_paper ? 1056 : 1123;
    collect();
    if (p.letters.n) subject_text(email_get(p.letters.v[0]->email), p.subject, sizeof p.subject);
    else p.open = false;
    ui_repaint(app.ui);
}

static TextStyle type(UI *ui, Type t) { // paper does not follow the text size of the window
    TextStyle st = ui_type(ui, t);
    st.size /= ui->text_scale > 0 ? ui->text_scale : 1;
    return st;
}
static float bare(UI *ui, DrawList *d, const Letter *l, float y) { // the words of a letter that could not be laid out
    float w = p.w - 2 * SIDE, h = dl_paragraph(d, type(ui, T_SMALL), rect(SIDE, y, w, 0), 17, 0, SOFT, tr("Shown as plain text, without its look and pictures."), -1) + 12;
    return h + dl_paragraph(d, type(ui, T_READ), rect(SIDE, y + h, w, 0), 24, 0, INK, plain_words(l->words), -1);
}
static float paper_height(UI *ui, Letter *l) {
    float w = p.w - 2 * SIDE;
    if (l->words) return bare(ui, NULL, l, 0);
    return doc_fit(l->doc, w, w, 1, l->type_key, &l->fit_key, &l->body_scale);
}

// A letter that its box died on is printed in its bare words, and all pages are laid out anew
static bool rescue(void) {
    if (!letters_rescue(p.letters.v, p.letters.n, &p.box, &p.lost_times)) return false;
    for (int i = 0; i < p.letters.n; i++) if (p.letters.v[i]->lost == LOST_SAID) letter_bare(p.letters.v[i]);
    start_over();
    return true;
}

// Bodies, signatures and pictures are there, or have had their time
static bool is_there(UI *ui, Letter *l) {
    l->box = p.box;
    letter_prepare(ui, l);
    const Email *e = letter_mail(l);
    if (e && (e->body == BODY_LOADING || e->body == BODY_NONE)) return false;
    if (l->crypto == 1 || (l->doc && (l->learnt < 2 || (paper_height(ui, l), doc_waits(l->doc))))) return false;
    for (const LetterPic *k = l->pics; k; k = k->next) if (k->state == PIC_WAIT) return false;
    return true;
}
static bool all_there(UI *ui) { // of 500 letters some in each frame, and all of them in turn
    const double until = now_s() + 0.012, was = doc_patience(0.012);
    const int n = p.letters.n;
    if (!p.box) p.box = doc_box_new();
    while (p.there.n < n) vec_push(&p.there, false);
    int left = 0, looked = 0;
    for (; looked < n && now_s() < until; looked++, p.turn = (p.turn + 1) % n)
        if (!p.there.v[p.turn] && is_there(ui, p.letters.v[p.turn])) p.there.v[p.turn] = true, p.since = now_s(); // as long as there is news nobody loses patience
    doc_patience(was);
    if (rescue()) { ui_repaint(ui); return false; }
    for (int i = 0; i < n; i++) left += !p.there.v[i];
    if (!left) return true;
    if (looked < n) { ui_repaint(ui); return false; }
    if (now_s() - p.since < 10) { ui_repaint_in(ui, 0.1); return false; }
    return true;
}

// ── Pages ───────────────────────────────────────────────────────

static float letter_head(UI *ui, DrawList *d, const Letter *l, float y, bool draw) {
    const Email *e = email_get(l->email);
    if (!e) return 0;
    static const Addr nobody = {"", ""};
    const Addr *from = e->from.n ? &e->from.v[0] : &nobody;
    float w = p.w - 2 * SIDE;
    const char *name = sender_name(e);
    char when[100];
    Buf to = {0};
    addrs_format(&e->to, false, &to);
    if (e->cc.n) { buf_str(&to, ", "); addrs_format(&e->cc, false, &to); }
    if (!to.p) buf_str(&to, "");
    TextStyle small = type(ui, T_SMALL);
    char line[2048];
    snprintf(line, sizeof line, tr("to %s"), to.p);
    float th = dl_paragraph(NULL, small, rect(0, 0, w - 96, 0), 17, 3, 0, line, -1);
    if (draw) {
        TextStyle big = type(ui, T_HEAD);
        float nw = MIN(text_width_l(d, big, name, -1) + 1, str_eq(name, from->email) ? w - 96 : (w - 96) * 0.6f);
        dl_label(d, big, rect(SIDE, y - 2, nw, 24), -1, INK, name_fit(ui, big, name, nw), -1);
        if (!str_eq(name, from->email)) dl_text(d, small, SIDE + nw + 7, y + 15, SOFT, address_fit(ui, small, from->email, w - 96 - nw - 7), -1);
        dl_paragraph(d, small, rect(SIDE, y + 24, w - 96, th), 17, 3, SOFT, line, -1);
        time_long(when, sizeof when, e->sent ? e->sent : e->date);
        dl_text(d, small, SIDE, y + 24 + th + 13, SOFT, when, -1);
        char letters[12];
        addr_letters(from, letters);
        const Contact *c = from->email ? contact_by_email(from->email) : NULL;
        if (!letter_forged(e)) dl_stamp(d, rect(p.w - SIDE - 60, y - 4, 60, 72), from->email ? from->email : "", letters, 1, e->sent ? e->sent : e->date, c ? c->photo : NULL, false);
    }
    buf_free(&to);
    return MAX(24 + th + 17, 72) + 20;
}

enum { FILE_LINE = 17 };
static float files_line(UI *ui, DrawList *d, const Letter *l, float y, float from, float room) { // d: from there, and no more than fits. Returns the height of all
    const Email *e = letter_mail(l);
    if (!e || !file_count(e)) return 0;
    Buf b = {0};
    buf_fmt(&b, "%s ", tr("Attachments:"));
    bool first = true;
    for (int i = 0; i < e->files.n; i++) {
        if (!file_shown(e, i)) continue;
        char name[256], size[32];
        file_safe_name(name, sizeof name, e->files.v[i].name);
        size_text(size, sizeof size, e->files.v[i].size);
        buf_fmt(&b, "%s%s (%s)", first ? "" : ", ", name, size);
        first = false;
    }
    if (d) dl_push_clip(d, rect(SIDE, y, p.w - 2 * SIDE, room), 0);
    float h = dl_paragraph(d, type(ui, T_SMALL), rect(SIDE, y + 12 - from, p.w - 2 * SIDE, 0), FILE_LINE, 0, SOFT, b.p, -1);
    if (d) dl_pop_clip(d);
    buf_free(&b);
    return h + 12;
}

// The last row above `to` where the page can be cut without going through a
// line of text or a picture: a row of one colour, or as good as that
static int cut_row(const Image *im, int from, int to, int x0, int x1) {
    for (int allowed = 0; allowed <= 4; allowed += 2)
        for (int y = to - 1; y > from; y--) {
            const u32 *row = im->px + (size_t)y * (size_t)im->w, *above = row - im->w;
            int changes = 0;
            for (int x = x0 + 1; x < x1 && changes <= allowed; x++) changes += row[x] != row[x - 1];
            if (changes <= allowed && !memcmp(row + x0, above + x0, (size_t)(x1 - x0) * 4)) return y;
        }
    return to;
}

// Sets one page and says whether anything is left
static bool next_page(UI *ui) {
    int at = p.at;
    float offset = p.offset, files = p.files;
    bool head_done = p.head_done;
    float bottom = p.h - FOOT, y = TOP;
    if (!p.pages.n) {
        float all = 0;
        for (int i = 0; i < p.letters.n; i++) {
            all += (p.letters.v[i]->doc || p.letters.v[i]->words ? paper_height(ui, p.letters.v[i]) : 0) + 120;
        }
        p.scale = all / (bottom - TOP) > 16 ? 200 / 96.0f : 240 / 96.0f; // many pages: fewer dots, less memory
    }
    DrawList *d = dl_new();
    int w = (int)lroundf(p.w * p.scale), h = (int)lroundf(p.h * p.scale), cut_from = 0;
    float slice_y = 0;
    bool sliced = false;
    dl_begin(d, p.w, p.h, p.scale);
    dl_rect(d, rect(0, 0, p.w, p.h), 0xFFFFFFFF, 0);
    if (!p.pages.n) {
        TextStyle st = type(ui, T_HERO);
        y += dl_paragraph(d, st, rect(SIDE, y - 6, p.w - 2 * SIDE, 0), 35, 6, INK, p.subject, -1) + 18;
        dl_rect(d, rect(SIDE, y, p.w - 2 * SIDE, 1), RULE, 0);
        y += 24;
    }
    while (p.at < p.letters.n && !sliced) {
        Letter *l = p.letters.v[p.at];
        if (!p.head_done) {
            float hh = letter_head(ui, d, l, y, false), apart = p.at && y > TOP + 1 ? 28 : 0; // a line and some space after the letter before it
            if (y + apart + hh + 60 > bottom + 0.01f && y > TOP + 1) break; // a head does not stand alone at the foot
            if (apart > 0) dl_rect(d, rect(SIDE, y, p.w - 2 * SIDE, 1), RULE, 0);
            y += apart;
            letter_head(ui, d, l, y, true);
            y += hh;
            p.head_done = true;
        }
        float doc_h = 0;
        if (l->doc || l->words) {
            doc_h = paper_height(ui, l);
            Rect fold = {0};
            bool pill = l->doc && doc_quote_button(l->doc, NULL, &fold); // it has no use on paper
            if (pill && fold.y + fold.h > doc_h - 60) doc_h = fold.y; // nothing follows it
            float left = doc_h - p.offset, room = bottom - y;
            Rect seen = rect(SIDE, y, p.w - 2 * SIDE, MIN(left, room));
            dl_push_clip(d, rect(SIDE - 8, y, p.w - 2 * SIDE + 16, seen.h), 0);
            if (l->doc) doc_draw(l->doc, d, SIDE, y - p.offset, seen); else bare(ui, d, l, y - p.offset);
            if (pill) dl_rect(d, rect(SIDE + fold.x - 2, y - p.offset + fold.y - 2, fold.w + 4, fold.h + 4), 0xFFFFFFFF, 0);
            dl_pop_clip(d);
            if (left > room) { slice_y = y; cut_from = (int)((y + room * 0.55f) * p.scale); sliced = true; break; }
            y += left;
        } else y += dl_paragraph(d, type(ui, T_BODY), rect(SIDE, y, p.w - 2 * SIDE, 0), 20, 0, SOFT, tr("The text of this letter had not been loaded when it was printed."), -1);
        float fh = files_line(ui, NULL, l, y, 0, 0) - p.files, room = bottom - y;
        if (fh > room) {
            p.offset = doc_h;
            if (fh <= bottom - TOP && y > TOP + 1) break; // the files go on the next page
            const float fits = floorf((room - 12) / FILE_LINE) * FILE_LINE + (p.files > 0 ? 0 : 12); // more than one page of them: whole lines here, and there it goes on
            if (fits >= FILE_LINE) files_line(ui, d, l, y, p.files, fits), p.files += fits;
            break;
        }
        files_line(ui, d, l, y, p.files, fh);
        y += fh + 28;
        p.offset = 0, p.files = 0;
        p.head_done = false;
        p.at++;
    }
    for (int i = at; i < p.letters.n; i++)
        if (p.letters.v[i]->doc && doc_waits(p.letters.v[i]->doc)) { // a part of it was not here in time: this page once more
            p.at = at, p.offset = offset, p.files = files, p.head_done = head_done;
            dl_free(d);
            return true;
        }
    TextStyle small = type(ui, T_TINY);
    dl_label(d, small, rect(SIDE, p.h - 52, p.w - 2 * SIDE - 80, 20), -1, SOFT, p.subject, -1);
    char number[32];
    snprintf(number, sizeof number, "%d", p.pages.n + 1);
    dl_label(d, small, rect(p.w - SIDE - 60, p.h - 52, 60, 20), 1, SOFT, number, -1);

    Image *im = image_new(w, h);
    im->opaque = true;
    im->frames = 1;
    Target *t = target_new();
    IRect dmg[16];
    dl_render(d, t, im->px, w, h, w, dmg, COUNT(dmg));
    target_free(t);
    dl_free(d);
    if (sliced) {
        int end = (int)(bottom * p.scale), cut = cut_row(im, cut_from, end, (int)(SIDE * p.scale), (int)((p.w - SIDE) * p.scale));
        for (int row = cut; row < end + 1 && row < h; row++)
            for (int x = 0; x < w; x++) im->px[(size_t)row * (size_t)w + (size_t)x] = 0xFFFFFFFF;
        p.offset += (float)cut / p.scale - slice_y;
    }
    Page *g = xcalloc(1, sizeof *g);
    g->im = im;
    vec_push(&p.pages, g);
    page_job(g);
    if (p.at == at && p.offset <= offset && p.files <= files && p.head_done == head_done && p.at < p.letters.n) { // this page has brought nothing further, and no other would: on with the next letter
        log_msg("print: letter %d does not go on", p.at);
        p.at++, p.offset = p.files = 0, p.head_done = false;
    }
    return p.at < p.letters.n;
}

// ── To a file or to the printer ─────────────────────────────────
typedef struct { Vec(Page *) pages; Buf pdf; bool ok, to_printer; char name[700]; } Job;

static Image *job_page(void *user, int i) {
    const Page *g = ((Job *)user)->pages.v[i];
    Image *im = png_decode((const u8 *)g->png.p, g->png.n);
    if (im) im->opaque = true;
    return im;
}
static void job_run(void *user) {
    Job *j = user;
    j->ok = pdf_write_pages(job_page, j, j->pages.n, &j->pdf);
}

static void job_done(void *user) {
    Job *j = user;
    if (!j->ok) ui_toast(app.ui, tr("The PDF could not be made"), NULL, NULL, NULL);
    else if (!j->to_printer) save_bytes(j->name, j->pdf.p, j->pdf.n);
    else {
        char path[2048];
        // Whoever uses this computer can see how programs were started, and the printer keeps a list of its jobs: neither gets the subject
        bool ok = hand_file("letter.pdf", j->pdf.p, j->pdf.n, path, sizeof path);
        char *argv[] = {"lp", "-t", APP_NAME, path, NULL};
        if (plat_headless()) log_msg("print: %s", path); // a script must not use up somebody's paper
        if (ok && (plat_headless() || sys_spawn(argv, NULL))) ui_toast(app.ui, tr("Sent to the printer"), NULL, NULL, NULL);
        else ui_toast(app.ui, tr("Printing did not work. Save it as a PDF instead."), NULL, NULL, NULL);
    }
    for (int i = 0; i < j->pages.n; i++) page_free(j->pages.v[i]);
    vec_free(&j->pages);
    buf_free(&j->pdf);
    free(j);
    views_repaint();
}

static void hand_over(bool to_printer) {
    Job *j = xcalloc(1, sizeof *j);
    j->pages.v = p.pages.v; j->pages.n = p.pages.n; j->pages.cap = p.pages.cap;
    p.pages.v = NULL; p.pages.n = p.pages.cap = 0;
    j->to_printer = to_printer;
    snprintf(j->name, sizeof j->name, "%s.pdf", p.subject);
    work_post(job_run, job_done, j);
    p.open = false;
}

// ── The dialog ──────────────────────────────────────────────────
void print_view(UI *ui) {
    if (!p.open) { if (p.thread) leave(); return; }
    if (p.again) { p.again = false; collect(); }
    pages_tidy();
    if (!p.laid_out && pages_open() >= OPEN_PAGES) ui_repaint(ui); // the packing comes behind
    else if (!p.laid_out && all_there(ui)) {
        bool more = next_page(ui);
        p.laid_out = !rescue() && !more;
        ui_repaint(ui);
    }
    const Theme *t = ui->t;
    Rect b;
    if (!ui_modal_begin(ui, ID("print"), &p.open, 860, MIN(680, ui->h - 40), &b)) return;
    ui_access(ui, ID("print"), b, "dialog", tr("Print"), NULL);
    bool narrow = b.w < 620;
    Rect side = narrow ? cut_bottom(&b, 148) : cut_right(&b, 280);
    dl_rect4(ui->d, b, t->ink, narrow ? (float[4]){14, 14, 0, 0} : (float[4]){14, 0, 0, 14});

    // The pages as they will come out
    int n = p.pages.n;
    float w = floorf(MIN(b.w - 64, 440)), h = roundf(w * p.h / p.w), total = 28 + (float)MAX(n, 1) * (h + 20) + 8;
    Scroll s = ui_scroll_begin(ui, ID("print pages"), b, total);
    for (int i = 0; i < MAX(n, 1); i++) {
        Rect at = rect(roundf(b.x + (b.w - w) / 2), roundf(b.y + 28 + (float)i * (h + 20) - *s.offset), w, h);
        if (at.y > b.y + b.h || at.y + h < b.y) continue;
        dl_shadow(ui->d, at, 2, 16, 4, t->shadow);
        dl_rect(ui->d, at, 0xFFFFFFFF, 2);
        if (i < n) p.pages.v[i]->seen = true;
        if (i < n && p.pages.v[i]->im) dl_image(ui->d, p.pages.v[i]->im, 0, at, 0, 1);
        else ui_spinner(ui, at.x + w / 2, at.y + 120, 10, SOFT);
        ui_access(ui, ID("print page %d", i), at, "image", arena_printf(&ui->frame, tr("Page %d of %d"), i + 1, n), NULL);
    }
    ui_scroll_end(ui, &s);

    side = inset(side, 24, 24);
    ui_text(ui, cut_top(&side, 28), T_TITLE, t->text, -1, tr("Print"));
    cut_top(&side, 4);
    const char *paper = p.us_paper ? tr("US Letter") : "A4";
    const bool ready = p.laid_out && !pages_open(); // and the last ones are packed: as long as the buttons wait for that, no number is said
    const char *what = !ready ? n < 10 ? tr("Laying out the pages") : arena_printf(&ui->frame, tr("Laying out the pages: %d so far"), n)
                       : n == 1 ? arena_printf(&ui->frame, tr("1 page, %s"), paper) : arena_printf(&ui->frame, tr("%d pages, %s"), n, paper);
    ui_text(ui, cut_top(&side, 20), T_BODY, t->text2, -1, what);
    ui_access(ui, ID("print count"), side, "status", what, NULL);
    const Thread *th = thread_get(p.thread);
    if (!narrow && th && th->emails.n > 1) {
        cut_top(&side, 24);
        int sel = p.only_one;
        if (ui_radio(ui, ID("print all"), cut_top(&side, 32), !sel, tr("The whole conversation"))) sel = 0;
        if (ui_radio(ui, ID("print one"), cut_top(&side, 32), sel, app.query.threads ? tr("Only the newest letter") : tr("Only this letter"))) sel = 1;
        if (sel != p.only_one) { p.only_one = sel; p.again = true; ui_repaint(ui); } // the pages are drawn already: they go in the next frame
    }
    bool printer = plat_headless() || in_path("lp");
    int off = ready && n ? 0 : BTN_DISABLED;
    if (p.laid_out && !ready) ui_repaint_in(ui, .05);
    if (narrow) cut_top(&side, 12);
    Rect row = narrow ? cut_top(&side, 36) : cut_bottom(&side, 36);
    float go_w = ui_button_width(ui, IC_PRINT, tr("Print"), BTN_PRIMARY), save_w = ui_button_width(ui, IC_DOWNLOAD, tr("Save as PDF"), 0);
    if (narrow) { // each as wide as its words need, and what is left between them
        float more = MAX(0, MIN(376, row.w) - 8 - go_w - save_w) / 2;
        go_w = MIN(go_w + more, row.w), save_w = MIN(save_w + more, row.w);
    } else go_w = save_w = row.w;
    if (printer && ui_button(ui, ID("print go"), narrow ? cut_left(&row, go_w) : row, IC_PRINT, tr("Print"), BTN_PRIMARY | off)) hand_over(true);
    if (printer) { if (narrow) cut_left(&row, 8); else { cut_bottom(&side, 8); row = cut_bottom(&side, 36); } }
    if (p.open && ui_button(ui, ID("print save"), narrow ? cut_left(&row, save_w) : row, IC_DOWNLOAD, tr("Save as PDF"), (printer ? 0 : BTN_PRIMARY) | off)) hand_over(false);
    ui_modal_end(ui);
}
