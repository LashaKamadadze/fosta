// uses: base/base.c base/json.c base/loop.c mail/model.c mail/lists.c mail/search.c mail/act.c mail/draft.c pim/outlook*.c mail/draft_json.c mail/parts.c mail/plain.c mail/rules.c mail/calmodel.c mail/people.c mail/persons.c mail/demo.c mail/demoart.c mail/demoletters.c mail/demopages.c mail/jmap_map.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/sieve.c pim/vcard.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c crypto/base64.c crypto/hash.c html/*.c font/*.c draw/*.c sys/box.c sys/box_lock.c net/url.c pim/box_text.c sys/box_image.c app/contacts_data.c
// Ways that are quick with very many contacts, letters and events, held against the plain ones they came from: the answers have to be the same.
//   SEED=7 b/obj/tests/many
#define main model_main
#include "test_model.c" // for its engine of stubs
#undef main
#include "crypto/crypto.h"
int contact_matches(const Contact *c, const char *words); // app/contacts.h, which knows other things by the names of jmap.h
void phone_plain(const char *s, char *out, int n);
void contact_free(Contact *c);
// Birthdays, which are not asked here
int day_make(int y, int month, int d); int month_length(int y, int month); int today(void); void day_split(int d, int *y, int *month, int *dom); const char *month_name(int month); bool words_when(const char *s, i64 now, const char *zone, void *out);
int day_make(int y, int month, int d) { return y * 372 + month * 31 + d; }
int month_length(int y, int month) { (void)y; return 28 + month % 2; }
int today(void) { return 0; }
void day_split(int d, int *y, int *month, int *dom) { (void)d; *y = *month = *dom = 0; }
const char *month_name(int month) { (void)month; return ""; }
bool words_when(const char *s, i64 now, const char *zone, void *out) { (void)s; (void)now; (void)zone; (void)out; return false; }

static u64 luck = 88172645463325252u;
static u32 roll(u32 n) { luck ^= luck << 13; luck ^= luck >> 7; luck ^= luck << 17; return (u32)(luck >> 20) % n; }
#define PICK(list) list[roll(COUNT(list))]

static void alike(int line, const char *a, const char *b) { // the first line in which they differ
    checks++;
    a = a ? a : "", b = b ? b : "";
    if (!strcmp(a, b)) return;
    const char *x = a, *y = b;
    while (*x == *y) x++, y++;
    while (x > a && x[-1] != '\n') x--, y--;
    bad++;
    printf("%s:%d: at %zu:\n    %.*s\n    %.*s\n", __FILE__, line, (size_t)(x - a), (int)MIN(strcspn(x, "\n"), 500), x, (int)MIN(strcspn(y, "\n"), 500), y);
}
#define ALIKE(a, b) alike(__LINE__, a, b)

// ── People ──────────────────────────────────────────────────────
static const char *const GIVEN[] = {"Nino", "Ana", "ნინო", "Émile", "O'Neil", "Анна", "dato", "Zoë-Marie", "ქეთევან", "Q", "Jean  Luc", "Ł. Żak"},
    *const FAMILY[] = {"Beridze", "ბერიძე", "van Dyke", "Кац", "Smith-Jones", "yipiani", "ყიფიანი", "", "李", "Ünal"}, *const FIRM[] = {"Kiln & Co", "ქურა", "", "Post Office", "GmbH Süd"},
    *const TYPED[] = {"", "n", "ni", "nino", "ნ", "ნინ", "ber", "ბე", "nino ber", "ber nin", "e", "emile", "é", "o'n", "neil", "ан", "zoe", "p1", "p12@", "home.ex", "q", "kip", "yip", "ყი", "kiln", "ქუ", "kura", "post off", "sud", "su", "xx",
                          "599", "5991", "+995 599", "12-34", "li", "李", "zak", "l", "un", "-", "@", "a b c d", "smith", "jones-", "ANA", "Van", "met", "at noon"};
static void fill(Contact *c) {
    char s[200];
    snprintf(s, sizeof s, "%s %s", PICK(GIVEN), PICK(FAMILY)); if (roll(12)) set_str(&c->name, NULL), c->name = xstrdup(s);
    if (!roll(3)) free(c->nickname), c->nickname = xstrdup(PICK(GIVEN));
    if (!roll(2)) free(c->company), c->company = xstrdup(PICK(FIRM));
    if (!roll(4)) free(c->notes), c->notes = xstrdup("Met at NOON, ხუთშაბათს");
    for (u32 i = roll(4); i-- > 0;) { snprintf(s, sizeof s, "%c%u@%s", roll(2) ? 'p' : 'P', roll(300), roll(2) ? "home.example" : "Post.example"); vec_push(&c->emails, ((Field){xstrdup("work"), xstrdup(s)})); }
    for (u32 i = roll(3); i-- > 0;) { snprintf(s, sizeof s, roll(2) ? "+995 599 12-34-%02u" : "0599 1%u", roll(100)); vec_push(&c->phones, ((Field){xstrdup("cell"), xstrdup(s)})); }
    c->favorite = !roll(9);
}
static void clear(Contact *c) { for (int i = 0; i < c->emails.n; i++) free(c->emails.v[i].label), free(c->emails.v[i].value); for (int i = 0; i < c->phones.n; i++) free(c->phones.v[i].label), free(c->phones.v[i].value); c->emails.n = c->phones.n = 0; }

// The plain ways, as they were
static int begins(const char *text, const char *prefix) {
    char w[64];
    if (!text) return 0;
    const char *end = text + strlen(text);
    int best = 0;
    while (fold_word(&text, end, w)) if (!strncmp(w, prefix, strlen(prefix))) return 1; else if (!best && word_spelt(w, prefix, false)) best = 2;
    return best;
}
static int fits(const char *name, const char *email, const char *more, const char *typed) {
    if (email && str_istarts(email, typed)) return 1;
    char w[64];
    int k = 0, how = 1;
    for (const char *s = typed, *end = s + strlen(s); fold_word(&s, end, w); k++) {
        const int a = begins(name, w), b = begins(email, w), c = begins(more, w);
        if (!a && !b && !c) return 0;
        if (a != 1 && b != 1 && c != 1) how = 2;
    }
    return k > 0 || !*typed ? how : 0;
}
typedef struct { const char *name, *email; double score; int how; } Found;
static int found_cmp(const void *a, const void *b) {
    const Found *x = a, *y = b;
    if (x->how != y->how) return x->how - y->how;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    const int d = strcmp(x->name ? x->name : x->email, y->name ? y->name : y->email);
    return d ? d : strcmp(x->email, y->email);
}
static bool same_text(const char *a, const char *b, bool phones) { // as in_fields was
    char digits[40], number[64];
    if (str_ifind(a, b)) return true;
    phone_plain(b, digits, sizeof digits);
    if (!phones || strlen(digits) < 3 || strlen(digits) != strlen(b)) return false;
    phone_plain(a, number, sizeof number);
    return strstr(number, digits) != NULL;
}
static int matches(const Contact *c, const char *words) {
    char w[128];
    int how = 1;
    for (const char *p = words; *(p += strspn(p, " "));) {
        const size_t n = strcspn(p, " ");
        snprintf(w, sizeof w, "%.*s", (int)MIN(n, sizeof w - 1), p);
        p += n;
        bool is = str_ifind(c->name, w) || str_ifind(c->nickname, w) || str_ifind(c->company, w) || str_ifind(c->title, w) || str_ifind(c->notes, w);
        for (int i = 0; i < c->emails.n; i++) is |= same_text(c->emails.v[i].value, w, false);
        for (int i = 0; i < c->phones.n; i++) is |= same_text(c->phones.v[i].value, w, true);
        if (is) continue;
        if (!name_spelt(c->name, w) && !name_spelt(c->nickname, w) && !name_spelt(c->company, w)) return 0;
        how = 2;
    }
    return how;
}
static const char *shown(const Contact *c) { return c->name && *c->name ? c->name : c->company && *c->company ? c->company : c->emails.n ? c->emails.v[0].value : ""; }
static int order(const Contact *x, const Contact *y) {
    const char *a = shown(x), *b = shown(y), *ae = a + strlen(a), *be = b + strlen(b);
    while (a < ae && b < be) { const u32 p = cp_lower(utf8_next(&a, ae)), q = cp_lower(utf8_next(&b, be)); if (p != q) return p < q ? -1 : 1; }
    const int d = (a < ae) - (b < be);
    return d ? d : x->id - y->id;
}
enum { WRITTEN = 40 };
static struct { char name[60], email[60]; int times; } wrote[WRITTEN]; // to whom letters went, each another number of times
static double score(const char *email) { for (int i = 0; i < WRITTEN; i++) if (str_ieq(wrote[i].email, email)) return wrote[i].times; return 0; }
static void people_same(void) {
    int out = 0, lost = 0, most = 0, wrong = 0;
    for (int i = 1; i < contact_count(); i++) out += order(contact_at(i - 1), contact_at(i)) >= 0;
    CHECK(!out);
    for (int i = 0; i < contact_count(); i++) most = MAX(most, contact_at(i)->id);
    int there = 0;
    for (int i = 1; i <= most + 5; i++) there += contact_get(i) != NULL;
    CHECK(there == contact_count());
    for (int n = 0; n < 300; n++) { // the first one of all who have it
        char mail[60];
        snprintf(mail, sizeof mail, "p%d@home.EXAMPLE", n);
        const Contact *first = NULL;
        for (int i = 1; i <= most && !first; i++) for (int k = 0; contact_get(i) && k < contact_get(i)->emails.n; k++) if (str_ieq(contact_get(i)->emails.v[k].value, mail)) first = contact_get(i);
        lost += contact_by_email(mail) != first;
    }
    CHECK(!lost);
    for (int t = 0; t < COUNT(TYPED); t++) {
        Vec(Found) all = {0};
        for (int i = 1; i <= most; i++) {
            const Contact *c = contact_get(i);
            char more[256];
            for (int k = 0; c && !c->is_group && k < c->emails.n; k++) {
                snprintf(more, sizeof more, "%s %s", c->nickname ? c->nickname : "", c->company ? c->company : "");
                const int how = fits(c->name, c->emails.v[k].value, more, TYPED[t]);
                if (how) vec_push(&all, ((Found){c->name, c->emails.v[k].value, score(c->emails.v[k].value) + 0.3 + (c->favorite ? 0.5 : 0) - 0.01 * k, how}));
            }
        }
        for (int i = 0; i < WRITTEN; i++) {
            const int how = contact_by_email(wrote[i].email) ? 0 : fits(wrote[i].name, wrote[i].email, NULL, TYPED[t]);
            if (how) vec_push(&all, ((Found){wrote[i].name, wrote[i].email, wrote[i].times, how}));
        }
        if (all.n) qsort(all.v, (size_t)all.n, sizeof *all.v, found_cmp);
        Addr a[12];
        const int max = 1 + (int)roll(12), n = contact_complete(TYPED[t], a, max);
        bool good = n == MIN(all.n, max);
        for (int i = 0; good && i < n; i++) good = str_eq(a[i].name, all.v[i].name) && str_eq(a[i].email, all.v[i].email);
        if (!good && wrong++ < 5) printf("  \"%s\": %d of %d; %s %s, not %s %s\n", TYPED[t], n, all.n, n ? a[0].name : "", n ? a[0].email : "", all.n ? all.v[0].name : "", all.n ? all.v[0].email : "");
        vec_free(&all);
        for (int i = 0; i < contact_count(); i++) { // and in the list of contacts
            const int is = contact_matches(contact_at(i), TYPED[t]), was = matches(contact_at(i), TYPED[t]);
            if (is != was && wrong++ < 5) printf("  \"%s\" in \"%s\": %d, not %d\n", TYPED[t], shown(contact_at(i)), is, was);
        }
    }
    CHECK(!wrong);
}
static void people(void) {
    people_reset();
    for (int i = 0; i < WRITTEN; i++) {
        snprintf(wrote[i].name, sizeof wrote[i].name, "%s %s", PICK(GIVEN), PICK(FAMILY));
        str_line(wrote[i].name);
        snprintf(wrote[i].email, sizeof wrote[i].email, "p%d@home.example", i * 7);
        wrote[i].times = i + 1;
        Addrs a = {0};
        addr_push(&a, wrote[i].name, wrote[i].email);
        for (int k = 0; k <= i; k++) people_wrote(&a);
        addrs_free(&a);
    }
    for (int round = 0; round < 12; round++) {
        for (int i = 0; i < 60; i++) {
            const int n = contact_count();
            Contact *c = n > 20 && roll(3) ? contact_at((int)roll((u32)n)) : NULL;
            if (c && !roll(3)) { contact_delete(c->id); continue; }
            if (c && !roll(3)) { // as the engine does it: in place
                Contact *t = model_contact(c->account, c->jid);
                clear(t); fill(t); free(t->card); t->card = NULL;
                model_changed(CH_CONTACTS);
                continue;
            }
            Contact t = {.is_group = !c && !roll(12)};
            if (c) t.id = c->id, t.account = c->account, t.is_group = c->is_group;
            fill(&t);
            contact_save(&t);
            clear(&t); vec_free(&t.emails); vec_free(&t.phones); free(t.name); free(t.nickname); free(t.company); free(t.notes);
            if (!roll(10)) act_undo(NULL, 0);
            if (!roll(20)) act_redo(NULL, 0);
        }
        people_same();
    }
}
static void ops_text(Buf *out) { // all but what is thrown anew each time
    for (int i = 0; i < ops.n; i++) {
        const Op *o = ops.v[i];
        buf_fmt(out, "%d %d %s ", (int)o->type, o->n, o->kind ? o->kind : "");
        for (const char *p = o->json ? o->json : ""; *p; p++) {
            if (str_starts(p, "urn:uuid:")) { p += 9 + 35; continue; }
            buf_ch(out, *p);
        }
        buf_ch(out, '\n');
    }
}
static bool cards = true; // whether they have a card of their own is told as well
static void contacts_text(Buf *out) {
    for (int i = 0; i < contact_count(); i++) {
        const Contact *c = contact_at(i);
        char *json = contact_to_json(c, NULL);
        for (const char *p = json; *p; p++) { if (str_starts(p, "urn:uuid:")) { p += 9 + 35; continue; } buf_ch(out, *p); }
        buf_fmt(out, " %d %d %d %s\n", c->account, c->members.n, c->photo ? ((const Image *)c->photo)->w : 0, cards && c->card ? "card" : "");
        free(json);
    }
}
static void book(void) { // brought in with what was made beside the window, and without
    Buf b = {0}, png = {0}, said[2][4] = {0};
    Image *im = image_new(40, 40);
    for (int i = 0; i < 1600; i++) im->px[i] = 0xFF000000u | (u32)i * 977;
    im->opaque = true;
    png_encode(im->px, 40, 40, 40, &png);
    for (int i = 0; i < 400; i++) {
        buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:u%d\r\nFN:%s %s %d\r\n", i, PICK(GIVEN), PICK(FAMILY), i / 2);
        if (i % 3) buf_fmt(&b, "EMAIL;TYPE=WORK:b%u@book.example\r\n", roll(250));
        if (i % 4) buf_fmt(&b, "TEL;TYPE=CELL:+995 555 %06u\r\n", roll(1000000));
        if (i % 7 == 0) buf_str(&b, "BDAY:1990-05-24\r\nNOTE:met at \"noon\"\\, twice\r\nORG:Kiln\r\n");
        if (i % 50 == 0) { buf_str(&b, "PHOTO;ENCODING=b;TYPE=PNG:"); base64_encode(png.p, png.n, false, &b); buf_str(&b, "\r\n"); }
        buf_str(&b, "END:VCARD\r\n");
    }
    buf_str(&b, "BEGIN:VCARD\r\nVERSION:4.0\r\nKIND:group\r\nFN:All of them\r\nMEMBER:u1\r\nMEMBER:u2\r\nMEMBER:u5\r\nEND:VCARD\r\n");
    const int before = contact_count();
    Buf was = {0};
    contacts_text(&was);
    for (int way = 0; way < 2; way++) {
        ContactFile f;
        char err[256] = "";
        contacts_read_text(b.p, b.n, &f);
        CHECK(f.n == 401 && f.made && f.made[0].is && !f.made[400].is);
        for (int i = 0; way && i < f.n; i++) if (f.made[i].is) free(f.made[i].is->card), image_free(f.made[i].is->photo), contact_free(f.made[i].is), free(f.made[i].after->card), image_free(f.made[i].after->photo), contact_free(f.made[i].after), free(f.made[i].json), f.made[i].is = f.made[i].after = NULL, f.made[i].json = NULL;
        ops_clear();
        CHECK(contacts_import_read(&f, err));
        contacts_text(&said[way][0]); ops_text(&said[way][1]);
        people_same();
        ops_clear();
        act_undo(NULL, 0);
        CHECK(contact_count() == before);
        Buf now = {0};
        contacts_text(&now);
        CHECK(now.n == was.n);
        buf_free(&now);
        act_redo(NULL, 0);
        ops_clear();
        contacts_text(&said[way][2]);
        CHECK(contacts_import_text(b.p, b.n, err) && !ops.n); // everybody is here already
        contacts_text(&said[way][3]);
        while (contact_count() > before) act_undo(NULL, 0);
        ops_clear();
    }
    CHECK(said[0][0].n > 20000 && said[0][1].n > 20000);
    for (int k = 0; k < 4; k++) ALIKE(said[0][k].p, said[1][k].p);
    for (int k = 0; k < 8; k++) buf_free(&said[k / 4][k % 4]);
    buf_free(&was); buf_free(&b); buf_free(&png); image_free(im);
}
static void gone(void) { // many deleted in one go: the same as one after the other, and one order for each group
    Buf said[2] = {0};
    cards = false;
    int ids[40], n = 0, groups = 0;
    Contact g = {.name = "Some", .is_group = true}, h = {.name = "Others", .is_group = true};
    for (int i = 0; n < 40; i++) if (!contact_at(i)->is_group) { ids[n++] = contact_at(i)->id; vec_push(i % 2 ? &g.members : &h.members, contact_at(i)->id); }
    for (int i = contact_count(); i-- > contact_count() - 5;) if (!contact_at(i)->is_group) vec_push(&g.members, contact_at(i)->id);
    contact_save(&g); contact_save(&h);
    Buf was = {0}, back = {0};
    contacts_text(&was);
    for (int way = 0; way < 2; way++) {
        ops_clear();
        if (way) { act_group_begin(); for (int i = 0; i < 30; i++) contact_delete(ids[i]); act_group_end("x"); } else contacts_gone(ids, 30);
        for (int i = 0; !way && i < ops.n; i++) groups += ops.v[i]->type == OP_PUT;
        contacts_text(&said[way]);
        act_undo(NULL, 0);
    }
    contacts_text(&back);
    ALIKE(said[0].p, said[1].p);
    ALIKE(back.p, was.p);
    CHECK(said[0].n < was.n);
    CHECK(groups == 2);
    vec_free(&g.members); vec_free(&h.members);
    buf_free(&was); buf_free(&back); buf_free(&said[0]); buf_free(&said[1]);
}

static int said_; // by the last long deed: 1 it is done, 2 it was stopped
static void flip_told(bool back, bool stopped, const char *name) { (void)back; CHECK(name && *name); said_ = 1 + stopped; }
static void read_told(void *user, bool stopped) { (void)user; said_ = 1 + stopped; }
static Action *many_apart;
static void gone_told(Action *a, int n, bool stopped) { (void)n; many_apart = a; said_ = 1 + stopped; }
static int turns_least = 10; // or it was not in pieces
static int long_wait(float stop_at) { // as the window does: until it is over, and Stop is pressed where it has come so far
    float before = -1;
    int turns = 0;
    double most = 0;
    said_ = 0;
    for (double end = now_s() + 120; !said_ && now_s() < end; turns++) {
        float part = 0;
        bool stopping = false;
        if (act_long_goes(&part, NULL, &stopping)) {
            CHECK(part >= 0 && part <= 1.01f && (stopping || part >= before || before > .95f));
            before = part;
            if (!stopping && part >= stop_at) act_long_stop(), before = 2;
        }
        const double at = now_s();
        loop_step(0);
        most = MAX(most, now_s() - at);
    }
    CHECK(turns > turns_least);
    return said_;
}
static Buf now_;
#define IS(want) (now_.n = 0, contacts_text(&now_), ALIKE(now_.p, want.p), people_same())
static void one_by_one(const Buf *b, Buf *text, Buf *orders) { // the same in one go
    char err[256];
    ops_clear();
    CHECK(contacts_import_text(b->p, b->n, err));
    contacts_text(text); if (orders) ops_text(orders);
    ops_clear();
}
static void in_pieces(void) { // very many contacts brought in, changed, deleted, taken back and done again a little at a time: the same as in one go. Stopped, nothing of it stays
    Buf b[2] = {0}, png = {0}, none = {0}, all = {0}, orders = {0}, got = {0}, more = {0};
    char err[256] = "";
    Image *im = one_tone(0x123456);
    png_encode(im->px, im->w, im->h, im->w, &png);
    for (int v = 0; v < 2; v++) for (int i = 0; i < 2500; i++) { // the second file: what is new for each of them, and some who are twice in it
        buf_fmt(&b[v], "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:beside-%d\r\nFN:Beside %d\r\nEMAIL:side%d@many.example\r\n", i, v ? i / 2 * 2 : i, v ? i / 2 * 2 : i);
        if (v) buf_fmt(&b[v], "TEL;TYPE=CELL:+995 555 %06d\r\n", i);
        if (!v && i % 400 == 0) { buf_str(&b[v], "PHOTO;ENCODING=b;TYPE=PNG:"); base64_encode(png.p, png.n, false, &b[v]); buf_str(&b[v], "\r\n"); }
        buf_str(&b[v], "END:VCARD\r\n");
    }
    buf_str(&b[0], "BEGIN:VCARD\r\nVERSION:4.0\r\nKIND:group\r\nFN:Side\r\nMEMBER:beside-1\r\nMEMBER:beside-2\r\nMEMBER:beside-2400\r\nEND:VCARD\r\n");
    act_long_piece = .0004;
    cards = true;
    contacts_text(&none);
    one_by_one(&b[0], &all, &orders);
    act_undo(NULL, 0); IS(none); ops_clear();
    // Brought in
    ContactFile f;
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    const char *last = act_last();
    CHECK(long_wait(9) == 1 && act_last() == last); // it stands in the history only when all of it is there
    CHECK(contacts_import_read(&f, err) && act_last() != last && str_eq(act_last(), "Imported 2500 contacts"));
    ops_text(&got); ALIKE(got.p, orders.p); ops_clear();
    IS(all);
    // Stopped
    act_undo(NULL, 0); ops_clear();
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    last = act_last();
    CHECK(long_wait(.4f) == 2 && !contacts_import_read(&f, err) && strstr(err, "Stopped") && act_last() == last);
    int made_ = 0, gone_ = 0;
    for (int i = 0; i < ops.n; i++) made_ += ops.v[i]->type == OP_PUT, gone_ += ops.v[i]->type == OP_DEL;
    CHECK(made_ > 900 && made_ < 2500 && gone_ == made_); // and at the server neither
    ops_clear();
    IS(none);
    // Two files, and the second one is stopped: the first goes as well
    ContactFile g;
    contacts_read_text(b[0].p, b[0].n, &f); contacts_read_text(b[1].p, b[1].n, &g);
    said_ = 0;
    CHECK(contacts_import_files((ContactFile *[]){&f, &g}, (const char *[]){"first", "second"}, 2, read_told, NULL));
    bool second = false, back = false, all_told = true;
    for (float part = 0, was = 0; !said_;) { // the second one is at it when the part done falls back to the beginning
        loop_step(0);
        if (!act_long_goes(&part, NULL, &back)) continue;
        if (back) { all_told &= second; continue; }
        second |= part < was, was = part;
        if (second && part > .5f) act_long_stop();
    }
    CHECK(said_ == 2 && second && all_told); // while the first one goes back it is said that it stops
    contacts_read_free(&f); contacts_read_free(&g);
    ops_clear();
    IS(none);
    // One that nobody asks for any more
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    CHECK(long_wait(9) == 1);
    contacts_read_free(&f);
    ops_clear();
    IS(none);
    // Taken back and done again, to the end and not
    got.n = 0; one_by_one(&b[0], &got, NULL);
    CHECK(!act_flip_long(true, flip_told)); // brought in in one go, it goes back so
    act_undo(NULL, 0);
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    long_wait(9);
    contacts_import_read(&f, err);
    Contact t = {.name = "Meanwhile"};
    for (int round = 0; round < 2; round++) {
        last = act_last();
        CHECK(act_flip_long(true, flip_told) && act_flip_long(true, flip_told) && !act_undo(NULL, 0)); // nothing else is taken back meanwhile
        CHECK(long_wait(.5f) == 2 && act_last() == last);
        IS(all);
        CHECK(act_flip_long(true, flip_told) && long_wait(9) == 1 && act_last() != last);
        IS(none);
        CHECK(act_flip_long(false, flip_told) && long_wait(.5f) == 2);
        IS(none);
        ops_clear();
        CHECK(act_flip_long(false, flip_told) && long_wait(9) == 1 && act_last() == last);
        IS(all);
        got.n = 0; ops_text(&got);
        ALIKE(got.p, orders.p);
    }
    // Something else is done while it goes back: that stays, and there is nothing to be done again
    CHECK(act_flip_long(true, flip_told));
    loop_step(.01);
    const int id = contact_save(&t);
    CHECK(long_wait(9) == 1 && contact_get(id) && !act_redo(NULL, 0) && str_starts(act_last(), "Added Meanwhile"));
    act_undo(NULL, 0);
    IS(none);
    // And while it goes back and is stopped: it stands where it stood, under the newer one
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    long_wait(9);
    contacts_import_read(&f, err);
    CHECK(act_flip_long(true, flip_told));
    loop_step(.01);
    contact_save(&t);
    CHECK(long_wait(.5f) == 2 && str_starts(act_last(), "Added Meanwhile"));
    act_undo(NULL, 0);
    CHECK(str_eq(act_last(), "Imported 2500 contacts"));
    IS(all);
    ops_clear();
    // What is new for each of them
    got.n = 0; one_by_one(&b[1], &more, &got);
    act_undo(NULL, 0); IS(all); ops_clear();
    contacts_read_text(b[1].p, b[1].n, &f);
    contacts_import_long(&f, read_told, NULL);
    CHECK(long_wait(9) == 1 && contacts_import_read(&f, err) && str_eq(act_last(), "Updated 1250 contacts"));
    IS(more);
    CHECK(act_flip_long(true, flip_told) && long_wait(9) == 1);
    IS(all);
    // All of them deleted, and taken back
    Vec(int) ids = {0};
    for (int i = 0; i < contact_count(); i++) if (str_starts(contact_at(i)->name, "Beside ")) vec_push(&ids, contact_at(i)->id);
    Buf without = {0};
    contacts_gone(ids.v, ids.n); contacts_text(&without);
    act_undo(NULL, 0); IS(all); ops_clear();
    contacts_gone_long(ids.v, ids.n, gone_told);
    CHECK(long_wait(.5f) == 2 && !many_apart);
    IS(all);
    contacts_gone_long(ids.v, ids.n, gone_told);
    CHECK(long_wait(9) == 1 && many_apart);
    act_group_begin(); act_adopt(many_apart); act_group_end("All of them");
    IS(without);
    CHECK(act_flip_long(true, flip_told) && long_wait(9) == 1);
    IS(all);
    ops_clear();
    // The program ends in the middle: a deletion is done to the end, and of a file nothing is there
    act_undo(NULL, 0);
    IS(none);
    contacts_read_text(b[0].p, b[0].n, &f);
    contacts_import_long(&f, read_told, NULL);
    for (int i = 0; i < 3; i++) loop_step(.01);
    act_long_end();
    CHECK(said_ == 2 && !act_long_goes(NULL, NULL, NULL));
    contacts_read_free(&f);
    IS(none);
    act_long_piece = .008;
    vec_free(&ids);
    ops_clear();
    Buf *over[] = {&b[0], &b[1], &png, &none, &all, &orders, &got, &more, &without, &now_};
    for (int i = 0; i < COUNT(over); i++) buf_free(over[i]);
    image_free(im);
}

// ── Letters ─────────────────────────────────────────────────────
static void orders_of(int account, const char *jid, Buf *out) { // what the server is told about this one
    for (int i = 0; i < ops.n; i++) {
        const Op *o = ops.v[i];
        for (int k = 0; o->account == account && k < o->n; k++) {
            if (!str_eq(o->jids[k], jid)) continue;
            buf_fmt(out, "%d", (int)o->type);
            for (int x = 0; x < o->n_add; x++) buf_fmt(out, " +%s", o->add[x]);
            for (int x = 0; x < o->n_remove; x++) buf_fmt(out, " -%s", o->remove[x]);
            buf_ch(out, ';');
        }
    }
}
static void deed(int what, const int *v, int n) {
    switch (what) {
    case 0: act_archive(v, n); break;
    case 1: act_delete(v, n, 0); break;
    case 2: act_flag(v, n, F_SEEN, true); break;
    case 3: act_flag(v, n, F_SEEN, false); break;
    case 4: act_junk(v, n, true); break;
    case 5: act_label(v, n, label_at(0)->id, true); break;
    case 6: act_move(v, n, box_role(1, ROLE_INBOX)->id); break;
    }
}
static void letters(void) { // all of them at once: each is told as it is alone
    Vec(int) ids = {0};
    const Role roles[] = {ROLE_INBOX, ROLE_ARCHIVE, ROLE_JUNK, ROLE_TRASH};
    for (int i = 0; i < 300; i++) {
        char jid[30], thread[30];
        snprintf(jid, sizeof jid, "many-%d", i); snprintf(thread, sizeof thread, "manyt-%d", i);
        const int account = 1 + (int)roll(2);
        Email *e = model_email(account, jid, thread);
        vec_push(&e->from, ((Addr){xstrdup("Ana"), xstrdup("ana@many.example")}));
        vec_push(&e->boxes, box_role(account, PICK(roles))->id);
        if (!roll(4)) vec_push(&e->labels, label_at((int)roll(2))->id);
        e->flags = (roll(2) ? F_SEEN : 0) | (roll(5) ? 0 : F_STAR);
        e->date = clock_now() - i;
        model_email_ready(e, false);
        vec_push(&ids, e->id);
    }
    int other = 0;
    for (int what = 0; what < 7; what++) {
        Buf at_once[300] = {0};
        ops_clear();
        deed(what, ids.v, ids.n);
        for (int i = 0; i < ids.n; i++) orders_of(m.em[ids.v[i]]->account, m.em[ids.v[i]]->jid, &at_once[i]);
        int few = 0; // but one that goes into another account has an order of its own
        for (int i = 0; i < ops.n; i++) few += ops.v[i]->type != OP_BRING;
        CHECK(few && few < 40);
        act_undo(NULL, 0);
        for (int i = 0; i < ids.n; i++) {
            Buf alone = {0};
            ops_clear();
            const char *last = act_last();
            deed(what, &ids.v[i], 1);
            orders_of(m.em[ids.v[i]]->account, m.em[ids.v[i]]->jid, &alone);
            if (act_last() != last) act_undo(NULL, 0);
            if (!str_eq(alone.p, at_once[i].p) && other++ < 5) printf("  deed %d, letter %d: %s, not %s\n", what, i, at_once[i].p ? at_once[i].p : "", alone.p ? alone.p : "");
            buf_free(&alone); buf_free(&at_once[i]);
        }
    }
    CHECK(!other);
    // Somebody who was written about a lot is known now: his letters are no newsletters any more
    Email *paper = m.em[ids.v[0]];
    email_begin(paper, false); set_str(&paper->list_id, "<news.many.example>"); paper->flags |= F_BULK; email_end(paper, false);
    Contact ana = {.name = "Ana"};
    vec_push(&ana.emails, ((Field){xstrdup("work"), xstrdup("ANA@many.example")}));
    contact_save(&ana);
    clear(&ana); vec_free(&ana.emails);
    CHECK(!(paper->flags & F_BULK));
    vec_free(&ids);
    ops_clear();
}

// ── Events ──────────────────────────────────────────────────────
static void write_text(const char *path, const Buf *b) { FILE *f = fopen(path, "w"); if (f) fwrite(b->p, 1, b->n, f), fclose(f); }
static void event_line(Buf *b, int uid, int day, int day_of, const char *title, int sequence) { // day_of: it stands for that day of its series; -1: for itself
    buf_fmt(b, "BEGIN:VEVENT\r\nUID:many-%d@x\r\nDTSTAMP:202612%02dT000000Z\r\nSEQUENCE:%d\r\nDTSTART:203001%02dT100000Z\r\nDTEND:203001%02dT110000Z\r\nSUMMARY:%s %d\r\n", uid, 1 + sequence, sequence, day, day, title, uid);
    if (day_of >= 0) buf_fmt(b, "RECURRENCE-ID:203001%02dT100000Z\r\n", day_of); else if (uid % 3 == 0) buf_str(b, "RRULE:FREQ=DAILY;COUNT=9\r\n");
    buf_str(b, "END:VEVENT\r\n");
}
static void events_text(Buf *out) {
    for (int i = 1; i < 5000; i++) {
        const CalEvent *e = event_get(i);
        if (e && str_starts(e->uid, "many-")) buf_fmt(out, "%s %lld %lld %s %d\n", e->uid, (long long)e->start, (long long)e->recurrence, e->title, e->calendar);
    }
}
static void events(void) { // a file with series, days of them, some of them alone; the same again, and a later version
    char path[] = "/tmp/fosta-many-XXXXXX.ics", err[256] = "";
    const int fd = mkstemps(path, 4);
    if (fd >= 0) close(fd);
    Buf b[2] = {0}, said[6] = {0};
    for (int v = 0; v < 2; v++) {
        buf_str(&b[v], "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//x//EN\r\n");
        for (int i = 0; i < 300; i++) {
            if (i % 10 != 9) event_line(&b[v], i, 1 + i % 20, -1, v && i % 5 == 0 ? "Later" : "Kiln", v && i % 5 == 0 ? 2 : 0);
            if (i % 9 == 0) event_line(&b[v], i, 1 + i % 20 + 2, 1 + i % 20 + 1, "Moved", 0);
        }
        buf_str(&b[v], "END:VCALENDAR\r\n");
    }
    int fresh = 0, newer = 0, known = 0;
    ops_clear();
    write_text(path, &b[0]);
    CHECK(cal_import(path, cal_at(0)->id, err));
    cal_brought(&fresh, &newer, &known);
    CHECK(fresh == 270 + 34 && !newer && !known);
    events_text(&said[0]);
    act_undo(NULL, 0);
    events_text(&said[1]);
    CHECK(!said[1].n);
    act_redo(NULL, 0);
    events_text(&said[2]);
    ALIKE(said[2].p, said[0].p);
    ops_clear();
    fresh = newer = known = 0;
    CHECK(cal_import(path, cal_at(0)->id, err) && !ops.n);
    cal_brought(&fresh, &newer, &known);
    CHECK(!fresh && !newer && known == 270 + 34);
    write_text(path, &b[1]);
    fresh = newer = known = 0;
    CHECK(cal_import(path, cal_at(0)->id, err));
    cal_brought(&fresh, &newer, &known);
    CHECK(!fresh && newer == 60 && event_find_uid("many-5@x") && str_eq(event_get(event_find_uid("many-5@x"))->title, "Later 5"));
    events_text(&said[3]);
    CHECK(!str_eq(said[3].p, said[0].p));
    act_undo(NULL, 0);
    events_text(&said[4]);
    ALIKE(said[4].p, said[0].p);
    act_undo(NULL, 0);
    events_text(&said[5]);
    CHECK(!said[5].n && !event_find_uid("many-5@x"));
    unlink(path);
    for (int i = 0; i < 6; i++) buf_free(&said[i]);
    buf_free(&b[0]); buf_free(&b[1]);
    ops_clear();
}

// ── Texts ───────────────────────────────────────────────────────
static const char *find_plainly(const char *hay, const char *needle) { // str_ifind, as it was
    const char *hend = hay + strlen(hay), *nend = needle + strlen(needle), *n1 = needle;
    if (!*needle) return hay;
    const u32 first = cp_lower(utf8_next(&n1, nend));
    for (const char *h = hay; h < hend;) {
        const char *start = h, *b = n1;
        if (cp_lower(utf8_next(&h, hend)) != first) continue;
        for (const char *a = h; b < nend && a < hend && cp_lower(utf8_next(&a, hend)) == cp_lower(utf8_next(&(const char *){b}, nend));) utf8_next(&b, nend);
        if (b >= nend) return start;
    }
    return NULL;
}
static void texts(void) {
    static const char *const bits[] = {"a", "A", "b", "B", "[", "{", "@", "`", "é", "É", "ნ", "Ნ", "и", "И", "\xFF", "\xE1\x83", "\xC3", " ", "K", "ß", "1"};
    int other = 0;
    for (int i = 0; i < 200000; i++) {
        char hay[80] = "", needle[20] = "";
        for (u32 k = roll(12); k-- > 0;) strcat(hay, PICK(bits));
        for (u32 k = roll(4); k-- > 0;) strcat(needle, PICK(bits));
        other += str_ifind(hay, needle) != find_plainly(hay, needle);
    }
    CHECK(!other);
    Buf b = {0};
    for (int i = 0; i < 400; i++) { // however much room there is
        char want[600];
        b.n = 0;
        while ((int)b.n < i) buf_ch(&b, 'x');
        const int n = snprintf(want, sizeof want, "%d-%s-%.3f", i, "ნინო \"\\\n and more, longer than the room that is kept", i / 7.0);
        const size_t from = b.n;
        buf_fmt(&b, "%d-%s-%.3f", i, "ნინო \"\\\n and more, longer than the room that is kept", i / 7.0);
        CHECK(b.n == from + (size_t)n && !strcmp(b.p + from, want));
        JW w = {0};
        jw_str(&w, b.p);
        Arena a = {0};
        const Json *back = json_parse(&a, w.b.p, w.b.n);
        CHECK(back && str_eq(back->str, b.p));
        arena_free(&a); buf_free(&w.b);
    }
    buf_free(&b);
}
static void book_turn(bool back) { // as the window does it
    if (act_flip_long(back, flip_told)) { while (!said_) loop_step(0); said_ = 0; } else CHECK(back ? act_undo(NULL, 0) : act_redo(NULL, 0));
}
static void files_by_chance(void) { // several files at once with the same people in them, in any order, in pieces or not: what one adds to somebody of another is there, and after every Undo and Redo the book is what it was
    act_long_piece = .0004, turns_least = 0;
    for (int round = 0; round < 60; round++) {
        enum { MOST = 4, PEOPLE = 24 };
        const int files = 2 + (int)roll(MOST - 1), big = roll(3) ? (int)roll((u32)files) : -1; // big: one that goes in pieces, and with it all of them
        Buf b[MOST] = {0}, before = {0}, after = {0}, plain = {0};
        for (int f = 0; f < files; f++) {
            for (int k = 0, n = 3 + (int)roll(20); k < n + (f == big ? 1000 : 0); k++) {
                const int who = k < n ? (int)roll(PEOPLE) : 1000 + k;
                buf_fmt(&b[f], "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Chance %d %d\r\nEMAIL:c%d-%d@many.example\r\n", round, who, round, who);
                if (roll(2)) buf_fmt(&b[f], "TEL;TYPE=CELL:+995 5%d%d %04u\r\n", f, who % 10, roll(10000));
                if (!roll(3)) buf_fmt(&b[f], "NOTE:file %d says %u\r\n", f, roll(5));
                if (!roll(4)) buf_fmt(&b[f], "ORG:Press %u\r\n", roll(3));
                if (!roll(5)) buf_str(&b[f], "BDAY:1990-05-24\r\n");
                buf_str(&b[f], "END:VCARD\r\n");
            }
        }
        char err[256];
        if (roll(2)) CHECK(contacts_import_text(b[0].p, b[0].n / 3, err)); // some are here already
        contacts_text(&before);
        for (int f = 0; f < files; f++) contacts_import_text(b[f].p, b[f].n, err); // one after the other, each in one go
        contacts_text(&plain);
        for (int f = 0; f < files; f++) { now_.n = 0, contacts_text(&now_); if (!str_eq(now_.p, before.p)) act_undo(NULL, 0); }
        IS(before);
        ContactFile file[MOST], *all[MOST];
        const char *path[MOST] = {"a", "b", "c", "d"};
        for (int f = 0; f < files; f++) contacts_read_text(b[f].p, b[f].n, &file[f]), all[f] = &file[f];
        said_ = 0;
        const bool many = contacts_import_files(all, path, files, read_told, NULL);
        CHECK(many == (big >= 0));
        while (many && !said_) loop_step(0);
        said_ = 0;
        act_group_begin();
        for (int f = 0; f < files; f++) contacts_import_read(&file[f], err);
        act_group_end("Files");
        contacts_text(&after);
        ALIKE(after.p, plain.p);
        for (int turn = 0; turn < 4 + (int)roll(4); turn++) { book_turn(true); IS(before); book_turn(false); IS(after); }
        book_turn(true);
        IS(before);
        for (int f = 0; f < files; f++) buf_free(&b[f]);
        buf_free(&before), buf_free(&after), buf_free(&plain);
        ops_clear();
    }
    act_long_piece = .008, turns_least = 10;
}
static bool stands(const char *all, const char *part) { return !part || !*part || (all && strstr(all, part)); }
static void adds(void) { // somebody comes in who is here already: whatever is new in the file is there afterwards, and where nothing is new nothing is sent
    static const char *const NOTE[] = {"", "tea", "tea at noon", "kiln"}, *const ORG[] = {"", "Kiln", "Press"}, *const TITLE[] = {"", "Printer"}, *const NICK[] = {"", "Nini"};
    int lost = 0, sent = 0, none = 0;
    for (int i = 0; i < 1500; i++) {
        char mail[60], phone[2][30], err[256];
        snprintf(mail, sizeof mail, "adds%d@many.example", i);
        for (int k = 0; k < 2; k++) snprintf(phone[k], sizeof phone[k], "+995 555 1%04d%d", i, roll(2));
        const char *note[2] = {PICK(NOTE), PICK(NOTE)}, *org[2] = {PICK(ORG), PICK(ORG)}, *title[2] = {PICK(TITLE), PICK(TITLE)}, *nick[2] = {PICK(NICK), PICK(NICK)};
        const bool day[2] = {roll(2), roll(2)}, tel[2] = {roll(2), roll(2)};
        for (int k = 0; k < 2; k++) {
            Buf b = {0};
            buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Adds %d\r\nEMAIL;TYPE=WORK:%s\r\n", i, mail);
            if (*note[k]) buf_fmt(&b, "NOTE:%s\r\n", note[k]);
            if (*org[k]) buf_fmt(&b, "ORG:%s\r\n", org[k]);
            if (*title[k]) buf_fmt(&b, "TITLE:%s\r\n", title[k]);
            if (*nick[k]) buf_fmt(&b, "NICKNAME:%s\r\n", nick[k]);
            if (day[k]) buf_str(&b, "BDAY:1990-05-24\r\n");
            if (tel[k]) buf_fmt(&b, "TEL;TYPE=CELL:%s\r\n", phone[k]);
            buf_str(&b, "END:VCARD\r\n");
            ops_clear();
            CHECK(contacts_import_text(b.p, b.n, err));
            buf_free(&b);
        }
        const Contact *c = contact_by_email(mail);
        const bool more = !(stands(note[0], note[1]) && (!*org[1] || str_eq(org[0], org[1]) || *org[0]) && (!*title[1] || *title[0]) && (!*nick[1] || *nick[0]) && (!day[1] || day[0]) &&
                            (!tel[1] || (tel[0] && str_eq(phone[0], phone[1]))));
        sent += more && !ops.n, none += !more && ops.n && str_eq(org[0], org[1]);
        bool there = c && stands(c->notes, note[1]) && (!*org[1] || (c->company && *c->company)) && (!*title[1] || c->title) && (!*nick[1] || c->nickname) && (!day[1] || c->birthday);
        bool number = !tel[1];
        for (int k = 0; c && k < c->phones.n; k++) number |= str_eq(c->phones.v[k].value, phone[1]);
        lost += !there || !number;
    }
    CHECK(!lost);
    CHECK(!sent);
    CHECK(!none);
    if (lost + sent + none) printf("  lost %d, news not sent %d, sent without news %d\n", lost, sent, none);
    ops_clear();
}
static void photos_long(void) { // of people with a photo few are many; and no photo is made into a file twice
    enum { N = 30 };
    int ids[N], files = 0;
    act_long_piece = 0, turns_least = 1;
    for (int i = 0; i < N; i++) {
        char name[30];
        snprintf(name, sizeof name, "With photo %d", i);
        Image *im = image_new(64, 64);
        for (int k = 0; k < 64 * 64; k++) im->px[k] = 0xFF000000u | (u32)(k * (i + 3));
        im->opaque = true;
        ids[i] = contact_save(&(Contact){.name = name, .photo = im});
        image_free(im);
    }
    Buf was = {0};
    contacts_text(&was);
    CHECK(!contacts_many(N, 0) && contacts_many(N, N));
    contacts_gone_long(ids, N, gone_told);
    CHECK(long_wait(9) == 1 && many_apart);
    act_group_begin(); act_adopt(many_apart); act_group_end("Photos");
    const u8 *file[N];
    for (int round = 0; round < 3; round++) {
        CHECK(act_flip_long(true, flip_told) && long_wait(9) == 1);
        IS(was);
        for (int i = 0; i < N; i++) {
            const Image *im = contact_get(ids[i])->photo;
            CHECK(im && im->file);
            if (round) files += im->file != file[i];
            file[i] = im->file;
        }
        CHECK(!act_flip_long(false, flip_told) && act_redo(NULL, 0)); // to delete them no photo has to go to the server
    }
    CHECK(!files);
    act_long_piece = .008, turns_least = 10;
    act_undo(NULL, 0);
    buf_free(&was);
    ops_clear();
}
static char *with_media(const char *kind, const char *jid) { // the card of everybody, with a photo whose name is another one each time
    static int n;
    if (!str_eq(kind, "ContactCard") || *jid == '#') return NULL;
    Buf b = {0};
    buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u-%s\",\"name\":{\"full\":\"Photo %s\"},\"media\":{\"p\":{\"kind\":\"photo\",\"blobId\":\"b%d\"}}}", jid, jid, ++n);
    return b.p;
}
static void other_photo(void) { // merged, taken back, and another computer has put another photo into the card that came back: done again, that card is not deleted
    for (int other = 0; other < 2; other++) {
        char jid[2][20];
        int ids[2];
        ops_clear();
        object_there = with_media;
        for (int i = 0; i < 2; i++) {
            snprintf(jid[i], sizeof jid[i], "ph%d%d", other, i);
            Contact *c = model_contact(1, jid[i]);
            set_str(&c->name, jid[i]);
            c->photo = one_tone(i ? 0x204060 : 0x806040), c->photo_there = true;
            ids[i] = c->id;
        }
        model_changed(CH_CONTACTS);
        Contact *both = kind_contact.copy(contact_get(ids[0]));
        contact_merge(both, &ids[1], 1);
        CHECK(!contact_get(ids[1]) && act_undo(NULL, 0) && contact_get(ids[1]));
        contact_made(contact_get(ids[1])->jid, "phnew");
        if (other) { Contact *c = model_contact(1, "phnew"); image_free(c->photo), c->photo = one_tone(0xF0F010); model_changed(CH_CONTACTS); }
        ops_clear();
        CHECK(act_redo(NULL, 0));
        int dels = 0;
        for (int i = 0; i < ops.n; i++) if (ops.v[i]->type == OP_DEL) {
            Arena a = {0};
            char *now = with_media("ContactCard", jid[1]);
            CHECK(ops.v[i]->json && jmap_card_news(json_parse(&a, ops.v[i]->json, strlen(ops.v[i]->json)), json_parse(&a, now, strlen(now))) == other);
            free(now), arena_free(&a), dels++;
        }
        CHECK(dels == 1);
        kind_contact.free(both);
        act_undo(NULL, 0);
    }
    object_there = NULL;
    ops_clear();
}
static void too_many(void) { // of one file 200,000 are read: one that has more is not brought in without its rest
    Buf b = {0};
    for (int i = 0; i < 200001; i++) buf_fmt(&b, "BEGIN:VCARD\r\nFN:N%d\r\nEND:VCARD\r\n", i);
    ContactFile f;
    contacts_read_text(b.p, b.n, &f);
    CHECK(f.n == -1 && strstr(f.err, "more than 200000 contacts") && !f.v);
    contacts_read_free(&f);
    contacts_read_text(b.p, (size_t)(strstr(b.p, "BEGIN:VCARD\r\nFN:N200000\r") - b.p), &f);
    CHECK(f.n == 200000 && !*f.err);
    contacts_read_free(&f);
    Buf bom = {0}, wide = {0}, days = {0}; // with a mark before the first line, and as Windows writes its text
    buf_str(&bom, "\xEF\xBB\xBF"); buf_add(&bom, b.p, b.n);
    buf_add(&wide, "\xFF\xFE", 2);
    for (size_t i = 0; i < b.n; i++) buf_ch(&wide, b.p[i]), buf_ch(&wide, 0);
    for (int i = 0; i < 2; i++) { contacts_read_text(i ? wide.p : bom.p, i ? wide.n : bom.n, &f); CHECK(f.n == -1 && strstr(f.err, "more than 200000 contacts")); contacts_read_free(&f); }
    for (int i = 0; i < 2; i++) {
        days.n = 0;
        if (i) buf_str(&days, "\xEF\xBB\xBF");
        buf_str(&days, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n");
        for (int k = 0; k < 100001 - i; k++) buf_fmt(&days, "begin:vevent\r\nUID:much-%d\r\nDTSTART:20270105T100000Z\r\nEND:VEVENT\r\n", k);
        buf_str(&days, "END:VCALENDAR\r\n");
        char path[] = "/tmp/fosta-many-XXXXXX.ics", err[256] = "";
        const int fd = mkstemps(path, 4);
        if (fd >= 0) close(fd);
        write_text(path, &days);
        ops_clear();
        CHECK(cal_import(path, cal_at(0)->id, err) == i && (i || strstr(err, "more than 100000 events")));
        if (i) act_undo(NULL, 0);
        unlink(path);
    }
    buf_free(&b), buf_free(&bom), buf_free(&wide), buf_free(&days);
    ops_clear();
}
static int out_said; static bool out_ok;
static void out_told(bool ok, const char *err, void *user) { (void)err; CHECK(user == &out_said); out_said++, out_ok = ok; }
static void book_out(void) { // written beside the window: the same as in one go, told once, one at a time; and the end of the program waits for it
    char path[3][300], err[256] = "";
    for (int i = 0; i < 3; i++) snprintf(path[i], sizeof path[i], "%s/out%d.vcf", getenv("HOME"), i);
    CHECK(contacts_export(path[0], err));
    out_said = 0;
    CHECK(contacts_export_then(path[1], out_told, &out_said) && exports_busy() && !contacts_export_then(path[2], out_told, &out_said));
    Contact t = {.name = "Not in the file any more"};
    const int id = contact_save(&t); // while it goes on: it is written as it was
    for (int i = 0; i < 4000 && !out_said; i++) loop_step(.005);
    CHECK(out_said == 1 && out_ok && !exports_busy());
    contact_delete(id);
    Buf a = {0}, b = {0};
    CHECK(read_file(path[0], &a) && read_file(path[1], &b) && a.n > 1000);
    ALIKE(a.p, b.p);
    out_said = 0;
    CHECK(contacts_export_then(path[2], out_told, &out_said));
    CHECK(loop_asides_end(20)); // the end of the program waits for it, and no longer than it says
    Buf c = {0};
    CHECK(read_file(path[2], &c) && c.n == a.n);
    for (int i = 0; i < 4000 && !out_said; i++) loop_step(.005);
    CHECK(out_said == 1 && !exports_busy());
    buf_free(&a), buf_free(&b), buf_free(&c);
    ops_clear();
}
// The program is killed while a file comes in, of new people, of people who were here and get a number from it, and of groups, new ones and one that was here. The next start says of how many of
// them everything is here, and who of them is new and can be taken away again
static char *by_his_uid(const char *kind, const char *uid) {
    if (!str_eq(kind, "uid")) return NULL;
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->card && strstr(contact_at(i)->card, uid)) return xstrdup(contact_at(i)->jid);
    return NULL;
}
static void one_uid_two(void) { // two cards with one uid, as some programs write them: who is deleted comes back with all that stands in his card, and the other one is not taken for him
    char err[256];
    static const char TWO[] = "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Twin One\r\nTEL:+995 555 010101\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:3.0\r\nFN:Twin Two\r\nTEL:+995 555 020202\r\nEND:VCARD\r\n";
    CHECK(contacts_import_text(TWO, sizeof TWO - 1, err));
    Contact *two[2] = {0};
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->name && str_starts(contact_at(i)->name, "Twin ")) two[str_ends(contact_at(i)->name, "Two")] = contact_at(i);
    CHECK(two[0] && two[1]);
    if (!two[0] || !two[1]) return;
    for (int k = 0; k < 2; k++) { free(two[k]->card); two[k]->card = xstrdup(k ? "{\"uid\":\"twin-uid\",\"name\":{\"full\":\"Twin Two\"},\"phones\":{\"p\":{\"number\":\"+995 555 020202\"}}}" : "{\"uid\":\"twin-uid\",\"name\":{\"full\":\"Twin One\"},\"phones\":{\"p\":{\"number\":\"+995 555 010101\"}}}"); }
    object_there = by_his_uid;
    for (int k = 0; k < 2; k++) for (int turn = 0; turn < 2; turn++) {
        const char *name = k ? "Twin Two" : "Twin One";
        int id = 0, n = 0;
        for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, name)) id = contact_at(i)->id;
        contact_delete(id);
        CHECK(!contact_get(id) && act_undo(NULL, 0));
        for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, name)) {
            const Contact *c = contact_at(i);
            n++;
            CHECK(c->phones.n == 1 && str_eq(c->phones.v[0].value, k ? "+995 555 020202" : "+995 555 010101"));
        }
        CHECK(n == 1 || (printf("    %s: %d times\n", name, n), false));
    }
    // One of them is deleted, and meanwhile another computer makes somebody else under his uid: he comes back all the same, and the new one stays
    int id = 0, n[3] = {0};
    for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, "Twin One")) id = contact_at(i)->id;
    contact_delete(id);
    Contact *other = model_contact(1, "made-there");
    set_str(&other->name, "Twin Three");
    free(other->card), other->card = xstrdup("{\"uid\":\"twin-uid\",\"name\":{\"full\":\"Twin Three\"}}");
    CHECK(act_undo(NULL, 0));
    for (int i = 0; i < contact_count(); i++) { const char *name = contact_at(i)->name; n[0] += str_eq(name, "Twin One"), n[1] += str_eq(name, "Twin Two"), n[2] += str_eq(name, "Twin Three"); }
    CHECK((n[0] == 1 && n[1] == 1 && n[2] == 1) || (printf("    %d, %d and %d are here\n", n[0], n[1], n[2]), false));
    act_redo(NULL, 0);
    n[2] = 0;
    for (int i = 0; i < contact_count(); i++) n[2] += str_eq(contact_at(i)->name, "Twin Three");
    CHECK(n[2] == 1);
    object_there = NULL;
    ops_clear();
}
static int left_told;
static void left_then(void *user) { (void)user; left_told++; }
static BookLeft left_now(const char *path, bool over) { // over: nothing is missing, and nothing is asked
    BookLeft cut = {0};
    ContactFile f, *one = &f;
    CHECK(contacts_left(&cut) && cut.state == BOOK_UNREAD && cut.there && cut.n == 1);
    const u32 turn = contacts_left_look();
    contacts_read(path, &f);
    left_told = 0;
    contacts_left_read(turn, &one, 1, left_then, NULL);
    while (!left_told) loop_step(0);
    contacts_read_free(&f);
    CHECK(contacts_left(&cut) == !over);
    if (over) cut.n = 0;
    return cut;
}
static void bringing_wiped(void) { int n; free(contacts_left_over(&n)); } // as at a new start, with nothing read yet
static void cut_short(void) {
    enum { OLD = 60, NEW = 1200, GROUPS = 8 };
    extern bool all_shown;
    char path[] = "/tmp/fosta-cut-XXXXXX.vcf", err[256];
    Buf had = {0}, b = {0}, half = {0};
    for (int i = 0; i < OLD; i++) buf_fmt(&had, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Cut old %d\r\nEMAIL:cut-o%d@many.example\r\nEND:VCARD\r\n", i, i);
    buf_str(&had, "BEGIN:VCARD\r\nVERSION:4.0\r\nKIND:group\r\nFN:Cut group 0\r\nUID:cut-g0\r\nEND:VCARD\r\n");
    for (int i = 0; i < OLD; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:4.0\r\nUID:cut-o%d\r\nFN:Cut old %d\r\nEMAIL:cut-o%d@many.example\r\nTEL:+995 555 1%05d\r\nEND:VCARD\r\n", i, i, i, i);
    const size_t old_half = b.n / 2;
    for (int i = 0; i < NEW; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:4.0\r\nUID:cut-n%d\r\nFN:Cut new %d\r\nEMAIL:cut-n%d@many.example\r\nEND:VCARD\r\n", i, i, i);
    for (int i = 0; i < GROUPS; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:4.0\r\nKIND:group\r\nFN:Cut group %d\r\nMEMBER:cut-n%d\r\nMEMBER:cut-o%d\r\nEND:VCARD\r\n", i, i, i);
    const int fd = mkstemps(path, 4);
    CHECK(fd >= 0 && write(fd, b.p, b.n) == (ssize_t)b.n);
    if (fd >= 0) close(fd);
    CHECK(contacts_import_text(had.p, had.n, err));
    object_there = by_his_uid, all_shown = true, turns_least = 0;
    for (int way = 0; way < 3; way++) { // 0: all but the groups, 1: nothing but a part of the numbers for those who were here, 2: everything
        ContactFile f, *one = &f;
        const char *name = path;
        contacts_read(path, &f);
        said_ = 0;
        CHECK(contacts_import_files(&one, &name, 1, read_told, NULL));
        JW w = {0};
        jw_obj(&w), book_save(&w), jw_end_obj(&w); // what lies on the disk when it is killed
        while (!said_) loop_step(0);
        said_ = 0;
        act_group_begin(), contacts_import_read(&f, err), act_group_end("File");
        int groups = 0, gone[GROUPS];
        for (int i = 0; i < contact_count(); i++) {
            const Contact *c = contact_at(i);
            if (c->is_group && c->name && str_starts(c->name, "Cut group ") && !str_eq(c->name, "Cut group 0") && groups < GROUPS) gone[groups++] = c->id;
        }
        CHECK(groups == GROUPS - 1);
        if (!way) { for (int i = 0; i < groups; i++) contact_delete(gone[i]); }
        if (way == 1) {
            book_turn(true);
            buf_add(&half, b.p, old_half);
            char *end = strrchr(half.p, 'B'); // the last card whole or not at all
            while (end > half.p && strncmp(end, "BEGIN:VCARD", 11)) end--;
            half.n = (size_t)(end - half.p);
            CHECK(contacts_import_text(half.p, half.n, err));
        }
        Arena arena = {0};
        book_load(json_parse(&arena, w.b.p, w.b.n));
        if (way == 2) CHECK(!left_now(path, true).n);
        else {
            const BookLeft cut = left_now(path, false);
            int n = 0, people = 0;
            for (const char *at = half.p; way && (at = strstr(at, "BEGIN:VCARD")) && at < half.p + half.n; at++) people++;
            CHECK((cut.all == OLD + NEW + GROUPS && cut.came == (way ? people : OLD + NEW + 1) && cut.fresh == (way ? 0 : NEW) && cut.before == OLD + 1) ||
                  (printf("    way %d: %d of %d, %d new, %d from before\n", way, cut.came, cut.all, cut.fresh, cut.before), false));
            free(contacts_left_over(&n));
            CHECK(n == cut.fresh && !contacts_left(&(BookLeft){0}));
        }
        arena_free(&arena), buf_free(&w.b);
        if (!way) { for (int i = 0; i < groups; i++) act_undo(NULL, 0); }
        book_turn(true);
    }
    // Cut short, the rest is brought in, and that is cut short as well: who came the first time is still known, and goes with the others
    for (int stop = 0; stop < 2; stop++) { // 1: the second time is stopped instead
        ContactFile f, *one = &f;
        const char *name = path;
        JW w[2] = {0};
        int newest = 0, all = 0;
        BookLeft cut;
        contacts_read(path, &f), said_ = 0;
        CHECK(contacts_import_files(&one, &name, 1, read_told, NULL));
        jw_obj(&w[0]), book_save(&w[0]), jw_end_obj(&w[0]);
        while (!said_) loop_step(0);
        act_group_begin(), contacts_import_read(&f, err), act_group_end("File");
        for (int i = 0; i < contact_count(); i++) { const Contact *c = contact_at(i); if (c->is_group && c->name && str_starts(c->name, "Cut group ") && !str_eq(c->name, "Cut group 0")) contact_delete(c->id), i = -1; } // as if it had been killed before the groups
        Arena arena = {0};
        book_load(json_parse(&arena, w[0].b.p, w[0].b.n));
        CHECK(contacts_left(&cut) && cut.fresh == NEW && cut.account == 1); // and the rest goes where the first part went
        contacts_left_on();
        CHECK(!contacts_left(&cut)); // it is not asked while it goes on
        contacts_read(path, &f), said_ = 0;
        CHECK(contacts_import_files(&one, &name, 1, read_told, NULL));
        jw_obj(&w[1]), book_save(&w[1]), jw_end_obj(&w[1]);
        if (stop) act_long_stop();
        while (!said_) loop_step(0);
        if (stop) {
            buf_free(&w[1].b), w[1] = (JW){0};
            jw_obj(&w[1]), book_save(&w[1]), jw_end_obj(&w[1]); // that stays on the disk
            contacts_read_free(&f);
            bringing_wiped();
        } else {
            act_group_begin(), contacts_import_read(&f, err), act_group_end("Rest");
            for (int i = 0; i < contact_count() && !newest; i++) if (contact_at(i)->is_group && str_eq(contact_at(i)->name, "Cut group 3")) newest = contact_at(i)->id;
            contact_delete(newest);
        }
        book_load(json_parse(&arena, w[1].b.p, w[1].b.n));
        CHECK(contacts_left(&cut));
        CHECK(cut.fresh == (stop ? NEW : NEW + GROUPS - 2) || (printf("    %s: %d are new\n", stop ? "stopped" : "killed", cut.fresh), false));
        free(contacts_left_over(&all));
        CHECK(all == cut.fresh);
        arena_free(&arena), buf_free(&w[0].b), buf_free(&w[1].b);
        for (int i = 0; i < contact_count(); i++) { const Contact *c = contact_at(i); if (c->name && (str_starts(c->name, "Cut new") || (c->is_group && str_starts(c->name, "Cut group ") && !str_eq(c->name, "Cut group 0")))) contact_delete(c->id), i = -1; }
    }
    unlink(path);
    object_there = NULL, all_shown = false, turns_least = 10;
    buf_free(&had), buf_free(&b), buf_free(&half);
    ops_clear();
}
// Very many, in pieces, and the first of them is known in another account: where nobody has said into which one they go he is found there, where it is said he is not
static void in_another(void) {
    enum { N = 1200 };
    const int home = contacts_account();
    Account *other = model_account(78, "other@post.example");
    other->state = ACC_OK, other->can_contacts = true;
    Buf b = {0};
    for (int i = 0; i < N; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Elsewhere %d\r\nEMAIL:else%d@many.example\r\nTEL:+995 555 9%05d\r\nEND:VCARD\r\n", i, i, i);
    act_long_piece = .0004, turns_least = 0;
    for (int named = 0; named < 2; named++) {
        Contact *known = model_contact(78, named ? "e2" : "e1");
        set_str(&known->name, "Elsewhere 0");
        vec_push(&known->emails, ((Field){xstrdup(""), xstrdup("else0@many.example")}));
        model_changed(CH_CONTACTS);
        const int id = known->id, was = contact_count();
        ContactFile f, *one = &f;
        const char *path = "";
        char err[256];
        contacts_read_text(b.p, b.n, &f);
        contacts_import_into(named ? home : 0);
        said_ = 0;
        CHECK(contacts_import_files(&one, &path, 1, read_told, NULL));
        contacts_import_into(0);
        while (!said_) loop_step(0);
        said_ = 0;
        act_group_begin(), contacts_import_read(&f, err), act_group_end("Elsewhere");
        CHECK((contact_count() == was + N - !named && contact_get(id)->phones.n == !named) || (printf("    named %d: %d came, %d numbers\n", named, contact_count() - was, contact_get(id)->phones.n), false));
        book_turn(true);
        CHECK(contact_count() == was && !contact_get(id)->phones.n);
        contact_delete(id);
    }
    act_long_piece = .008, turns_least = 10;
    buf_free(&b);
    model_account_gone(78);
    ops_clear();
}
int main(void) {
    char home[] = "/tmp/fosta-many-XXXXXX";
    if (!mkdtemp(home)) return 1;
    setenv("HOME", home, 1); setenv("XDG_DATA_HOME", home, 1); setenv("XDG_CONFIG_HOME", home, 1); setenv("XDG_CACHE_HOME", home, 1); setenv("TZ", "Asia/Tbilisi", 1);
    if (getenv("SEED")) luck = strtoull(getenv("SEED"), NULL, 10) * 0x9E3779B97F4A7C15u | 1;
    loop_init();
    mail_init(true);
    m.demo = false;
    texts();
    people();
    book();
    gone();
    letters();
    events();
    in_pieces();
    files_by_chance();
    adds();
    photos_long();
    book_out();
    other_photo();
    too_many();
    one_uid_two();
    cut_short();
    in_another();
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    if (system(cmd)) {}
    printf("many: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
