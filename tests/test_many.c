// uses: base/base.c base/json.c base/loop.c mail/model.c mail/lists.c mail/search.c mail/act.c mail/draft.c mail/draft_json.c mail/parts.c mail/plain.c mail/rules.c mail/calmodel.c mail/people.c mail/persons.c mail/demo.c mail/demoart.c mail/demoletters.c mail/demopages.c mail/jmap_map.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/sieve.c pim/vcard.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c crypto/base64.c crypto/hash.c html/*.c font/*.c draw/*.c sys/box.c sys/box_lock.c net/url.c pim/box_text.c sys/box_image.c app/contacts_data.c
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
        for (int i = 0; way && i < f.n; i++) if (f.made[i].is) free(f.made[i].is->card), image_free(f.made[i].is->photo), contact_free(f.made[i].is), free(f.made[i].after->card), image_free(f.made[i].after->photo), contact_free(f.made[i].after), free(f.made[i].json), f.made[i] = (ContactMade){0};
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
    char cmd[100];
    snprintf(cmd, sizeof cmd, "rm -rf %s", home);
    if (system(cmd)) {}
    printf("many: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
