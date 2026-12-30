// uses: base/base.c base/loop.c app/contacts_data.c app/calendar_date.c app/calendar_words.c app/calendar_repeat.c app/settings.c app/tr.c app/tr_ka.c pim/zone.c pim/ics_line.c pim/charset.c
// People: letters, search, birthdays, twins and merging.
#include "app/calendar.h"
#include "app/contacts.h"
bool addr_valid(const char *s) { const char *at = strchr(s, '@'); return at && at > s && strchr(at, '.'); }
bool name_spelt(const char *name, const char *word) { return name && !strcmp(word, "ნინო") && str_ifind(name, "nino"); } // the real one is people.c's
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
    char t[64];
    birthday_text(19900524, t, sizeof t); CHECK(!strcmp(t, "24 May 1990"), "%s", t);
    birthday_text(229, t, sizeof t); CHECK(!strcmp(t, "29 February"), "%s", t);
    CHECK(birthday_age(19900524, 2026, 5, 23) == 35 && birthday_age(19900524, 2026, 5, 24) == 36 && birthday_age(524, 2026, 1, 1) == -1);
    CHECK(birthday_days(524, 2026, 5, 24) == 0 && birthday_days(101, 2026, 12, 31) == 1 && birthday_days(229, 2027, 2, 27) == 1);

    CHECK(contacts_alike(a, b) && contacts_alike(a, c) && !contacts_alike(b, c) && !contacts_alike(a, f) && !contacts_alike(a, g) && !contacts_alike(a, d));
    const Contact *all[] = {d, a, e, b, f, c, g};
    Arena ar = {0};
    Twins tw[4];
    int n = contacts_twins(all, 7, tw, 4, &ar);
    CHECK(n == 1 && tw[0].n == 3 && tw[0].v[0] == 1, "%d", n);
    b->birthday = 524;
    c->birthday = 19900524;
    c->notes = xstrdup("Met in Batumi");
    b->company = xstrdup("Post");
    b->favorite = true;
    Contact *m = contacts_merged((const Contact *const[]){b, a, c}, 3);
    CHECK(m->id == 2 && m->emails.n == 2 && m->phones.n == 1 && m->birthday == 19900524 && m->favorite && !strcmp(m->company, "Post") && !strcmp(m->notes, "Met in Batumi"));
    CHECK(!strcmp(m->phones.v[0].value, "+995 599 12-34-56"), "%s", m->phones.v[0].value);
    CHECK(contacts_twins(NULL, 0, tw, 4, &ar) == 0);
    Contact *every[] = {a, b, c, d, e, f, g, m};
    for (int i = 0; i < COUNT(every); i++) contact_free(every[i]);
    arena_free(&ar);
    printf(bad ? "%d failures\n" : "contacts ok\n", bad);
    return bad != 0;
}
