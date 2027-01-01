// uses: base/base.c base/json.c pim/outlook*.c pim/mime*.c pim/charset.c pim/ics*.c pim/zone.c pim/vcard.c mail/plain.c draw/image*.c draw/inflate.c draw/fill.c draw/path.c draw/svg*.c font/*.c pim/box_text.c sys/box.c sys/box_lock.c sys/box_image.c
// winmail.dat and .msg. The meetings and what has to come out of them are those of [MS-OXCICAL] 3.4, the packed text is that of [MS-OXRTFCP] 3.1; the files around them are written here
#include "pim/outlook.h"
#include "sys/box.h"
#include <time.h>

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
static void same(const char *got, const char *want, const char *what, int line) {
    checks++;
    if (got && want ? !strcmp(got, want) : got == want) return;
    bad++;
    printf("line %d, %s:\n  got  %s\n  want %s\n", line, what, got ? got : "(null)", want ? want : "(null)");
}
#define SAME(got, want) same(got, want, #got, __LINE__)
void event_free(CalEvent *e) { ics_event_free(e); }

// ── Items, to be written in both ways ───────────────────────────
typedef struct { int guid; u32 id, type; Buf data; } P; // guid: 0 plain, 1 appointment, 2 meeting, 3 address
typedef struct I I;
struct I { Vec(P) p; Vec(I *) people, files; I *inside; };
static const u8 GUIDS[3][16] = {{0x02, 0x20, 6, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46}, {0x90, 0xDA, 0xD8, 0x6E, 0x0B, 0x45, 0x1B, 0x10, 0x98, 0xDA, 0, 0xAA, 0, 0x3F, 0x13, 0x05}, {0x04, 0x20, 6, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static I *item(void) { return xcalloc(1, sizeof(I)); }
static void item_drop(I *it) {
    if (!it) return;
    for (int i = 0; i < it->p.n; i++) buf_free(&it->p.v[i].data);
    for (int i = 0; i < it->people.n; i++) item_drop(it->people.v[i]);
    for (int i = 0; i < it->files.n; i++) item_drop(it->files.v[i]);
    item_drop(it->inside);
    vec_free(&it->p); vec_free(&it->people); vec_free(&it->files);
    free(it);
}
static void bytes(I *it, int guid, u32 id, u32 type, const void *p, size_t n) { P x = {.guid = guid, .id = id, .type = type}; buf_add(&x.data, p, n); vec_push(&it->p, x); }
static void number(I *it, int guid, u32 id, u32 type, i64 v) { bytes(it, guid, id, type, &v, 8); }
static void when(I *it, int guid, u32 id, const char *iso) { number(it, guid, id, 0x40, (time_parse_iso(iso) + 11644473600) * 10000000); }
static void words(I *it, int guid, u32 id, const char *utf8) { // UTF-16
    Buf b = {0};
    for (const char *s = utf8, *end = s + strlen(s); s < end;) { u32 c = utf8_next(&s, end); if (c >= 0x10000) { c -= 0x10000; u16 a[2] = {(u16)(0xD800 + (c >> 10)), (u16)(0xDC00 + (c & 1023))}; buf_add(&b, a, 4); } else { u16 a = (u16)c; buf_add(&b, &a, 2); } }
    bytes(it, guid, id, 0x1F, b.p ? b.p : "", b.n);
    buf_free(&b);
}
static void hex(I *it, int guid, u32 id, const char *s) {
    Buf b = {0};
    for (; s[0] && s[1]; s += 2) { char t[3] = {s[0], s[1], 0}; buf_ch(&b, (char)strtoul(t, NULL, 16)); }
    bytes(it, guid, id, 0x102, b.p, b.n);
    buf_free(&b);
}
static I *one(I *it, bool file) { I *x = item(); if (file) vec_push(&it->files, x); else vec_push(&it->people, x); return x; }
static void n16(Buf *b, u32 v) { u16 x = (u16)v; buf_add(b, &x, 2); }
static void n32(Buf *b, u32 v) { buf_add(b, &v, 4); }

// ── winmail.dat ─────────────────────────────────────────────────
static void attribute(Buf *b, int level, u32 id, const void *p, size_t n) {
    u32 sum = 0;
    buf_ch(b, (char)level); n32(b, id); n32(b, (u32)n);
    if (n) buf_add(b, p, n);
    for (size_t i = 0; i < n; i++) sum += ((const u8 *)p)[i];
    n16(b, sum);
}
static void tnef(const I *it, Buf *b);
static void pad(Buf *b) { while (b->n % 4) buf_ch(b, 0); }
static void list(const I *it, Buf *b) {
    n32(b, (u32)(it->p.n + (it->inside != NULL)));
    for (int i = 0; i < it->p.n; i++) {
        const P *p = &it->p.v[i];
        const bool fixed = p->type != 0x1E && p->type != 0x1F && p->type != 0x102;
        n32(b, p->type | (p->guid ? 0x8000u + (u32)i : p->id) << 16);
        if (p->guid) { buf_add(b, GUIDS[p->guid - 1], 16); n32(b, 0); n32(b, p->id); }
        if (fixed) { buf_add(b, p->data.p, p->type == 0x40 || p->type == 0x14 ? 8 : 4); continue; }
        n32(b, 1); n32(b, (u32)p->data.n); buf_add(b, p->data.p ? p->data.p : "", p->data.n); pad(b);
    }
    if (!it->inside) return;
    static const u8 LETTER[16] = {7, 3, 2, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
    Buf in = {0};
    tnef(it->inside, &in);
    n32(b, 0x3701000D); n32(b, 1); n32(b, (u32)in.n + 16); buf_add(b, LETTER, 16); buf_add(b, in.p, in.n); pad(b);
    buf_free(&in);
}
static void tnef(const I *it, Buf *b) {
    Buf t = {0};
    const u32 pages[2] = {1251, 0};
    n32(b, 0x223E9F78); n16(b, 1);
    attribute(b, 1, 0x00089006, "\0\0\1\0", 4);
    attribute(b, 1, 0x00069007, pages, 8);
    list(it, &t);
    attribute(b, 1, 0x00069003, t.p, t.n);
    for (int i = 0; i < it->files.n; i++) {
        attribute(b, 2, 0x00069002, "\1\0\0\0\0\0\0\0\0\0\0\0\0\0", 14);
        t.n = 0;
        list(it->files.v[i], &t);
        attribute(b, 2, 0x00069005, t.p, t.n);
    }
    buf_free(&t);
}

// ── .msg ────────────────────────────────────────────────────────
typedef struct { char name[33]; bool storage; int parent, first, next; Buf data; u32 at; } Node;
typedef struct { Vec(Node) v; Buf entries; int names; } Cfb;
static int node(Cfb *c, int parent, const char *name, bool storage, const void *p, size_t n) {
    Node x = {.storage = storage, .parent = parent, .first = -1, .next = -1};
    snprintf(x.name, sizeof x.name, "%s", name);
    if (n) buf_add(&x.data, p, n);
    vec_push(&c->v, x);
    const int me = c->v.n - 1;
    if (me) c->v.v[me].next = c->v.v[parent].first, c->v.v[parent].first = me;
    return me;
}
static void msg_item(Cfb *c, int at, const I *it, size_t head) {
    Buf props = {0};
    char name[40];
    for (size_t i = 0; i < head; i++) buf_ch(&props, 0);
    for (int i = 0; i < it->p.n; i++) {
        const P *p = &it->p.v[i];
        u32 id = p->id;
        if (p->guid) { id = 0x8000u + (u32)c->names++; n32(&c->entries, p->id); n16(&c->entries, (u32)(p->guid + 2) << 1); n16(&c->entries, id - 0x8000); }
        const u32 tag = id << 16 | p->type;
        n32(&props, tag); n32(&props, 6);
        if (p->type != 0x1E && p->type != 0x1F && p->type != 0x102) { buf_add(&props, p->data.p, 8); continue; }
        n32(&props, (u32)p->data.n); n32(&props, 0);
        snprintf(name, sizeof name, "__substg1.0_%08X", tag);
        node(c, at, name, false, p->data.p, p->data.n);
    }
    node(c, at, "__properties_version1.0", false, props.p, props.n);
    buf_free(&props);
    for (int i = 0; i < it->people.n; i++) { snprintf(name, sizeof name, "__recip_version1.0_#%08X", (unsigned)i); msg_item(c, node(c, at, name, true, NULL, 0), it->people.v[i], 8); }
    for (int i = 0; i < it->files.n; i++) { snprintf(name, sizeof name, "__attach_version1.0_#%08X", (unsigned)i); msg_item(c, node(c, at, name, true, NULL, 0), it->files.v[i], 8); }
    if (it->inside) msg_item(c, node(c, at, "__substg1.0_3701000D", true, NULL, 0), it->inside, 24);
}
typedef Vec(u32) Table;
static u32 stream(Buf *out, Table *fat, const char *p, size_t n) { // into sectors of 512; where it begins
    if (!n) return 0xFFFFFFFE;
    const u32 at = (u32)fat->n;
    for (size_t i = 0; i < n; i += 512) {
        const size_t k = MIN(n - i, 512);
        buf_add(out, p + i, k);
        for (size_t j = k; j < 512; j++) buf_ch(out, 0);
        const u32 next = i + 512 < n ? (u32)fat->n + 1 : 0xFFFFFFFE;
        vec_push(fat, next);
    }
    return at;
}
static void msg(const I *it, Buf *out) {
    Cfb c = {0};
    Table fat = {0}, small_fat = {0};
    Buf body = {0}, small = {0}, dir = {0}, t = {0};
    node(&c, 0, "Root Entry", true, NULL, 0);
    c.v.v[0].first = -1;
    msg_item(&c, 0, it, 32);
    const int names = node(&c, 0, "__nameid_version1.0", true, NULL, 0);
    node(&c, names, "__substg1.0_00020102", false, GUIDS, sizeof GUIDS);
    node(&c, names, "__substg1.0_00030102", false, c.entries.p, c.entries.n);
    node(&c, names, "__substg1.0_00040102", false, NULL, 0);
    for (int i = 1; i < c.v.n; i++) {
        Node *x = &c.v.v[i];
        if (x->storage) continue;
        if (x->data.n >= 4096) { x->at = stream(&body, &fat, x->data.p, x->data.n); continue; }
        x->at = x->data.n ? (u32)small_fat.n : 0xFFFFFFFE;
        for (size_t k = 0; k < x->data.n; k += 64) {
            for (size_t j = 0; j < 64; j++) buf_ch(&small, k + j < x->data.n ? x->data.p[k + j] : 0);
            const u32 next = k + 64 < x->data.n ? (u32)small_fat.n + 1 : 0xFFFFFFFE;
            vec_push(&small_fat, next);
        }
    }
    const u32 small_at = stream(&body, &fat, small.p, small.n), links_at = stream(&body, &fat, (char *)small_fat.v, (size_t)small_fat.n * 4), links_n = ((u32)small_fat.n * 4 + 511) / 512;
    for (int i = 0; i < c.v.n; i++) {
        const Node *x = &c.v.v[i];
        u8 e[128] = {0};
        for (int k = 0; x->name[k]; k++) e[2 * k] = (u8)x->name[k];
        e[64] = (u8)(2 * strlen(x->name) + 2);
        e[66] = i ? x->storage ? 1 : 2 : 5;
        const u32 links[3] = {0xFFFFFFFF, i ? (u32)x->next : 0xFFFFFFFF, (u32)x->first}, where[2] = {i ? x->at : small_at, i ? (u32)x->data.n : (u32)small.n};
        memcpy(e + 68, links, 12); memcpy(e + 116, where, 8);
        buf_add(&dir, e, 128);
    }
    const u32 dir_at = stream(&body, &fat, dir.p, dir.n);
    const u32 tables = ((u32)fat.n + 127) / 127 + 1, table_at = (u32)fat.n;
    for (u32 i = 0; i < tables; i++) vec_push(&fat, 0xFFFFFFFD);
    while (fat.n % 128) vec_push(&fat, 0xFFFFFFFF);
    buf_add(&t, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\x3E\0\3\0\xFE\xFF\x09\0\6\0\0\0\0\0\0\0", 40);
    n32(&t, 0); n32(&t, (u32)fat.n / 128); n32(&t, dir_at); n32(&t, 0); n32(&t, 4096); n32(&t, links_at); n32(&t, links_n); n32(&t, 0xFFFFFFFE); n32(&t, 0);
    CHECK(tables < 109 && (u32)fat.n / 128 <= tables);
    for (u32 i = 0; i < 109; i++) n32(&t, i < (u32)fat.n / 128 ? table_at + i : 0xFFFFFFFF);
    buf_add(out, t.p, t.n); buf_add(out, body.p, body.n); buf_add(out, fat.v, (size_t)fat.n * 4);
    for (int i = 0; i < c.v.n; i++) buf_free(&c.v.v[i].data);
    vec_free(&c.v); buf_free(&c.entries); vec_free(&fat); vec_free(&small_fat);
    buf_free(&body); buf_free(&small); buf_free(&dir); buf_free(&t);
}

// ── Reading ─────────────────────────────────────────────────────
static const char AROUND[] = "From: Elizabeth Andersen <eandersen@contoso.com>\r\nTo: \"Shu Ito\" <sito@contoso.com>, pcook@contoso.com\r\nCc: aweiler@contoso.com\r\nSubject: x\r\n";
static const char *beside; // the words that the letter has already
static OutlookRead whole; // what the last one said of itself
static void open_it(const Buf *file, bool worded, Buf *out) { // as the box does
    Buf in = {0};
    buf_ch(&in, worded); n32(&in, (u32)(sizeof AROUND - 1 + (beside ? strlen(beside) + 1 : 0))); buf_str(&in, AROUND); if (beside) buf_ch(&in, 0), buf_str(&in, beside); buf_add(&in, file->p, file->n);
    static int kept;
    char path[4096];
    if (getenv("SAMPLES") && snprintf(path, sizeof path, "%s/%d", getenv("SAMPLES"), kept++) > 0 && kept < 100) write_file(path, in.p, in.n, 0600); // for the fuzzer to begin with: tests/fuzz/keep.sh outlook DIR
    box_do_outlook((u8 *)in.p, in.n, out);
    buf_free(&in);
    whole = out->n > 1 ? (OutlookRead)out->p[0] : OUTLOOK_NOT;
    if (out->n) memmove(out->p, out->p + 1, out->n--);
}
static OutlookRead now = OUTLOOK_ALL; // what the next ones have to say
typedef struct { Mime *m; Email e; } Read;
static Read read_it(const I *it, bool as_msg, bool worded) {
    Buf file = {0}, out = {0};
    if (as_msg) msg(it, &file); else tnef(it, &file);
    CHECK(outlook_begins(file.p, file.n));
    open_it(&file, worded, &out);
    if (!out.n || whole != now) bad++, printf("a letter called %d calls itself %d\n", (int)now, (int)whole);
    checks++;
    Read r = {.m = mime_parse(out.p ? out.p : "", out.n)};
    mime_to_email(r.m, &r.e);
    buf_free(&file); buf_free(&out);
    return r;
}
static void done(Read *r) {
    Email *e = &r->e;
    char *s[] = {e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->html, e->text, e->headers, e->list_unsub, e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
    Addrs *a[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < COUNT(a); i++) { for (int k = 0; k < a[i]->n; k++) free(a[i]->v[k].name), free(a[i]->v[k].email); vec_free(a[i]); }
    for (int i = 0; i < e->files.n; i++) { Attachment *f = &e->files.v[i]; free(f->part), free(f->blob), free(f->name), free(f->type), free(f->cid); }
    vec_free(&e->files);
    mime_free(r->m);
}
static const Buf *file_of(const Read *r, const char *name) {
    for (int i = 0; i < r->e.files.n; i++) if (str_eq(r->e.files.v[i].name, name)) return &mime_part(r->m, atoi(r->e.files.v[i].blob + 5))->body;
    return NULL;
}
static int events(const Read *r, CalEvent ***v, char method[16]) {
    const Buf *b = file_of(r, "invitation.ics");
    *method = 0;
    return b ? ics_parse(b->p, b->n, v, method) : 0;
}
static void drop_all(CalEvent **v, int n) { for (int i = 0; i < n; i++) ics_event_free(v[i]); if (n) free(v); }
#define AT(iso) time_parse_iso(iso)

// ── The meetings of [MS-OXCICAL] 3.4 ────────────────────────────
#define PACIFIC "E001000000000000C4FFFFFF000000000B00000001000200000000000000000000000300000002000200000000000000"
#define GOID(day) "040000008200E00074C5B7101A82E008" day "3046642B576AC801000000000000000010000000622C639E40D09342B747A1672730CBBA"
static I *status_meeting(const char *kind, const char *goid, const char *recur) {
    I *it = item();
    words(it, 0, 0x001A, kind); words(it, 0, 0x0037, "Fabrikam Project Status Meeting");
    when(it, 1, 0x820D, "2008-02-13T22:00:00Z"); when(it, 1, 0x820E, "2008-02-13T22:30:00Z"); when(it, 2, 0x1A, "2008-02-08T21:33:20Z");
    words(it, 1, 0x8208, "Conference Room 123"); hex(it, 1, 0x8233, PACIFIC); hex(it, 2, 0x03, goid);
    number(it, 1, 0x8201, 3, 1); number(it, 1, 0x8205, 3, 2); number(it, 1, 0x8223, 0x0B, recur != NULL);
    if (recur) hex(it, 1, 0x8216, recur);
    return it;
}
static void test_series(void) {
    for (int way = 0; way < 2; way++) {
        CalEvent **v;
        char method[16];
        i64 at[8];
        // 3.4.1: every Wednesday
        I *it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), "043004300B2001000000C0210000010000000000000008000000232000000A000000000000000000000000000000003FC30CDF80E95A0630000009300000480300006603000000000000000000000000");
        if (way) for (int i = 0; i < 2; i++) { I *who = one(it, false); words(who, 0, 0x3001, i ? "Patrick" : "Shu Ito"); words(who, 0, 0x39FE, i ? "pcook@contoso.com" : "sito@contoso.com"); number(who, 0, 0x0C15, 3, 1); }
        if (way) words(it, 0, 0x0042, "Elizabeth Andersen"), words(it, 0, 0x5D02, "eandersen@contoso.com");
        Read r = read_it(it, way, true);
        int n = events(&r, &v, method);
        SAME(method, "REQUEST"); CHECK(n == 1);
        if (n == 1) {
            SAME(v[0]->uid, GOID("00000000")); SAME(v[0]->title, "Fabrikam Project Status Meeting"); SAME(v[0]->place, "Conference Room 123"); SAME(v[0]->zone, "America/Los_Angeles");
            CHECK(v[0]->start == AT("2008-02-13T22:00:00Z") && v[0]->end == AT("2008-02-13T22:30:00Z") && v[0]->sequence == 1 && v[0]->stamp == AT("2008-02-08T21:33:20Z") && v[0]->busy);
            CHECK(rrule_expand(v[0], v[0]->start, v[0]->start + 36 * 86400, at, 8) == 6 && at[1] == AT("2008-02-20T22:00:00Z") && at[5] == AT("2008-03-19T21:00:00Z")); // by its own clock, over the change of it
            CHECK(v[0]->guests.n == (way ? 3 : 4) && v[0]->guests.v[0].organizer);
            if (v[0]->guests.n > 2) { SAME(v[0]->guests.v[0].email, "eandersen@contoso.com"); SAME(v[0]->guests.v[1].name, "Shu Ito"); SAME(v[0]->guests.v[2].email, "pcook@contoso.com"); }
        }
        drop_all(v, n); done(&r); item_drop(it);
        // 3.4.2: one day is called off
        it = status_meeting("IPM.Schedule.Meeting.Canceled", GOID("07D8051C"), NULL);
        r = read_it(it, way, true); n = events(&r, &v, method);
        SAME(method, "CANCEL"); CHECK(n == 1 && v[0]->cancelled && v[0]->recurrence == AT("2008-05-28T21:00:00Z"));
        if (n == 1) SAME(v[0]->uid, GOID("00000000"));
        drop_all(v, n); done(&r); item_drop(it);
        // 3.4.3: and is left out of the series
        it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), "043004300B2001000000C0210000010000000000000008000000232000000A0000000000000001000000A08DC50C00000000003FC30CDF80E95A0630000009300000480300006603000000000000000000000000");
        r = read_it(it, way, true); n = events(&r, &v, method);
        CHECK(n == 1 && v[0]->exdates.n == 1 && v[0]->exdates.v[0] == AT("2008-05-28T21:00:00Z"));
        drop_all(v, n); done(&r); item_drop(it);
    }
}
// Rules of our own. first: the first day, in minutes since 1601
static void recur(Buf *b, u32 often, u32 pattern, u32 period, u32 which, u32 nth, u32 ends, u32 times, u32 first, u32 last, const u32 *gone, u32 gone_n, u32 changed) {
    n16(b, 0x3004); n16(b, 0x3004); n16(b, often); n16(b, pattern); n16(b, 0); n32(b, 0); n32(b, period); n32(b, 0);
    if (pattern) n32(b, which);
    if (pattern == 3) n32(b, nth);
    n32(b, ends); n32(b, times); n32(b, 1); n32(b, gone_n);
    for (u32 i = 0; i < gone_n; i++) n32(b, gone[i]);
    n32(b, changed);
    for (u32 i = 0; i < changed; i++) n32(b, gone[i]);
    n32(b, first); n32(b, last); n32(b, 0x3006); n32(b, 0x3009); n32(b, 600); n32(b, 690); // from 10:00 to 11:30
}
static u32 minutes(int y, int m, int d) { return (u32)((civil_days(y, m, d) + 134774) * 1440); }
static void test_rules(void) {
    static const struct { u32 often, pattern, period, which, nth, ends, times; int first[3], last[3]; const char *rule, *third; } RULES[] = {
        {0x200A, 0, 2880, 0, 0, 0x2022, 5, {2031, 2, 3}, {2031, 2, 11}, "FREQ=DAILY;INTERVAL=2;COUNT=5", "2031-02-07"}, {0x200A, 1, 1, 0x3E, 0, 0x2023, 10, {2031, 2, 6}, {4500, 1, 1}, "FREQ=WEEKLY;INTERVAL=1;BYDAY=MO,TU,WE,TH,FR;WKST=MO", "2031-02-10"},
        {0x200B, 1, 2, 0x0A, 0, 0x2021, 0, {2031, 2, 3}, {2031, 6, 1}, "FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,WE;WKST=MO;UNTIL=20310601", "2031-02-17"}, {0x200C, 2, 1, 15, 0, 0x2023, 0, {2031, 2, 15}, {4500, 1, 1}, "FREQ=MONTHLY;INTERVAL=1;BYMONTHDAY=15", "2031-04-15"},
        {0x200C, 2, 1, 31, 0, 0x2023, 0, {2031, 1, 31}, {4500, 1, 1}, "FREQ=MONTHLY;INTERVAL=1;BYMONTHDAY=-1", "2031-03-31"}, {0x200C, 2, 1, 30, 0, 0x2023, 0, {2031, 1, 30}, {4500, 1, 1}, "FREQ=MONTHLY;INTERVAL=1;BYMONTHDAY=28,29,30;BYSETPOS=-1", "2031-03-30"},
        {0x200C, 3, 1, 0x04, 2, 0x2023, 0, {2031, 2, 11}, {4500, 1, 1}, "FREQ=MONTHLY;INTERVAL=1;BYDAY=TU;BYSETPOS=2", "2031-04-08"}, {0x200C, 3, 3, 0x3E, 5, 0x2023, 0, {2031, 2, 28}, {4500, 1, 1}, "FREQ=MONTHLY;INTERVAL=3;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1", "2031-08-29"},
        {0x200D, 2, 12, 26, 0, 0x2023, 0, {2031, 5, 26}, {4500, 1, 1}, "FREQ=YEARLY;INTERVAL=1;BYMONTH=5;BYMONTHDAY=26", "2033-05-26"}, {0x200D, 3, 12, 0x01, 5, 0x2023, 0, {2031, 3, 30}, {4500, 1, 1}, "FREQ=YEARLY;INTERVAL=1;BYMONTH=3;BYDAY=SU;BYSETPOS=-1", "2033-03-27"}};
    for (int i = 0; i < COUNT(RULES); i++) {
        const typeof(RULES[0]) *q = &RULES[i];
        Buf b = {0};
        recur(&b, q->often, q->pattern, q->period, q->which, q->nth, q->ends, q->times, minutes(q->first[0], q->first[1], q->first[2]), minutes(q->last[0], q->last[1], q->last[2]), NULL, 0, 0);
        n16(&b, 0); n32(&b, 0); n32(&b, 0);
        I *it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), NULL);
        it->p.v[it->p.n - 1].data.p[0] = 1; // it repeats
        bytes(it, 1, 0x8216, 0x102, b.p, b.n);
        Read r = read_it(it, i & 1, true);
        CalEvent **v;
        char method[16], day[40] = "";
        i64 at[3];
        int n = events(&r, &v, method), o[6];
        CHECK(n == 1);
        if (n == 1) {
            char *plain = xstrdup(v[0]->rrule ? v[0]->rrule : ""); // UNTIL comes back in UTC
            char *u = strstr(plain, "UNTIL=");
            if (u) u[14] = 0;
            SAME(plain, q->rule);
            free(plain);
            CHECK(rrule_expand(v[0], v[0]->start, v[0]->start + 1200 * (i64)86400, at, 3) == 3);
            zone_from_utc("America/Los_Angeles", at[2], o);
            snprintf(day, sizeof day, "%04d-%02d-%02d", o[0], o[1], o[2]);
            SAME(day, q->third); CHECK(o[3] == 10 && o[4] == 0 && v[0]->end - v[0]->start == 5400);
        }
        drop_all(v, n); done(&r); item_drop(it); buf_free(&b);
    }
    // A day out, one moved with words of its own, and one that is only called something else
    const u32 gone[3] = {minutes(2031, 2, 10), minutes(2031, 2, 17), minutes(2031, 2, 24)};
    Buf b = {0};
    recur(&b, 0x200B, 1, 1, 2, 0, 0x2022, 6, minutes(2031, 2, 3), minutes(2031, 3, 10), (u32[]){gone[1], gone[2], gone[0]}, 3, 2);
    n16(&b, 2);
    for (int i = 0; i < 2; i++) { const u32 d = i ? gone[2] + 600 : gone[1] + 1440 + 840; n32(&b, d); n32(&b, d + 60); n32(&b, gone[1 + i] + 600); n16(&b, i ? 0x01 : 0x11); n16(&b, 5); n16(&b, 4); buf_str(&b, "????"); if (!i) { n16(&b, 6); n16(&b, 5); buf_str(&b, "?????"); } }
    n32(&b, 0);
    for (int i = 0; i < 2; i++) { n32(&b, 4); n32(&b, 0); n32(&b, 0); for (int k = 0; k < 3; k++) n32(&b, 0); n16(&b, 4); buf_add(&b, i ? "\xD1\x10\xD0\x10\xD2\x10\xD8\x10" : "\xD0\x10\xD1\x10\xD2\x10\xD3\x10", 8); if (!i) { n16(&b, 5); buf_add(&b, "R\0o\0o\0m\0\x39\0", 10); } n32(&b, 0); }
    n32(&b, 0);
    I *it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), NULL);
    it->p.v[it->p.n - 1].data.p[0] = 1;
    bytes(it, 1, 0x8216, 0x102, b.p, b.n);
    for (int way = 0; way < 2; way++) {
        Read r = read_it(it, way, true);
        CalEvent **v;
        char method[16];
        int n = events(&r, &v, method);
        CHECK(n == 3);
        if (n == 3) {
            CHECK(v[0]->exdates.n == 1 && v[0]->exdates.v[0] == AT("2031-02-10T18:00:00Z"));
            CHECK(v[1]->recurrence == AT("2031-02-17T18:00:00Z") && v[1]->start == AT("2031-02-18T22:00:00Z") && v[1]->end - v[1]->start == 3600); SAME(v[1]->title, "აბგდ"); SAME(v[1]->place, "Room9");
            CHECK(v[2]->recurrence == AT("2031-02-24T18:00:00Z")); SAME(v[2]->title, "ბაგი"); SAME(v[2]->place, "Conference Room 123");
        }
        drop_all(v, n); done(&r);
    }
    item_drop(it); buf_free(&b);
    // In a calendar that no rule can name: no half of a meeting
    b = (Buf){0};
    recur(&b, 0x200C, 0x0A, 1, 15, 0, 0x2023, 0, minutes(2031, 2, 3), minutes(4500, 1, 1), NULL, 0, 0); n16(&b, 0); n32(&b, 0); n32(&b, 0);
    it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), NULL);
    it->p.v[it->p.n - 1].data.p[0] = 1;
    bytes(it, 1, 0x8216, 0x102, b.p, b.n);
    words(it, 1, 0x8232, "every month on day 15 of the lunar calendar");
    now = OUTLOOK_SOME; // so the file stays
    for (int way = 0; way < 2; way++) {
        Read r = read_it(it, way, true);
        const Buf *said = file_of(&r, "meeting.txt");
        CHECK(!file_of(&r, "invitation.ics") && said && memmem(said->p, said->n, "2008-02-13 14:00", 16) && memmem(said->p, said->n, "lunar", 5));
        done(&r);
    }
    now = OUTLOOK_ALL;
    item_drop(it); buf_free(&b);
}
static void test_answers(void) {
    static const struct { const char *kind; int status; const char *method; } KINDS[] = {{"IPM.Schedule.Meeting.Resp.Pos", 1, "REPLY"}, {"IPM.Schedule.Meeting.Resp.Neg", 2, "REPLY"}, {"IPM.Schedule.Meeting.Resp.Tent", 3, "REPLY"}, {"IPM.Microsoft Schedule.MtgRespP", 1, "REPLY"}, {"IPM.Schedule.Meeting.Resp.Tent", 3, "COUNTER"}};
    CalEvent **v;
    char method[16];
    for (int i = 0; i < COUNT(KINDS); i++) {
        I *it = status_meeting(KINDS[i].kind, GOID("00000000"), NULL);
        if (i == 4) { number(it, 1, 0x8257, 0x0B, 1); when(it, 1, 0x8250, "2008-02-14T22:00:00Z"); when(it, 1, 0x8251, "2008-02-14T23:00:00Z"); }
        Read r = read_it(it, false, true);
        int n = events(&r, &v, method);
        SAME(method, KINDS[i].method); CHECK(n == 1);
        if (n == 1) {
            CHECK(v[0]->guests.n == 2 && v[0]->start == AT(i == 4 ? "2008-02-14T22:00:00Z" : "2008-02-13T22:00:00Z"));
            if (v[0]->guests.n == 2) { SAME(v[0]->guests.v[0].email, "sito@contoso.com"); SAME(v[0]->guests.v[1].email, "eandersen@contoso.com"); CHECK(v[0]->guests.v[0].organizer && v[0]->guests.v[1].status == KINDS[i].status); }
        }
        drop_all(v, n); done(&r); item_drop(it);
    }
    // Whole days, with the zone and without; a uid that came from somewhere else
    static const struct { bool zone; const char *start, *end, *day; int days; } WHOLE[] = {{true, "2031-02-02T08:00:00Z", "2031-02-04T08:00:00Z", "2031-02-02T00:00:00Z", 2}, {false, "2031-02-01T20:00:00Z", "2031-02-02T20:00:00Z", "2031-02-02T00:00:00Z", 1}, {true, "2031-07-02T07:00:00Z", "2031-07-03T07:00:00Z", "2031-07-02T00:00:00Z", 1}};
    for (int i = 0; i < COUNT(WHOLE); i++) {
        I *it = item();
        words(it, 0, 0x001A, "IPM.Schedule.Meeting.Request"); words(it, 0, 0x0037, "Fair"); when(it, 1, 0x820D, WHOLE[i].start); when(it, 1, 0x820E, WHOLE[i].end); number(it, 1, 0x8215, 0x0B, 1);
        if (WHOLE[i].zone) hex(it, 1, 0x8233, PACIFIC);
        hex(it, 2, 0x23, "040000008200E00074C5B7101A82E008000000000000000000000000000000000000000015000000" "7643616C2D55696401000000" "6162634078" "00");
        Read r = read_it(it, i & 1, false);
        int n = events(&r, &v, method);
        CHECK(n == 1 && v[0]->all_day && v[0]->start == AT(WHOLE[i].day) && v[0]->end - v[0]->start == WHOLE[i].days * 86400);
        if (n == 1) SAME(v[0]->uid, "abc@x");
        drop_all(v, n); done(&r); item_drop(it);
    }
}

// ── Letters ─────────────────────────────────────────────────────
static const char PAGE[] = "{\\rtf1\\ansi\\ansicpg1251\\fromhtml1 \\deff0\r\n{\\fonttbl {\\f0\\fmodern Courier New;}{\\f1\\fswiss\\fcharset204 Arial;}{\\f2\\fswiss\\fcharset0 Arial;}}\r\n{\\colortbl\\red0\\green0\\blue0;}\r\n{\\*\\htmltag64}\r\n\\uc1\\pard\\plain\\deftab360 \\f0\\fs24\r\n"
    "{\\*\\htmltag19 <html>}{\\*\\htmltag96 <p class=\"a\\'e0\">}{\\htmlrtf \\f1 \\htmlrtf0 \\'cf\\'f0\\'e8{\\*\\htmltag84 <b>}{\\htmlrtf \\b \\htmlrtf0 bold{\\*\\htmltag92 </b>}} \\htmlrtf\\par\\htmlrtf0}"
    "{\\f2 caf\\'e9 {\\*\\htmltag84 &nbsp;}\\htmlrtf \\'a0\\htmlrtf0 \\u4304?\\u-10179?\\u-8704? \\{x\\} \\ldblquote q\\rdblquote}{\\*\\mhtmltag64 <no>}{\\*\\generator Word;}{\\*\\htmltag58 </html>}}";
static void test_words(void) {
    static const u8 packed[] = {0x2d, 0, 0, 0, 0x2b, 0, 0, 0, 0x4c, 0x5a, 0x46, 0x75, 0xf1, 0xc5, 0xc7, 0xa7, 0x03, 0x00, 0x0a, 0x00, 0x72, 0x63, 0x70, 0x67, 0x31, 0x32, 0x35, 0x42, 0x32, 0x0a, 0xf3, 0x20, 0x68, 0x65, 0x6c, 0x09, 0x00, 0x20, 0x62, 0x77, 0x05, 0xb0, 0x6c, 0x64, 0x7d, 0x0a, 0x80, 0x0f, 0xa0};
    Buf b = {0}, w = {0};
    bool lost = false;
    CHECK(rtf_unpack(packed, sizeof packed, &b, &lost)); buf_ch(&b, 0); SAME(b.p, "{\\rtf1\\ansi\\ansicpg1252\\pard hello world}\r\n");
    CHECK(!rtf_words(b.p, strlen(b.p), &w, &lost)); buf_ch(&w, 0); SAME(w.p, "hello world");
    b.n = w.n = 0;
    CHECK(rtf_words(PAGE, sizeof PAGE - 1, &w, &lost) && !lost); buf_ch(&w, 0); SAME(w.p, "<html><p class=\"aа\">При<b>bold</b> café &nbsp;ა😀 {x} “q”</html>");
    w.n = 0;
    static const char PLAIN[] = "{\\rtf1\\ansi\\ansicpg1252\\deff0{\\fonttbl{\\f0 Arial;}{\\f1\\fcharset204 Arial;}}{\\stylesheet{\\s0 Normal;}}{\\info{\\title secret}}{\\pict\\wmetafile8 0102}\\pard Hello,\\par\\par \\f1\\'cf\\'f0\\'e8\\f0 \\endash  \\'fcber\\tab x{\\*\\shppict{\\pict 00}}\\bin3 abc\\line end\\~.\\par}";
    CHECK(!rtf_words(PLAIN, sizeof PLAIN - 1, &w, &lost) && lost); // the pictures
    buf_ch(&w, 0); SAME(w.p, "Hello,\r\n\r\nПри– über\tx\r\nend\xC2\xA0.\r\n");
    lost = false; b.n = 0;
    CHECK(rtf_unpack(packed, sizeof packed - 6, &b, &lost) && lost); // cut off
    buf_free(&b); buf_free(&w);
}
static void test_letters(void) {
    for (int way = 0; way < 2; way++) {
        I *it = item(), *f, *who;
        Buf rtf = {0}, big = {0};
        n32(&rtf, (u32)sizeof PAGE + 11); n32(&rtf, (u32)sizeof PAGE - 1); n32(&rtf, 0x414C454D); n32(&rtf, 0); buf_str(&rtf, PAGE);
        for (int i = 0; i < 9000; i++) buf_ch(&big, (char)(i * 7));
        words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x0037, "Pläne, გეგმა"); bytes(it, 0, 0x1009, 0x102, rtf.p, rtf.n);
        words(it, 0, 0x0C1A, "Petra Wyss"); words(it, 0, 0x0C1E, "SMTP"); words(it, 0, 0x0C1F, "petra@contoso.example"); when(it, 0, 0x0039, "2031-02-03T04:05:06Z"); words(it, 0, 0x1035, "<abc@contoso.example>");
        for (int i = 0; i < 3; i++) { who = one(it, false); number(who, 0, 0x0C15, 3, i + 1); words(who, 0, 0x3001, i == 2 ? "Within" : i ? "Beka" : "Ana"); if (i < 2) words(who, 0, 0x39FE, i ? "beka@example.org" : "ana@example.org"); words(who, 0, 0x3002, "EX"); words(who, 0, 0x3003, "/o=Org/ou=First/cn=Recipients/cn=Within.Him"); }
        f = one(it, true); words(f, 0, 0x3707, "Plan für März.pdf"); words(f, 0, 0x370E, "application/pdf"); number(f, 0, 0x3705, 3, 1); bytes(f, 0, 0x3701, 0x102, big.p, big.n);
        f = one(it, true); bytes(f, 0, 0x3704, 0x1E, "\xCF\xEB\xE0\xED.TXT", 9); bytes(f, 0, 0x3701, 0x102, "text", 4);
        f = one(it, true); words(f, 0, 0x3707, "link.docx"); words(f, 0, 0x370D, "\\\\server\\share\\link.docx"); number(f, 0, 0x3705, 3, 2);
        f = one(it, true); words(f, 0, 0x3001, "Inner"); number(f, 0, 0x3705, 3, 5); f->inside = item();
        words(f->inside, 0, 0x001A, "IPM.Note"); words(f->inside, 0, 0x0037, "Inner one"); words(f->inside, 0, 0x1000, "Words within"); words(f->inside, 0, 0x0C1A, "Dato"); words(f->inside, 0, 0x5D01, "dato@example.org");
        f = one(f->inside, true); words(f, 0, 0x3707, "deep.bin"); bytes(f, 0, 0x3701, 0x102, big.p, 100);
        Read r = read_it(it, way, false);
        CHECK(r.e.html && strstr(r.e.html, "café") && strstr(r.e.html, "При<b>bold</b>")); CHECK(r.e.text && strstr(r.e.text, "bold"));
        const Buf *b = file_of(&r, "Plan für März.pdf");
        CHECK(b && b->n == big.n && !memcmp(b->p, big.p, big.n));
        CHECK(r.e.files.n == 4 && (b = file_of(&r, way ? "Ïëàí.TXT" : "План.TXT")) && b->n == 4); // only winmail.dat says which character set
        CHECK((b = file_of(&r, "link.docx.txt")) && !strncmp(b->p, "\\\\server\\share\\link.docx", 24));
        CHECK((b = file_of(&r, "Inner one.eml")) && strstr(b->p, "Words within") && strstr(b->p, "From: Dato <dato@example.org>") && strstr(b->p, "deep.bin"));
        if (way) {
            SAME(r.e.subject, "Pläne, გეგმა"); SAME(r.e.message_id, "abc@contoso.example"); CHECK(r.e.sent == AT("2031-02-03T04:05:06Z"));
            CHECK(r.e.from.n == 1 && r.e.to.n == 1 && r.e.cc.n == 1 && r.e.bcc.n == 1);
            if (r.e.from.n) { SAME(r.e.from.v[0].name, "Petra Wyss"); SAME(r.e.from.v[0].email, "petra@contoso.example"); }
            if (r.e.bcc.n) SAME(r.e.bcc.v[0].email, "within.him@exchange.invalid");
        }
        done(&r); item_drop(it); buf_free(&rtf); buf_free(&big);
    }
    // As it came over the wire; signed; a person
    I *it = item();
    words(it, 0, 0x0037, "Other"); words(it, 0, 0x1000, "Text"); words(it, 0, 0x007D, "Received: from a\r\n by b\r\nFrom: Ana <ana@example.org>\r\nContent-Type: multipart/x;\r\n boundary=1\r\nMIME-Version: 1.0\r\nSubject: On the wire\r\nMessage-ID: <1@w>\r\n");
    Read r = read_it(it, true, false);
    SAME(r.e.subject, "On the wire"); SAME(r.e.message_id, "1@w"); CHECK(r.e.text && strstr(r.e.text, "Text") && !strstr(r.e.headers, "boundary")); done(&r); item_drop(it);
    it = item();
    words(it, 0, 0x001A, "IPM.Note.SMIME.MultipartSigned"); words(it, 0, 0x0037, "Signed"); I *f = one(it, true); words(f, 0, 0x3707, "smime.p7m");
    static const char SIGNED[] = "Content-Type: multipart/signed; protocol=\"application/pkcs7-signature\"; boundary=s\r\n\r\n--s\r\nContent-Type: text/plain\r\n\r\nSealed words\r\n--s\r\nContent-Type: application/pkcs7-signature\r\n\r\nx\r\n--s--\r\n";
    bytes(f, 0, 0x3701, 0x102, SIGNED, sizeof SIGNED - 1);
    r = read_it(it, true, false); SAME(r.e.subject, "Signed"); CHECK(r.e.flags & F_SIGNED && r.e.text && strstr(r.e.text, "Sealed words")); done(&r); item_drop(it);
    it = item();
    words(it, 0, 0x001A, "IPM.Contact"); words(it, 0, 0x3001, "Nino Beridze"); words(it, 0, 0x3A11, "Beridze"); words(it, 0, 0x3A06, "Nino"); words(it, 3, 0x8083, "nino@example.ge"); words(it, 0, 0x3A1C, "+995 599 1"); words(it, 0, 0x3A16, "Post, Ltd"); when(it, 0, 0x3A42, "1990-05-23T20:00:00Z");
    r = read_it(it, true, false);
    const Buf *card = file_of(&r, "contact.vcf");
    Contact **c = NULL;
    CHECK(card && vcard_parse(card->p, card->n, &c) == 1);
    if (c) { SAME(c[0]->name, "Nino Beridze"); SAME(c[0]->company, "Post, Ltd"); CHECK(c[0]->birthday == 19900524 && c[0]->emails.n == 1 && c[0]->phones.n == 1); vcard_contact_free(c[0]); free(c); }
    done(&r); item_drop(it);
    it = item(); words(it, 0, 0x001A, "IPM.Note"); bytes(it, 0, 0x1000, 0x1F, "x\0\0\0y\0\0\0", 8); bytes(it, 0, 0x1013, 0x102, "<p>a\0b</p>", 10); // what stands behind a zero is not lost
    r = read_it(it, true, false); CHECK(r.e.text && strstr(r.e.text, "xy") && r.e.html && strstr(r.e.html, "<p>ab</p>")); done(&r); item_drop(it);
    // Nothing but the same words once more: nothing is added
    it = item(); words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "The same words");
    beside = "The same words  \r\n\r\n";
    r = read_it(it, false, true); CHECK(!r.e.html && !strstr(r.e.text, "same") && !r.e.files.n); done(&r);
    // Other words come along as a file: beside each other only one of two would be shown
    beside = "Please see the attachment.";
    r = read_it(it, false, true);
    const Buf *other = file_of(&r, "message.txt");
    CHECK(!r.e.html && r.e.files.n == 1 && other && memmem(other->p, other->n, "The same words", 14)); done(&r); item_drop(it);
    static const char *const PAY[] = {"Pay $100", "The same  words", "the same words", "The\r\nsame words", "The same words, and more"}; // not one sign may be lost
    for (int i = 0; i < COUNT(PAY); i++) {
        beside = PAY[i];
        it = item(); words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, i ? "The same words" : "Pay $1.00");
        r = read_it(it, false, true); CHECK(r.e.files.n == 1 && file_of(&r, "message.txt")); done(&r); item_drop(it);
    }
    beside = NULL;
}

// ── Hostile ones ────────────────────────────────────────────────
static u32 dice = 1;
static u32 roll(u32 n) { dice = dice * 1103515245 + 12345; return (dice >> 8) % n; }
static OutlookRead hurt(const Buf *file, size_t n) { // exactly as long as it is, so that one byte too far is seen
    Buf b = {.p = xmalloc(n), .n = n}, out = {0};
    memcpy(b.p, file->p, n);
    open_it(&b, false, &out);
    if (out.n) { Read r = {.m = mime_parse(out.p, out.n)}; mime_to_email(r.m, &r.e); done(&r); }
    buf_free(&b); buf_free(&out);
    return whole;
}
// Whoever is told that all of it was read throws the file away
static void test_all(void) {
    static const struct { const char *kind; u32 id; } KINDS[] = {{"IPM.Note", 0x0037}, {"IPM.Microsoft Mail.Note", 0x0037}, {"IPM.Task", 0x0037}, {"IPM.Schedule.Meeting.Request", 0x0037}, {"IPM.Contact", 0x3A16}, {"IPM.Contact", 0x3A30}}; // a task, a meeting without a time, a person with an assistant
    for (int i = 0; i < COUNT(KINDS) * 2; i++) {
        I *it = item();
        words(it, 0, 0x001A, KINDS[i / 2].kind); words(it, 0, 0x1000, "Text"); words(it, 0, KINDS[i / 2].id, "Something");
        now = i / 2 < 2 || i / 2 == 4 ? OUTLOOK_ALL : OUTLOOK_SOME;
        Read r = read_it(it, i & 1, false); done(&r); item_drop(it);
    }
    for (int i = 0; i < 8; i++) { // a file of which there is only the name, an empty one, one that is no letter, and one that is there
        I *it = item(), *f = one(it, true);
        words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "Text"); words(f, 0, 0x3707, "a.b");
        if (i / 2) bytes(f, 0, 0x3701, i / 2 == 2 ? 0x1E : 0x102, "abcd", i / 2 == 1 ? 0 : 4);
        now = i / 2 == 3 ? OUTLOOK_ALL : OUTLOOK_SOME;
        Read r = read_it(it, i & 1, false); done(&r); item_drop(it);
    }
    for (int deep = 1; deep <= 12; deep++) for (int way = 0; way < 2; way++) { // letters in letters: the innermost is found, or it is said that there is more
        I *top = item(), *it = top;
        words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "Level");
        for (int i = 0; i < deep; i++) { I *f = one(it, true); it = f->inside = item(); words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "Level"); }
        I *f = one(it, true); words(f, 0, 0x3707, "secret.pgp"); bytes(f, 0, 0x3701, 0x102, "abcd", 4);
        now = deep <= OUTLOOK_DEEP ? OUTLOOK_ALL : OUTLOOK_SOME;
        Read r = read_it(top, way, false);
        const Mime *m = r.m;
        int found = 0, letters = 0;
        for (const Mime *next; m; m = next) { // the last part of each is the file
            next = m->child;
            while (next && next->next) next = next->next;
            letters += str_eq(m->type, "message/rfc822");
            found |= str_eq(m->name, "secret.pgp");
        }
        CHECK(letters == MIN(deep, OUTLOOK_DEEP) && found == (deep <= OUTLOOK_DEEP));
        done(&r); item_drop(top);
    }
    // It says that it repeats, and its rule is not here or is no rule: not one event, but its words, and the file stays
    for (int i = 0; i < 8; i++) {
        I *it = status_meeting("IPM.Schedule.Meeting.Request", GOID("00000000"), NULL);
        if (i / 2 != 3) it->p.v[it->p.n - 1].data.p[0] = 1; else number(it, 2, 0x05, 0x0B, 1);
        char short_[60] = {4, 0x30, 4, 0x30};
        if (i / 2 == 1) bytes(it, 1, 0x8216, 0x102, short_, sizeof short_);
        if (i / 2 == 2) bytes(it, 1, 0x8216, 0x102, "", 0);
        now = OUTLOOK_SOME;
        Read r = read_it(it, i & 1, true);
        CHECK(!file_of(&r, "invitation.ics") && file_of(&r, "meeting.txt")); done(&r); item_drop(it);
    }
    // A letter within it that it hides: only when it says nothing new it may go without a word
    static const char RTF_IN[] = "{\\rtf1\\ansi\\pard Only in here\\par}", RTF_SAME[] = "{\\rtf1\\ansi\\pard Text of the letter\\par}";
    for (int i = 0; i < 16; i++) {
        I *it = item(), *f = one(it, true), *in = f->inside = item();
        words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "Text of the letter");
        number(f, 0, 0x7FFE, 0x0B, 1); words(in, 0, 0x001A, i / 2 == 5 ? "IPM.OLE.CLASS.{00061055}" : "IPM.Note");
        const char *rtf = i / 2 == 1 ? RTF_IN : RTF_SAME;
        Buf b = {0};
        n32(&b, (u32)strlen(rtf) + 12); n32(&b, (u32)strlen(rtf)); n32(&b, 0x414C454D); n32(&b, 0); buf_str(&b, rtf);
        if (i / 2 == 0 || i / 2 == 5) bytes(in, 0, 0x1013, 0x102, "<p>-----BEGIN PGP MESSAGE-----</p>", 34);
        else if (i / 2 < 3) bytes(in, 0, 0x1009, 0x102, b.p, b.n);
        else if (i / 2 == 3) words(in, 0, 0x1000, "Text of the letter \r\n\r\n");
        if (i / 2 >= 6) { // the same plain words, and a page that says more than the one outside, or the same
            words(in, 0, 0x1000, "Text of the letter"); bytes(it, 0, 0x1013, 0x102, "<p>Text of the letter</p>", 25);
            bytes(in, 0, 0x1013, 0x102, i / 2 == 6 ? "<p>Text of the letter. Pay first.</p>" : "<p>Text of the letter</p>", i / 2 == 6 ? 37 : 25);
        }
        now = i / 2 == 2 || i / 2 == 3 || i / 2 == 4 || i / 2 == 7 ? OUTLOOK_ALL : OUTLOOK_SOME;
        Read r = read_it(it, i & 1, false); done(&r); item_drop(it); buf_free(&b);
    }
    // HTML, and RTF beside it that says something else
    for (int i = 0; i < 4; i++) {
        I *it = item();
        Buf b = {0};
        n32(&b, (u32)strlen(RTF_IN) + 12); n32(&b, (u32)strlen(RTF_IN)); n32(&b, 0x414C454D); n32(&b, 0); buf_str(&b, RTF_IN);
        words(it, 0, 0x001A, "IPM.Note"); bytes(it, 0, 0x1009, 0x102, b.p, b.n); bytes(it, 0, 0x1013, 0x102, i / 2 ? "<p>Only <b>in</b> here</p>" : "<p>Something else, far</p>", i / 2 ? 26 : 25);
        now = i / 2 ? OUTLOOK_ALL : OUTLOOK_SOME;
        Read r = read_it(it, i & 1, false); done(&r); item_drop(it); buf_free(&b);
    }
    now = OUTLOOK_ALL;
    // Cut off or damaged anywhere: only between two attributes of winmail.dat nobody can see that there were more
    I *it = item(), *f = one(it, true);
    words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x1000, "Text"); words(f, 0, 0x3707, "a.b"); bytes(f, 0, 0x3701, 0x102, "abcdefgh", 8);
    for (int way = 0; way < 2; way++) {
        Buf file = {0};
        if (way) msg(it, &file); else tnef(it, &file);
        size_t between = 6, end = file.n;
        while (way && file.p[end - 1] == (char)0xFF) end--;
        for (size_t n = 0; n < end; n++) {
            if (!way && n > between) between += 11 + le32((u8 *)file.p + between + 5);
            const bool all = hurt(&file, n) == OUTLOOK_ALL;
            if (!all || (!way && n == between)) { checks++; continue; }
            bad++; printf("%s cut after %zu of %zu bytes calls itself whole\n", way ? ".msg" : "winmail.dat", n, file.n);
        }
        CHECK(hurt(&file, file.n) == OUTLOOK_ALL);
        if (!way) { buf_str(&file, "\r\n"); CHECK(hurt(&file, file.n) == OUTLOOK_ALL); file.p[60] ^= 1; CHECK(hurt(&file, file.n) != OUTLOOK_ALL); }
        buf_free(&file);
    }
    // Into a letter that is imported the .msg itself goes along, when there is more in it
    words(it, 0, 0x001A, "IPM.Note");
    bytes(f, 0, 0x3702, 0x102, "", 0);
    for (int i = 0; i < 2; i++) {
        Buf file = {0}, out = {0};
        if (i) one(it, true);
        msg(it, &file);
        CHECK(outlook_foreign(file.p, file.n, NULL, "", &out) == (i ? OUTLOOK_SOME : OUTLOOK_ALL));
        Read r = {.m = mime_parse(out.p ? out.p : "", out.n)};
        mime_to_email(r.m, &r.e);
        const Buf *b = file_of(&r, "letter.msg");
        CHECK(r.e.files.n == 1 + i && !b == !i && (!b || (b->n == file.n && !memcmp(b->p, file.p, file.n))));
        done(&r); buf_free(&file); buf_free(&out);
    }
    item_drop(it);
}
static void test_box(void) { // the same in the real box, which may do nothing but reckon
    I *it = item(), *f;
    words(it, 0, 0x001A, "IPM.Note"); words(it, 0, 0x0037, "Из коробки"); words(it, 0, 0x1000, "Words"); bytes(it, 0, 0x1013, 0x102, "<p>\xCF\xF0\xE8</p>", 10); number(it, 0, 0x3FDE, 3, 1251); when(it, 0, 0x0039, "2031-02-03T04:05:06Z");
    f = one(it, true); words(f, 0, 0x3707, "a.bin"); bytes(f, 0, 0x3701, 0x102, "1234", 4); f = one(it, true); f->inside = item(); words(f->inside, 0, 0x1000, "Inner"); one(f->inside, true);
    for (int way = 0; way < 2; way++) {
        Buf file = {0}, out = {0};
        if (way) msg(it, &file); else tnef(it, &file);
        CHECK(outlook_foreign(file.p, file.n, way ? NULL : AROUND, NULL, &out) == OUTLOOK_SOME); // a file without anything within it
        Read r = {.m = mime_parse(out.p ? out.p : "", out.n)};
        mime_to_email(r.m, &r.e);
        CHECK(r.e.html && strstr(r.e.html, "При") && r.e.files.n == 2 && file_of(&r, "a.bin"));
        if (way) SAME(r.e.subject, "Из коробки");
        done(&r); buf_free(&file); buf_free(&out);
    }
    Buf out = {0};
    CHECK(!outlook_foreign("\x78\x9f\x3e\x22\1\0", 6, AROUND, "", &out) && !outlook_foreign("no such file", 12, NULL, NULL, &out));
    buf_free(&out); item_drop(it);
}
static void test_hostile(void) {
    I *it = status_meeting("IPM.Schedule.Meeting.Request", GOID("07D8051C"), "043004300B2001000000C0210000010000000000000008000000232000000A0000000000000001000000A08DC50C00000000003FC30CDF80E95A0630000009300000480300006603000000000000000000000000");
    Buf rtf = {0};
    n32(&rtf, 0); n32(&rtf, (u32)sizeof PAGE - 1); n32(&rtf, 0x414C454D); n32(&rtf, 0); buf_str(&rtf, PAGE);
    bytes(it, 0, 0x1009, 0x102, rtf.p, rtf.n);
    I *f = one(it, true); words(f, 0, 0x3707, "a.b"); bytes(f, 0, 0x3701, 0x102, rtf.p, 60);
    f = one(it, true); f->inside = item(); words(f->inside, 0, 0x1000, "x");
    for (int way = 0; way < 2; way++) {
        Buf file = {0};
        if (way) msg(it, &file); else tnef(it, &file);
        for (size_t n = 0; n < file.n; n += way ? 13 : 1) hurt(&file, n);
        for (int i = 0; i < 6000; i++) {
            Buf b = {0};
            buf_add(&b, file.p, file.n);
            for (u32 k = 1 + roll(4); k--;) { const size_t at = roll(3) ? roll((u32)b.n) : roll(1200); if (at + 4 > b.n) continue; switch (roll(4)) { case 0: b.p[at] = (char)roll(256); break; case 1: memset(b.p + at, 0xFF, 4); break; case 2: memset(b.p + at, 0, 4); break; default: memcpy(b.p + at, b.p + roll((u32)b.n - 4), 4); } }
            hurt(&b, b.n);
            buf_free(&b);
        }
        buf_free(&file);
    }
    item_drop(it); buf_free(&rtf);
    // Letters within letters without end, and a thousand files that all are the same large bytes
    Buf in = {0}, out = {0};
    for (int i = 0; i < 40; i++) {
        I *l = item();
        words(l, 0, 0x1000, "x"); one(l, true);
        Buf next = {0}, body = {0};
        static const u8 LETTER[16] = {7, 3, 2, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
        n32(&next, 0x223E9F78); n16(&next, 1);
        attribute(&next, 2, 0x00069002, "\1\0\0\0\0\0\0\0\0\0\0\0\0\0", 14);
        n32(&body, 1); n32(&body, 0x3701000D); n32(&body, 1); n32(&body, (u32)in.n + 16); buf_add(&body, LETTER, 16); buf_add(&body, in.p ? in.p : "", in.n); pad(&body);
        attribute(&next, 2, 0x00069005, body.p, body.n);
        Buf t = {0}; list(l, &t); attribute(&next, 1, 0x00069003, t.p, t.n); buf_free(&t);
        buf_free(&in); buf_free(&body); item_drop(l);
        in = next;
    }
    open_it(&in, false, &out); CHECK(out.n < 100 * in.n); buf_free(&in); buf_free(&out);
    it = item();
    Buf big = {0};
    for (int i = 0; i < 200000; i++) buf_ch(&big, (char)roll(256));
    for (int i = 0; i < 60; i++) { f = one(it, true); bytes(f, 0, 0x3701, 0x102, i ? "abcd" : big.p, i ? 4 : big.n); }
    Buf file = {0};
    msg(it, &file);
    for (size_t e = 512; e + 128 <= file.n; e += 128) if (file.p[e + 66] == 2 && !memcmp(file.p + e, "_\0_\0s\0u\0b", 9)) { memcpy(file.p + e + 116, "\0\0\0\0", 4); memcpy(file.p + e + 120, &(u32){200000}, 4); }
    open_it(&file, false, &out); CHECK(out.n < 8 * file.n + 100000); // what is copied out of it is limited by its size
    buf_free(&file); buf_free(&out); buf_free(&big); item_drop(it);
}
int main(void) {
    setenv("TZ", "Asia/Tbilisi", 1);
    test_words(); test_letters(); test_series(); test_rules(); test_answers(); test_all(); test_box(); test_hostile();
    printf("outlook: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
