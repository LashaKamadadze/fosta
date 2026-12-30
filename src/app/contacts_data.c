// People as data: finding, comparing and merging them.
#include "app/contacts.h"
#include "app/calendar.h"
#include <strings.h>

typedef Vec(Field) Fields;

void field_add(void *fields, const char *label, const char *value) {
    Fields *f = fields;
    Field x = {xstrdup(label ? label : ""), xstrdup(value ? value : "")};
    vec_push(f, x);
}
static void fields_copy(void *to, const void *from) {
    const Fields *f = from;
    for (int i = 0; i < f->n; i++) field_add(to, f->v[i].label, f->v[i].value);
}
static void fields_free(void *fields) {
    Fields *f = fields;
    for (int i = 0; i < f->n; i++) free(f->v[i].label), free(f->v[i].value);
    vec_free(f);
}
static char *copy_or_null(const char *s) { return s ? xstrdup(s) : NULL; }

Contact *contact_copy(const Contact *c) {
    Contact *n = xcalloc(1, sizeof *n);
    if (!c) return n;
    *n = (Contact){.id = c->id, .account = c->account, .birthday = c->birthday, .photo = c->photo, .photo_there = c->photo_there, .favorite = c->favorite, .is_group = c->is_group};
    n->jid = copy_or_null(c->jid);
    n->name = copy_or_null(c->name);
    n->company = copy_or_null(c->company);
    n->title = copy_or_null(c->title);
    n->nickname = copy_or_null(c->nickname);
    n->notes = copy_or_null(c->notes);
    fields_copy(&n->emails, &c->emails);
    fields_copy(&n->phones, &c->phones);
    fields_copy(&n->addresses, &c->addresses);
    fields_copy(&n->links, &c->links);
    for (int i = 0; i < c->members.n; i++) vec_push(&n->members, c->members.v[i]);
    return n;
}
void contact_free(Contact *c) {
    if (!c) return;
    char *strings[] = {c->jid, c->name, c->company, c->title, c->nickname, c->notes};
    for (int i = 0; i < COUNT(strings); i++) free(strings[i]);
    fields_free(&c->emails);
    fields_free(&c->phones);
    fields_free(&c->addresses);
    fields_free(&c->links);
    vec_free(&c->members);
    free(c);
}

// ── Finding ─────────────────────────────────────────────────────
u32 contact_letter(const Contact *c) {
    const char *s = c->name && *c->name ? c->name : c->emails.n ? c->emails.v[0].value : "";
    const char *end = s + strlen(s);
    while (s < end) {
        u32 cp = cp_lower(utf8_next(&s, end));
        if (!cp_is_word(cp)) continue;
        if (cp >= '0' && cp <= '9') return '#';
        // Upper case is one step away for Latin, Greek and Cyrillic; Georgian has none here
        if (cp >= 'a' && cp <= 'z') return cp - 32;
        static const char *const plain = "ÀAÁAÂAÃAÄAÅAÇCÈEÉEÊEËEÌIÍIÎIÏIÑNÒOÓOÔOÕOÖOÙUÚUÛUÜU"; // accents file under their letter
        for (const char *p = plain, *pe = plain + strlen(plain); p < pe;) {
            u32 a = utf8_next(&p, pe), b = utf8_next(&p, pe);
            if (cp == cp_lower(a)) return b;
        }
        if ((cp >= 0x3b1 && cp <= 0x3c9) || (cp >= 0x430 && cp <= 0x44f)) return cp - 32;
        if (cp >= 0x450 && cp <= 0x45f) return cp - 80;
        if ((cp >= 0x10d0 && cp <= 0x10ff) || (cp >= 0x370 && cp <= 0x58f)) return cp; // Georgian, and Greek to Armenian
        return '#'; // scripts too large for an index, or unknown
    }
    return '#';
}
void phone_plain(const char *s, char *out, int n) {
    int k = 0;
    for (; s && *s && k < n - 1; s++) if ((*s >= '0' && *s <= '9') || (*s == '+' && k == 0)) out[k++] = *s;
    out[k] = 0;
}
static bool in_fields(const void *fields, const char *word, bool phones) {
    const Fields *f = fields;
    char digits[40], number[64];
    phone_plain(word, digits, sizeof digits);
    for (int i = 0; i < f->n; i++) {
        if (str_ifind(f->v[i].value, word)) return true;
        if (!phones || strlen(digits) < 3 || strlen(digits) != strlen(word)) continue;
        phone_plain(f->v[i].value, number, sizeof number);
        if (strstr(number, digits)) return true;
    }
    return false;
}
int contact_matches(const Contact *c, const char *words) {
    char w[128];
    int how = 1;
    for (const char *p = words ? words : ""; *(p += strspn(p, " "));) {
        size_t n = strcspn(p, " ");
        snprintf(w, sizeof w, "%.*s", (int)MIN(n, sizeof w - 1), p);
        p += n;
        if (str_ifind(c->name, w) || str_ifind(c->nickname, w) || str_ifind(c->company, w) || str_ifind(c->title, w) || str_ifind(c->notes, w) ||
            in_fields(&c->emails, w, false) || in_fields(&c->phones, w, true) || in_fields(&c->addresses, w, false)) continue;
        if (!name_spelt(c->name, w) && !name_spelt(c->nickname, w) && !name_spelt(c->company, w)) return 0;
        how = 2;
    }
    return how;
}
const char *contact_label(const char *label, const char *fallback) {
    static const struct { const char *raw, *shown; } known[] = {
        {"home", "Home"}, {"work", "Work"}, {"cell", "Mobile"}, {"mobile", "Mobile"}, {"private", "Home"}, {"personal", "Home"}, {"fax", "Fax"}, {"other", "Other"}, {"main", "Main"}, {"voice", "Phone"}};
    if (!label || !*label) return tr(fallback);
    for (int i = 0; i < COUNT(known); i++) if (str_ieq(label, known[i].raw)) return tr(known[i].shown);
    return label;
}

// ── Birthdays ───────────────────────────────────────────────────
bool birthday_parse(const char *s, int *out) {
    while (s && *s == ' ') s++;
    if (!s || !*s) { *out = 0; return true; }
    // The words of the calendar, told that now is early in a leap year: 29 February is a birthday too
    Said w;
    char with_year[96];
    int y, m, d;
    bool has_year = false;
    for (const char *p = s; *p; p++) if (p[0] >= '1' && p[0] <= '2' && strspn(p, "0123456789") == 4 && (p == s || p[-1] < '0' || p[-1] > '9')) has_year = true;
    snprintf(with_year, sizeof with_year, "%s", s);
    if (!words_when(with_year, (i64)day_make(2000, 1, 1) * 86400 + 43200, "UTC", &w) || !w.has_date || w.has_time || w.has_end) return false;
    day_split(w.date, &y, &m, &d);
    if (has_year && w.date > today()) return false;
    *out = has_year ? y * 10000 + m * 100 + d : m * 100 + d;
    return true;
}
void birthday_text(int b, char *out, int n) {
    int y = b / 10000, m = b / 100 % 100, d = b % 100;
    if (!b || m < 1 || m > 12) { if (n) out[0] = 0; return; }
    if (y) snprintf(out, (size_t)n, "%d %s %d", d, month_name(m), y);
    else snprintf(out, (size_t)n, "%d %s", d, month_name(m));
}
int birthday_age(int b, int y, int m, int d) {
    int by = b / 10000;
    if (!by) return -1;
    return y - by - (m * 100 + d < b % 10000);
}
int birthday_days(int b, int y, int m, int d) {
    int bm = b / 100 % 100, bd = b % 100;
    Day now = day_make(y, m, d);
    for (int k = 0; k < 2; k++) {
        Day next = day_make(y + k, bm, MIN(bd, month_length(y + k, bm))); // 29 February is kept on the 28th
        if (next >= now) return next - now;
    }
    return 0;
}

// ── One person, twice ───────────────────────────────────────────
static bool share(const void *fa, const void *fb, bool phone) {
    const Fields *a = fa, *b = fb;
    for (int i = 0; i < a->n; i++)
        for (int k = 0; k < b->n; k++) {
            if (!phone) { if (a->v[i].value && *a->v[i].value && str_ieq(a->v[i].value, b->v[k].value)) return true; continue; }
            char x[40], y[40];
            phone_plain(a->v[i].value, x, sizeof x);
            phone_plain(b->v[k].value, y, sizeof y);
            // +995 599 12 34 56 and 599 12 34 56 are the same line
            size_t nx = strlen(x), ny = strlen(y), n = MIN(nx, ny);
            if (n >= 7 && !strcmp(x + nx - MIN(n, 9), y + ny - MIN(n, 9))) return true;
        }
    return false;
}
// Lower case words in order of the alphabet: "Beridze, Nino" is "nino beridze"
static void name_key(const char *s, char *out, size_t n) {
    char words[6][48];
    int k = 0;
    out[0] = 0;
    const char *end = s ? s + strlen(s) : NULL;
    while (s && s < end && k < 6) {
        size_t len = 0;
        while (s < end) {
            u32 cp = cp_lower(utf8_next(&s, end));
            if (!cp_is_word(cp)) break;
            if (len < sizeof words[0] - 5) len += (size_t)utf8_put(words[k] + len, cp);
        }
        words[k][len] = 0;
        if (len) k++;
    }
    for (int i = 0; i < k; i++) for (int j = i + 1; j < k; j++) if (strcmp(words[i], words[j]) > 0) {
        char t[48];
        memcpy(t, words[i], 48); memcpy(words[i], words[j], 48); memcpy(words[j], t, 48);
    }
    if (k < 2) return; // one name alone says too little
    for (int i = 0; i < k; i++) snprintf(out + strlen(out), n - strlen(out), "%s ", words[i]);
}
bool contacts_alike(const Contact *a, const Contact *b) {
    if (a->is_group || b->is_group) return false;
    if (share(&a->emails, &b->emails, false)) return true;
    char x[320], y[320];
    name_key(a->name, x, sizeof x);
    name_key(b->name, y, sizeof y);
    if (*x && !strcmp(x, y)) return true;
    // A shared phone alone may be an office: the first names must agree
    size_t n = a->name ? strcspn(a->name, " ") : 0;
    return n && b->name && strcspn(b->name, " ") == n && !strncasecmp(a->name, b->name, n) && share(&a->phones, &b->phones, true);
}
int contacts_twins(const Contact *const *c, int n, Twins *out, int max, Arena *a) {
    int *root = arena_alloc(a, (size_t)(n + 1) * sizeof *root), found = 0;
    for (int i = 0; i < n; i++) root[i] = i;
    for (int i = 0; i < n; i++)
        for (int k = i + 1; k < n; k++) {
            if (root[k] != k || !contacts_alike(c[i], c[k])) continue;
            int to = root[i];
            for (int j = 0; j < n; j++) if (root[j] == k) root[j] = to;
        }
    for (int i = 0; i < n && found < max; i++) {
        int count = 0;
        for (int k = i; k < n; k++) count += root[k] == i;
        if (root[i] != i || count < 2) continue;
        Twins *t = &out[found++];
        t->v = arena_alloc(a, (size_t)count * sizeof *t->v);
        t->n = 0;
        for (int k = i; k < n; k++) if (root[k] == i) t->v[t->n++] = c[k]->id;
    }
    return found;
}
static void fields_union(void *to, const void *from, bool phone) {
    Fields *a = to;
    const Fields *b = from;
    for (int i = 0; i < b->n; i++) {
        bool have = false;
        for (int k = 0; k < a->n && !have; k++) {
            Fields x = {.v = &a->v[k], .n = 1}, y = {.v = &b->v[i], .n = 1};
            have = share(&x, &y, phone);
            // Of two ways to write a number keep the one with the country
            if (have && phone && b->v[i].value[0] == '+' && a->v[k].value[0] != '+') free(a->v[k].value), a->v[k].value = xstrdup(b->v[i].value);
        }
        if (!have) field_add(a, b->v[i].label, b->v[i].value);
    }
}
static void keep_longer(char **to, const char *from) {
    if (from && strlen(from) > (*to ? strlen(*to) : 0)) free(*to), *to = xstrdup(from);
}
static void keep_first(char **to, const char *from) {
    if (from && *from && (!*to || !**to)) free(*to), *to = xstrdup(from);
}
Contact *contacts_merged(const Contact *const *c, int n) {
    Contact *m = contact_copy(n ? c[0] : NULL);
    for (int i = 1; i < n; i++) {
        const Contact *o = c[i];
        keep_longer(&m->name, o->name);
        keep_first(&m->company, o->company);
        keep_first(&m->title, o->title);
        keep_first(&m->nickname, o->nickname);
        if (o->notes && *o->notes && !(m->notes && strstr(m->notes, o->notes))) {
            Buf b = {0};
            if (m->notes && *m->notes) buf_fmt(&b, "%s\n", m->notes);
            buf_str(&b, o->notes);
            free(m->notes);
            m->notes = b.p;
        }
        fields_union(&m->emails, &o->emails, false);
        fields_union(&m->phones, &o->phones, true);
        fields_union(&m->addresses, &o->addresses, false);
        fields_union(&m->links, &o->links, false);
        if (!m->birthday || (m->birthday < 10000 && o->birthday % 10000 == m->birthday)) m->birthday = o->birthday ? o->birthday : m->birthday;
        if (!m->photo && !m->photo_there) m->photo = o->photo;
        m->favorite |= o->favorite;
    }
    return m;
}
