// uses: base/base.c base/loop.c app/contacts_data.c mail/persons.c app/calendar_date.c app/calendar_words.c app/calendar_repeat.c app/settings.c app/tr.c app/tr_ka.c pim/zone.c pim/ics_line.c pim/charset.c
// People: letters, search, birthdays, twins and merging.
#include "app/calendar.h"
#include <time.h>
#include "app/contacts.h"
bool addr_valid(const char *s) { const char *at = strchr(s, '@'); return at && at > s && strchr(at, '.'); }
// The real two are people.c's (test_many.c)
void words_folded(const char *text, Buf *out) { for (const char *p = text; p && *(p += strspn(p, " "));) { buf_ch(out, ' '); for (; *p && *p != ' '; p++) buf_ch(out, *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p); } }
int words_begin(const char *words, const char *w) { return str_ifind(words, w) ? 1 : !strcmp(w, "ნინო") && str_ifind(words, "nino") ? 2 : 0; }
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("%s:%d: %s ", __FILE__, __LINE__, #c); printf(" " __VA_ARGS__); puts(""); } } while (0)

static Contact *person(int id, const char *name, const char *email, const char *phone) {
    Contact *c = contact_copy(NULL);
    c->id = id;
    c->name = xstrdup(name);
    if (email) field_add(&c->emails, "work", email);
    if (phone) field_add(&c->phones, "cell", phone);
    return c;
}
int main(void) {
    strcpy(cfg.language, "en");
    Contact *a = person(1, "Nino Beridze", "nino@post.example", "+995 599 12-34-56"), *b = person(2, "Beridze, Nino", "nb@work.example", "599123456"),
            *c = person(3, "Émile Zola", "NINO@post.example", NULL), *d = person(4, "ანა კაპანაძე", "ana@x.ge", NULL), *e = person(5, "", "7up@x.ge", NULL),
            *f = person(6, "Nino", "other@x.ge", NULL), *g = person(7, "Ötzi", NULL, "+995 599 12-34-56");
    CHECK(contact_letter(a) == 'N' && contact_letter(c) == 'E' && contact_letter(d) == 0x10D0 && contact_letter(e) == '#' && contact_letter(g) == 'O');
    Contact *ja = person(8, "田中 由紀", NULL, NULL), *ru = person(9, "Жанна", NULL, NULL);
    CHECK(contact_letter(ja) == '#' && contact_letter(ru) == 0x416);
    contact_free(ja), contact_free(ru);
    CHECK(contact_matches(a, "beri nin") && contact_matches(a, "599123") && contact_matches(a, "post.example") && contact_matches(a, "") && !contact_matches(a, "ana"));
    CHECK(contact_matches(a, "ნინო") == 2 && contact_matches(a, "nino") == 1 && !contact_matches(d, "ნინო"));
    CHECK(contact_matches(d, "კაპა") && !contact_matches(a, "13"));

    int v;
    CHECK(birthday_parse("24 May 1990", &v) && v == 19900524, "%d", v);
    CHECK(birthday_parse("1990-05-24", &v) && v == 19900524, "%d", v);
    CHECK(birthday_parse("24.5.1990", &v) && v == 19900524, "%d", v);
    CHECK(birthday_parse("29 Feb", &v) && v == 229, "%d", v);
    CHECK(birthday_parse("may 3", &v) && v == 503, "%d", v);
    CHECK(birthday_parse("  ", &v) && v == 0);
    CHECK(!birthday_parse("31 Feb 1990", &v) && !birthday_parse("soon", &v) && !birthday_parse("24 May 2190", &v));
    // Two numbers in two towns, both written with their country, are two (963)
    CHECK(!fields_match("+1 212 555 1234", "+1 (312) 555-1234", true) && !fields_match("212 555 1234", "312 555 1234", true) && fields_match("+1 212 555 1234", "+1 (212) 555-1234", true));
    CHECK(fields_match("+995 599 12 34 56", "0599 123456", true) && fields_match("+7 912 345 67 89", "8 912 345 67 89", true) && !fields_match("112", "1 12 ", true));
    CHECK(!fields_match("+1 212 555 1234", "312 555 1234", true) && !fields_match("1 212 555 1234", "312 555 1234", true) && fields_match("212 555 1234", "+1 212 555 1234", true));
    CHECK(fields_match("+44 20 7946 0958", "020 7946 0958", true) && fields_match("+44 (0)20 7946 0958", "+44 20 7946 0958", true) && fields_match("00995 599 123456", "+995 599 123456", true) && fields_match("599 123456", "0599 123456", true) && !fields_match("+995 599 123456", "699 123456", true));
    char t[64];
    birthday_text(19900524, t, sizeof t); CHECK(!strcmp(t, "24 May 1990"), "%s", t);
    birthday_text(229, t, sizeof t); CHECK(!strcmp(t, "29 February"), "%s", t);
    CHECK(birthday_age(19900524, 2026, 5, 23) == 35 && birthday_age(19900524, 2026, 5, 24) == 36 && birthday_age(524, 2026, 1, 1) == -1);
    CHECK(birthday_days(524, 2026, 5, 24) == 0 && birthday_days(101, 2026, 12, 31) == 1 && birthday_days(229, 2027, 2, 27) == 1);

    CHECK(contacts_alike(a, b) && !contacts_alike(a, c) && !contacts_alike(b, c) && !contacts_alike(a, f) && !contacts_alike(a, g) && !contacts_alike(a, d));
    const Contact *all[] = {d, a, e, b, f, c, g};
    Arena ar = {0};
    Twins tw[4];
    int n = contacts_twins(all, 7, tw, 4, &ar);
    CHECK(n == 1 && tw[0].n == 2 && tw[0].v[0] == 1 && tw[0].v[1] == 2, "%d", n);
    b->birthday = 524;
    c->birthday = 19900524;
    c->notes = xstrdup("Met in Batumi");
    b->company = xstrdup("Post");
    b->favorite = true;
    Contact *m = contacts_merged((const Contact *const[]){b, a, c}, 3);
    CHECK(m->id == 2 && m->emails.n == 2 && m->phones.n == 1 && m->birthday == 19900524 && m->favorite && !strcmp(m->company, "Post") && !strcmp(m->notes, "Émile Zola\nMet in Batumi"), "%s", m->notes);
    CHECK(!strcmp(m->phones.v[0].value, "+995 599 12-34-56"), "%s", m->phones.v[0].value);
    CHECK(contacts_twins(NULL, 0, tw, 4, &ar) == 0);
    // An address or a number may be that of a family or an office: the names decide, and the birthdays. When in doubt they stay two (741)
    static const struct { const char *a, *b; bool same; } PAIRS[] = {
        {"Nino Beridze", "Giorgi Beridze", false}, {"Nino Beridze", "N. Beridze", true}, {"Nino Beridze", "Nino", true}, {"Nino", "Nina", false}, {"Beridze, Nino", "nino  BERIDZE", true},
        {"ნინო ბერიძე", "Nino Beridze", true}, {"ნინო ბერიძე", "გიორგი ბერიძე", false}, {"Ana Lomidze", "Anastasia Lomidze", false}, {"Nino Maria Beridze", "Nino Beridze", true}, {"", "Nino Beridze", true},
        {"fam@x.ge", "Nino Beridze", true}, {"N. B.", "Nino Beridze", false}, {"نينو", "ნინო", false}, {"T. I.", "T. I.", true}};
    for (int i = 0; i < COUNT(PAIRS); i++) {
        Contact *x = person(1, PAIRS[i].a, "fam@x.ge", NULL), *y = person(2, PAIRS[i].b, "FAM@x.ge", NULL);
        CHECK(contacts_alike(x, y) == PAIRS[i].same && contacts_alike(y, x) == PAIRS[i].same, "%s, %s", PAIRS[i].a, PAIRS[i].b);
        x->birthday = 19500101, y->birthday = 19850606;
        CHECK(!contacts_alike(x, y));
        y->birthday = 101;
        CHECK(contacts_alike(x, y) == PAIRS[i].same);
        contact_free(x), contact_free(y);
    }
    // A friend of a friend is a stranger: Nino, N., and Natia with one address
    Contact *chain[] = {person(1, "Nino Beridze", "b@x.ge", NULL), person(2, "N. Beridze", "b@x.ge", NULL), person(3, "Natia Beridze", "b@x.ge", NULL)};
    n = contacts_twins((const Contact *const *)chain, 3, tw, 4, &ar);
    CHECK(n == 1 && tw[0].n == 2 && tw[0].v[0] == 1 && tw[0].v[1] == 2, "%d", n);
    for (int i = 0; i < 3; i++) contact_free(chain[i]);
    // What finds no room when two become one goes to the notes (740)
    Contact *one = person(1, "Nino Beridze", "a@x.ge", NULL), *two = person(2, "Nini", "b@x.ge", NULL);
    one->company = xstrdup("Post"), one->title = xstrdup("Clerk"), one->nickname = xstrdup("Nino"), one->birthday = 19900524;
    two->company = xstrdup("Choir"), two->title = xstrdup("Singer"), two->nickname = xstrdup("Ninka"), two->birthday = 19910505, two->notes = xstrdup("Tea");
    Contact *both = contacts_merged((const Contact *const[]){one, two}, 2);
    CHECK(both->birthday == 19900524 && !strcmp(both->company, "Post") && both->notes && !strcmp(both->notes, "Nini\nChoir\nSinger\nNinka\nTea\nBirthday: 1991-05-05"), "%s", both->notes);
    contact_free(one), contact_free(two), contact_free(both);
    // A piece of a word is not the word: what the other one says would be gone, or stand in the place of ours
    for (int turn = 0; turn < 2; turn++) {
        one = person(1, "Nino Beridze", "a@x.ge", NULL), two = person(2, "Nino Beridze", "b@x.ge", NULL);
        Contact *x = turn ? two : one, *y = turn ? one : two;
        x->company = xstrdup("SAP"), x->nickname = xstrdup("Ann"), x->title = xstrdup("Clerk"), x->notes = xstrdup("Room 5");
        y->company = xstrdup("Sappi"), y->nickname = xstrdup("Annette"), y->title = xstrdup("Head clerk"), y->notes = xstrdup("Room 55");
        both = contacts_merged((const Contact *const[]){one, two}, 2);
        CHECK(!strcmp(both->company, one->company) && !strcmp(both->nickname, one->nickname) && !strcmp(both->title, "Head clerk"), "%s, %s, %s", both->company, both->nickname, both->title);
        CHECK(!strcmp(both->notes, turn ? "Room 55\nSAP\nAnn\nRoom 5" : "Room 5\nSappi\nAnnette\nRoom 55"), "%s", both->notes);
        contact_free(one), contact_free(two), contact_free(both);
    }
    // Everybody is looked at, in a moment (747)
    enum { MANY = 50000 };
    Contact **crowd = xmalloc(MANY * sizeof *crowd);
    for (int i = 0; i < MANY; i++) {
        char nm[60], em[60], ph[40];
        const int k = i == MANY - 1 ? 7 : i;
        snprintf(nm, sizeof nm, "Person%d Family%d", k, k * 7), snprintf(em, sizeof em, "p%d@x.example", k), snprintf(ph, sizeof ph, "+995 599 %06d", i);
        crowd[i] = person(i + 1, nm, em, ph);
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
    n = contacts_twins((const Contact *const *)crowd, MANY, tw, 4, &ar);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
    const double took = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    CHECK(n == 1 && tw[0].n == 2 && tw[0].v[0] == 8 && tw[0].v[1] == MANY, "%d", n);
    CHECK(took < 3, "%.2f s", took);
    if (getenv("TIMES")) printf("duplicates among 50000: %.2f s\n", took);
    for (int i = 0; i < MANY; i++) contact_free(crowd[i]);
    free(crowd);
    Contact *every[] = {a, b, c, d, e, f, g, m};
    for (int i = 0; i < COUNT(every); i++) contact_free(every[i]);
    arena_free(&ar);
    printf(bad ? "%d failures\n" : "contacts ok\n", bad);
    return bad != 0;
}
