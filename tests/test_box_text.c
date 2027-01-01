// uses: base/base.c base/json.c pim/mime*.c pim/charset.c pim/ics*.c pim/zone.c pim/vcard.c draw/image*.c draw/inflate.c sys/box.c sys/box_lock.c sys/box_image.c mail/plain.c
// Letters, calendars and contacts through the box: the same as without it, and nothing believed that a box says.
#include "../src/pim/box_text.c"
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks, failed;
#define CHECK(x, ...) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s ", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)

// ── The same ────────────────────────────────────────────────────
static void raws(const Mime *m, Buf *b) { for (; m; m = m->next) { put_bytes(b, m->raw, m->raw_n); raws(m->child, b); } }
static void whole(const Mime *m, const Email *e, Buf *b) {
    Holds h = {0};
    put_mime(b, m, &h, 0);
    raws(m, b);
    put_email(b, e);
}
// A box that somebody has taken over sends line ends where there is one line: they are gone when it has been read (389)
static void lines(void) {
    #define EVIL "Eve\nBcc: x\r\n\xE2\x80\xA8y\xE2\x80\xAEz"
    #define SAID "Eve Bcc: x yz"
    char evil[] = EVIL;
    Buf b = {0};
    Mime *m = mime_parse("Subject: a\r\n\r\nb", 15);
    Holds h = {0};
    size_t own;
    mime_own(m, &own);
    put_i64(&b, 0);
    free(m->name); m->name = xstrdup(EVIL);
    put_mime(&b, m, &h, 0);
    Email e = {.subject = evil, .preview = evil, .headers = evil, .text = evil, .list_id = evil, .message_id = evil, .references = evil};
    vec_push(&e.from, ((Addr){evil, evil}));
    vec_push(&e.files, ((Attachment){.blob = "part:0", .name = evil, .type = evil, .cid = evil}));
    put_email(&b, &e);
    Email *got = NULL;
    Mime *r = mime_from_box("Subject: a\r\n\r\nb", 15, &b, &got);
    CHECK(r && got);
    if (r && got) {
        const char *all[] = {r->name, got->subject, got->preview, got->list_id, got->message_id, got->references, got->from.v[0].name, got->from.v[0].email, got->files.v[0].name, got->files.v[0].type, got->files.v[0].cid};
        for (int i = 0; i < COUNT(all); i++) CHECK(str_eq(all[i], SAID), "%d: %s", i, all[i]);
        CHECK(str_eq(got->text, EVIL)); // words may have lines
    }
    mime_free(m); mime_free(r); email_drop(got); vec_free(&e.from); vec_free(&e.files);
    b.n = 0;
    put_str(&b, "REQUEST"); put_i64(&b, 0); put_i64(&b, 1);
    for (int i = 0; i < 8; i++) put_str(&b, evil); // uid, title, place, notes, url, zone, what the file calls it, rrule
    for (int i = 0; i < 3; i++) put_i64(&b, 0);
    for (int i = 0; i < 6; i++) put_i64(&b, 0); // the last: when it was written
    put_i64(&b, 0); put_i64(&b, 0); put_i64(&b, 1);
    put_str(&b, evil); put_str(&b, evil); for (int i = 0; i < 3; i++) put_i64(&b, 0);
    CalEvent **v;
    char method[16];
    int k = ics_from_box(&b, &v, method);
    CHECK(k == 1);
    if (k == 1) {
        CHECK(str_eq(v[0]->title, SAID) && str_eq(v[0]->place, SAID) && str_eq(v[0]->url, SAID) && str_eq(v[0]->uid, SAID) && str_eq(v[0]->guests.v[0].name, SAID) && str_eq(v[0]->guests.v[0].email, SAID) && str_eq(v[0]->notes, EVIL));
        ics_event_free(v[0]); free(v);
    }
    // A time out of all bounds costs the file nothing
    const char *odd[] = {"16010101T000000Z", "99991231T245960Z", "00010101T000000Z", "nonsense", "20261227T080000Z"};
    for (int i = 0; i < COUNT(odd); i++) {
        Buf f = {0}, a = {0};
        buf_fmt(&f, "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:a\r\nDTSTAMP:%s\r\nDTSTART:20270101T090000Z\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", odd[i]);
        box_do_ics((const u8 *)f.p, f.n, &a);
        k = ics_from_box(&a, &v, method);
        CHECK(k == 1 && v[0]->stamp >= 0 && (i < 4 || v[0]->stamp == time_parse_iso("2026-12-27T08:00:00Z")), "%s", odd[i]);
        if (k == 1) { ics_event_free(v[0]); free(v); }
        buf_free(&f); buf_free(&a);
    }
    b.n = 0;
    Contact c = {.name = evil, .company = evil, .title = evil, .nickname = evil, .notes = evil};
    vec_push(&c.emails, ((Field){evil, evil})); vec_push(&c.phones, ((Field){evil, evil})); vec_push(&c.links, ((Field){evil, evil})); vec_push(&c.addresses, ((Field){evil, evil}));
    put_contact(&b, &c);
    In in = {b.p, b.p + b.n, false};
    Contact *p = get_contact(&in, 1);
    CHECK(!in.bad && str_eq(p->name, SAID) && str_eq(p->company, SAID) && str_eq(p->title, SAID) && str_eq(p->nickname, SAID) && str_eq(p->emails.v[0].value, SAID) && str_eq(p->phones.v[0].label, SAID) && str_eq(p->links.v[0].value, SAID));
    CHECK(str_eq(p->addresses.v[0].value, EVIL) && str_eq(p->notes, EVIL));
    vcard_contact_free(p); vec_free(&c.emails); vec_free(&c.phones); vec_free(&c.links); vec_free(&c.addresses);
    buf_free(&b);
}
static double plain, boxed;
static int seen[3], valid_only;
static bool clean_utf8(const Buf *b) { // where the parser hands on what is no UTF-8, the reader makes it so: then the two may differ
    for (const char *s = b->p, *end = s + b->n; s < end;) { const char *was = s; if (utf8_next(&s, end) == 0xFFFD && s - was == 1) return false; }
    return true;
}
static bool unseen(const Buf *b) { // characters that steer a terminal and show nothing: the reader takes them away
    for (size_t i = 0; i < b->n; i++) if (b->p[i] == 0x7F || (i + 1 < b->n && (u8)b->p[i] == 0xC2 && ((u8)b->p[i + 1] & 0xE0) == 0x80)) return true;
    return false;
}
static void letter(const char *name, const char *p, size_t n) {
    double t = now_s();
    Mime *a = mime_parse(p, n);
    Email *ea = xcalloc(1, sizeof *ea);
    mime_to_email(a, ea);
    plain += now_s() - t;
    t = now_s();
    Email *eb = NULL;
    Mime *b = mime_foreign(p, n, &eb);
    boxed += now_s() - t;
    CHECK(b && eb, "%s is lost", name);
    if (!b || !eb) { mime_free(a), email_drop(ea); return; }
    Buf x = {0}, y = {0};
    whole(a, ea, &x);
    whole(b, eb, &y);
    bool same = x.n == y.n && !memcmp(x.p, y.p, x.n);
    if (!same && getenv("WHERE")) { size_t i = 0; while (i < MIN(x.n, y.n) && x.p[i] == y.p[i]) i++; printf("%s: %zu and %zu, differ at %zu:", name, x.n, y.n, i); for (size_t k = i > 40 ? i - 40 : 0; k < MIN(MIN(x.n, y.n), i + 24); k++) putchar(x.p[k] >= 32 && x.p[k] < 127 ? x.p[k] : 46); puts(""); }
    if (!same && (!clean_utf8(&(Buf){(char *)p, n, n}) || unseen(&x))) valid_only++; else CHECK(same, "%s", name);
    seen[0]++;
    buf_free(&x), buf_free(&y), mime_free(a), mime_free(b), email_drop(ea), email_drop(eb);
}
static void dates(const char *name, const char *p, size_t n) {
    Buf x = {0}, y = {0};
    CalEvent **v;
    char method[16];
    box_do_ics((const u8 *)p, n, &x);
    int k = ics_foreign(p, n, &v, method, 20);
    CHECK(k >= 0, "%s is lost", name);
    put_str(&y, method);
    put_i64(&y, k);
    for (int i = 0; i < k; i++) { // only what tells them apart; the rest is in bytes below
        CHECK(v[i]->start >= EARLIEST, "%s", name);
    }
    CalEvent **w;
    int j = ics_from_box(&x, &w, method); // what is written here and read back, against what came out of the box
    CHECK(j == k, "%s: %d and %d", name, j, k);
    for (int i = 0; i < MIN(j, k); i++) {
        const CalEvent *a = w[i], *b = v[i];
        CHECK(a->start == b->start && a->end == b->end && a->recurrence == b->recurrence && str_eq(a->uid, b->uid) && str_eq(a->title, b->title) && str_eq(a->zone, b->zone) && str_eq(a->zone_odd ? a->zone_odd : "", b->zone_odd ? b->zone_odd : "") && str_eq(a->rrule, b->rrule) &&
              str_eq(a->notes, b->notes) && str_eq(a->place, b->place) && a->exdates.n == b->exdates.n && a->guests.n == b->guests.n && a->alarms.n == b->alarms.n && a->all_day == b->all_day &&
              (!a->exdates.n || !memcmp(a->exdates.v, b->exdates.v, (size_t)a->exdates.n * 8)), "%s, event %d", name, i);
    }
    for (int i = 0; i < k; i++) ics_event_free(v[i]);
    for (int i = 0; i < j; i++) ics_event_free(w[i]);
    if (k > 0) free(v);
    if (j > 0) free(w);
    buf_free(&x), buf_free(&y);
    seen[1]++;
}
static void people(const char *name, const char *p, size_t n) {
    Contact **a = NULL, **b = NULL;
    int j = vcard_parse(p, n, &a), k = vcard_foreign(p, n, &b, 20);
    CHECK(j == k, "%s: %d and %d", name, j, k);
    for (int i = 0; i < MIN(j, k); i++) {
        Buf x = {0}, y = {0};
        vcard_write((const Contact *const *)&a[i], 1, &x);
        vcard_write((const Contact *const *)&b[i], 1, &y);
        const Image *q = a[i]->photo, *r = b[i]->photo;
        bool same = x.n == y.n && !memcmp(x.p, y.p, x.n) && a[i]->members.n == b[i]->members.n && !q == !r && (!q || (q->w == r->w && q->h == r->h && !memcmp(q->px, r->px, (size_t)q->w * (size_t)q->h * 4)));
        CHECK(same || !clean_utf8(&x), "%s, person %d", name, i);
        buf_free(&x), buf_free(&y);
    }
    for (int i = 0; i < j; i++) vcard_contact_free(a[i]);
    for (int i = 0; i < k; i++) vcard_contact_free(b[i]);
    free(a), free(b);
    seen[2]++;
}
static void folder(const char *dir, const char *ending, void (*fn)(const char *, const char *, size_t), int each) {
    DIR *d = opendir(dir);
    CHECK(d != NULL, "%s", dir);
    int i = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[600];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (e->d_name[0] == '.' || !str_ends(path, ending) || stat(path, &st) || !S_ISREG(st.st_mode) || i++ % each) continue;
        Buf b = {0};
        if (read_file(path, &b)) fn(path, b.p ? b.p : "", b.n);
        buf_free(&b);
    }
    if (d) closedir(d);
}
static void examples(const char *name, void (*fn)(const char *, const char *, size_t), int each) { // what the fuzzers have found
    char dir[] = "/tmp/fosta-text-XXXXXX", cmd[200];
    if (!mkdtemp(dir)) return;
    snprintf(cmd, sizeof cmd, "tar -xJf tests/fuzz/%s.txz -C %s", name, dir);
    if (system(cmd) == 0) folder(dir, "", fn, each); else CHECK(!"examples");
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) failed++;
}
static void sets(void) { // character sets that libc knows and a box has to bring along, and those that nobody has
    static const struct { const char *set, *bytes; } T[] = {{"gb2312", "\xC4\xE3\xBA\xC3"}, {"big5", "\xA7\x41\xA6\x6E"}, {"shift_jis", "\x82\xB1\x82\xF1"}, {"euc-jp", "\xA4\xB3\xA4\xF3"}, {"euc-kr", "\xBE\xC8\xB3\xE7"},
        {"iso-2022-jp", "\x1B$B$3$s\x1B(B"}, {"iso-2022-kr", "\x1B$)C\x0E>H3g\x0F"}, {"euc-tw", "\xC4\xE3\xC4\xE3"}, {"johab", "\x88\x61\x88\x61"}, {"windows-1251", "\xCF\xF0\xE8\xE2"}, {"geostd8", "\xC0\xC1\xC2"},
        {"koi8-t", "\xD0\xD2"}, {"tcvn", "\xB5\xB8"}, {"ibm1047", "\x81\x82"}, {"iso-2022-cn", "\x1B$)A\x0E\x44\x63\x0F"}, {"../../etc/passwd", "x"}, {"no-such-set", "\xE9"}};
    for (int i = 0; i < COUNT(T); i++) {
        Buf b = {0};
        buf_fmt(&b, "Subject: x\nContent-Type: text/plain; charset=\"%s\"\n\n%s\n", T[i].set, T[i].bytes);
        Email *e = NULL;
        Mime *m = mime_foreign(b.p, b.n, &e), *q = mime_parse(b.p, b.n);
        Email *f = xcalloc(1, sizeof *f);
        mime_to_email(q, f);
        CHECK(m && e, "%s is lost", T[i].set);
        if (e && !str_eq(e->text, f->text)) { printf("%s: \"%s\", and without a box \"%s\"\n", T[i].set, e->text, f->text); if (i < 13) failed++; }
        mime_free(m), mime_free(q), email_drop(e), email_drop(f), buf_free(&b);
    }
}
static void zones(void) {
    static const char *const T[] = {"Europe/Berlin", "US/Eastern", "Asia/Calcutta", "Georgian Standard Time", "W. Europe Standard Time", "(UTC+01:00) Amsterdam, Berlin, Bern, Rome, Stockholm, Vienna",
        "/mozilla.org/20050126_1/Europe/Paris", "Nowhere/Atlantis", "../../etc/passwd", "UTC", "GMT+3", "EST5EDT", ""};
    Buf b = {0};
    buf_str(&b, "BEGIN:VCALENDAR\r\nMETHOD:REQUEST\r\n");
    for (int i = 0; i < COUNT(T); i++) buf_fmt(&b, "BEGIN:VEVENT\r\nUID:%d\r\nSUMMARY:\xE1\x83\x90 %d\r\nDTSTART;TZID=\"%s\":20260701T100000\r\nDTEND;TZID=\"%s\":20260701T113000\r\nRRULE:FREQ=WEEKLY\r\nEND:VEVENT\r\n", i, i, T[i], T[i]);
    buf_str(&b, "BEGIN:VEVENT\r\nUID:local\r\nDTSTART:20260102T100000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
    dates("zones", b.p, b.n);
    CalEvent **v;
    char method[16];
    int n = ics_foreign(b.p, b.n, &v, method, 20);
    CHECK(n == COUNT(T) + 1 && str_eq(method, "REQUEST") && v[0]->start == 1782892800, "%d", n);
    for (int i = 0; i < n; i++) ics_event_free(v[i]);
    if (n > 0) free(v);
    buf_free(&b);
}
// ── Lies ────────────────────────────────────────────────────────
static u32 seed = 3;
static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 7) % n; }
static void spoil(const Buf *good, Buf *bad) {
    bad->n = 0;
    buf_add(bad, good->p, good->n);
    static const i64 odd[] = {-1, 0, 1, 2, 3, 100, 1ll << 24, 1ll << 31, 1ll << 40, INT64_MAX, INT64_MIN, -2, 0xFFFFFFFFll};
    for (u32 k = 1 + rnd(4); k--;) {
        size_t at = rnd((u32)bad->n);
        if (rnd(2)) bad->p[at] = (char)rnd(256);
        else { i64 v = odd[rnd(COUNT(odd))]; memcpy(bad->p + at, &v, MIN(sizeof v, bad->n - at)); }
    }
    if (!rnd(6)) bad->n = rnd((u32)bad->n);
}
static void lies(void) {
    static const char letter_[] = "From: Ana <ana@x.ge>\r\nTo: b@x.ge, C <c@x.ge>\r\nSubject: Hi\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=a\r\n\r\n--a\r\nContent-Type: text/plain\r\n\r\nText\r\n--a\r\n"
        "Content-Type: message/rfc822\r\n\r\nSubject: in\r\nContent-Type: text/html\r\n\r\n<p>x\r\n--a\r\nContent-Type: application/pdf; name=\"a.pdf\"\r\nContent-Transfer-Encoding: base64\r\n\r\nQUJD\r\n--a--\r\n";
    static const char dates_[] = "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:1\r\nSUMMARY:x\r\nDTSTART:20260701T100000Z\r\nRRULE:FREQ=DAILY\r\nEXDATE:20260702T100000Z\r\nATTENDEE;CN=A:mailto:a@x.ge\r\nBEGIN:VALARM\r\nTRIGGER:-PT5M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    Buf ask = {0}, good = {0}, bad = {0}, cal = {0}, card = {0};
    buf_ch(&ask, 1);
    buf_add(&ask, letter_, sizeof letter_ - 1);
    box_do_mime((const u8 *)ask.p, ask.n, &good);
    box_do_ics((const u8 *)dates_, sizeof dates_ - 1, &cal);
    put_i64(&card, 1); put_str(&card, "utf-8"); put_i64(&card, 1); put_i64(&card, 0); put_str(&card, "Ana"); for (int i = 0; i < 4; i++) put_str(&card, NULL); // one person, as vcard_box writes it
    Field f[] = {{(char *)"work", (char *)"a@x.ge"}};
    put_fields(&card, f, 1); put_fields(&card, NULL, 0); put_fields(&card, NULL, 0); put_fields(&card, NULL, 0);
    put_i64(&card, 19900524); put_i64(&card, 1); put_i64(&card, 0); put_str(&card, "{}"); put_i64(&card, 1); put_i64(&card, -1);
    Buf im = {0};
    Image *face = image_new(3, 3);
    image_to_box(face, 3, 3, -1, &im);
    put_bytes(&card, im.p, im.n);
    image_free(face), buf_free(&im);
    int taken[3] = {0};
    for (int i = -1; i < 200000; i++) { // the first round as it is
        #define TIGHT(src) if (i < 0) { bad.n = 0; buf_add(&bad, src.p, src.n); } else spoil(&src, &bad); Buf t = {.p = xmalloc(bad.n + 1), .n = bad.n}; memcpy(t.p, bad.p, bad.n)
        { TIGHT(good);
          Email *e = NULL;
          Mime *m = mime_from_box(letter_, sizeof letter_ - 1, &t, &e);
          if (m) {
              taken[0]++;
              Buf all = {0};
              whole(m, e, &all); // walks through everything
              for (int k = 0; k < e->files.n; k++) if (!mime_part(m, atoi(e->files.v[k].blob + 5))) CHECK(!"part");
              buf_free(&all);
          } else CHECK(i >= 0);
          mime_free(m), email_drop(e), free(t.p); }
        { TIGHT(cal);
          CalEvent **v;
          int k = ics_from_box(&t, &v, NULL);
          CHECK(i >= 0 || k == 1);
          taken[1] += k > 0;
          for (int j = 0; j < k; j++) ics_event_free(v[j]);
          free(k > 0 ? v : NULL), free(t.p); }
        { TIGHT(card);
          Vec(Contact *) v = {0};
          In r = {t.p, t.p + t.n, false};
          int all = -1, ok = vcards_from_box(&r, &all, 0, &v);
          CHECK(i >= 0 || (ok && v.n == 1));
          taken[2] += ok;
          for (int j = 0; j < v.n; j++) vcard_contact_free(v.v[j]);
          vec_free(&v), free(t.p); }
    }
    CHECK(taken[0] > 100 && taken[1] > 100 && taken[2] > 100);
    buf_free(&ask), buf_free(&good), buf_free(&bad), buf_free(&cal), buf_free(&card);
}
static void large(void) {
    Buf b = {0};
    for (int i = 0; i < 20000; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Person %d\r\nEMAIL:p%d@x.ge\r\nNOTE:%0400d\r\nEND:VCARD\r\n", i, i, i);
    Contact **v;
    double t = now_s();
    int n = vcard_foreign(b.p, b.n, &v, 20);
    printf("20000 contacts: %.0f ms\n", (now_s() - t) * 1e3);
    CHECK(n == 20000 && str_eq(v[19999]->name, "Person 19999"), "%d", n);
    for (int i = 0; i < n; i++) vcard_contact_free(v[i]);
    if (n > 0) free(v);
    buf_free(&b);
    CHECK(vcard_foreign("x", 1, &v, 5) == 0 && ics_foreign("x", 1, (CalEvent ***)&v, NULL, 5) == 0);
}
int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    setenv("TZ", "Asia/Tbilisi", 1);
    lines();
    for (int i = 1; i < argc; i++) folder(argv[i], ".eml", letter, 1);
    if (argc == 1) {
        static const char *const dirs[] = {"tests/pgp/fix", "tests/html/real", "tests/app/audit/files", "tests/app/reader/mail", "tests/stalwart/mail"};
        for (int i = 0; i < COUNT(dirs); i++) folder(dirs[i], ".eml", letter, 1);
        letter("nothing", "", 0);
        sets();
        zones();
        examples("mime", letter, 1);
        examples("cal", dates, 1);
        examples("card", people, 1);
        large();
        lies();
    }
    printf("%d letters (%.1f ms each here, %.1f through the box), %d calendars, %d files of contacts; %d letters with bytes that are no UTF-8 differ\n", seen[0], plain / MAX(seen[0], 1) * 1e3, boxed / MAX(seen[0], 1) * 1e3, seen[1], seen[2], valid_only);
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
