// People as data: finding, comparing and merging them.
#include "app/contacts.h"
#include "app/calendar.h"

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
static void hay_line(const char *s, Buf *out) {
    for (const char *end = s ? s + strlen(s) : s; s && s < end;) if ((u8)*s < 0x80) buf_ch(out, *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s), s++; else buf_utf8(out, cp_lower(utf8_next(&s, end)));
    buf_ch(out, '\n');
}
void contact_hay(const Contact *c, Buf *out) { // three texts, each with its NUL: all that stands in it, in small letters; the digits of its numbers; the words of its names, folded
    const char *lines[] = {c->name, c->nickname, c->company, c->title, c->notes};
    for (int i = 0; i < COUNT(lines); i++) hay_line(lines[i], out);
    for (int i = 0; i < c->emails.n; i++) hay_line(c->emails.v[i].value, out);
    for (int i = 0; i < c->phones.n; i++) hay_line(c->phones.v[i].value, out);
    for (int i = 0; i < c->addresses.n; i++) hay_line(c->addresses.v[i].value, out);
    buf_ch(out, 0);
    for (int i = 0; i < c->phones.n; i++) { char number[64]; phone_plain(c->phones.v[i].value, number, sizeof number); buf_str(out, number); buf_ch(out, '\n'); }
    buf_ch(out, 0);
    for (int i = 0; i < 3; i++) words_folded(lines[i], out);
    buf_ch(out, 0);
}
void sought_begin(const char *words, Sought *out) {
    *out = (Sought){0};
    for (const char *p = words ? words : ""; *(p += strspn(p, " "));) {
        const size_t n = strcspn(p, " ");
        char w[128], digits[40];
        Buf low = {0}, folded = {0};
        snprintf(w, sizeof w, "%.*s", (int)MIN(n, sizeof w - 1), p);
        p += n;
        hay_line(w, &low);
        low.p[--low.n] = 0; // without the end of the line
        phone_plain(w, digits, sizeof digits);
        words_folded(w, &folded);
        const char *first = folded.n ? folded.p + 1 : "";
        vec_push(out, ((SoughtWord){.low = low.p, .digits = strlen(digits) >= 3 && strlen(digits) == strlen(w) ? xstrdup(digits) : NULL, .folded = xstrndup(first, strcspn(first, " "))}));
        buf_free(&folded);
    }
}
void sought_end(Sought *s) {
    for (int i = 0; i < s->n; i++) free(s->v[i].low), free(s->v[i].digits), free(s->v[i].folded);
    vec_free(s);
}
int hay_matches(const char *hay, const Sought *s) {
    const char *digits = NULL, *names = NULL;
    int how = 1;
    for (int i = 0; i < s->n; i++) {
        const SoughtWord *w = &s->v[i];
        if (strstr(hay, w->low)) continue;
        if (!digits) digits = hay + strlen(hay) + 1, names = digits + strlen(digits) + 1;
        if (w->digits && strstr(digits, w->digits)) continue;
        if (!*w->folded || !words_begin(names, w->folded)) return 0;
        how = 2;
    }
    return how;
}
int contact_matches(const Contact *c, const char *words) {
    Sought s;
    Buf hay = {0};
    sought_begin(words, &s);
    contact_hay(c, &hay);
    const int how = hay_matches(hay.p, &s);
    sought_end(&s);
    buf_free(&hay);
    return how;
}
const char *contact_label(const char *label, const char *fallback) {
    static const struct { const char *raw, *shown; } known[] = {
        {"home", "Home"}, {"work", "Work"}, {"cell", "Mobile"}, {"mobile", "Mobile"}, {"private", "Home"}, {"personal", "Home"}, {"fax", "Fax"}, {"workfax", "Work fax"}, {"homefax", "Home fax"}, {"other", "Other"}, {"main", "Main"}, {"voice", "Phone"}};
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
static void name_key(const char *s, char *out, size_t n) { // the words of a name in order of the alphabet: "Beridze, Nino" is "beridze nino". Nothing for one word alone, it says too little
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
    if (k < 2) return;
    for (int i = 0; i < k; i++) snprintf(out + strlen(out), n - strlen(out), "%s ", words[i]);
}
bool contacts_alike(const Contact *a, const Contact *b) { // a shared address may be that of a family, a shared phone that of an office: the names decide
    if (a->is_group || b->is_group || !contacts_agree(a, b)) return false;
    if (fields_share(&a->emails, &b->emails, false) || fields_share(&a->phones, &b->phones, true)) return true;
    char x[320], y[320];
    name_key(a->name, x, sizeof x);
    name_key(b->name, y, sizeof y);
    return *x && !strcmp(x, y);
}
// By address, number and name, so that not everybody has to be compared with everybody
typedef struct { u64 key; int at; } Sign;
static int by_sign(const void *a, const void *b) { const Sign *x = a, *y = b; return x->key != y->key ? x->key < y->key ? -1 : 1 : x->at - y->at; }
static u64 text_sign(const char *s, u64 kind) { u64 h = kind; for (; s && *s; s++) h = (h ^ (u8)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 0x100000001b3ull; return h; }
int contacts_twins(const Contact *const *c, int n, Twins *out, int max, Arena *a) {
    enum { LOOK_BACK = 200 }; // of thousands who share one number everybody is compared with so many before
    Vec(Sign) signs = {0};
    typedef struct { int next, last, n; } Heap; // of each: the next one of its heap; of the first of a heap: the last, and how many
    Heap *heap = xmalloc((size_t)MAX(n, 1) * sizeof *heap);
    int *root = xmalloc((size_t)MAX(n, 1) * sizeof *root), found = 0;
    for (int i = 0; i < n; i++) {
        root[i] = i, heap[i] = (Heap){-1, i, 1};
        if (c[i]->is_group) continue;
        char t[320];
        for (int k = 0; k < c[i]->emails.n; k++) if (c[i]->emails.v[k].value && *c[i]->emails.v[k].value) vec_push(&signs, ((Sign){text_sign(c[i]->emails.v[k].value, 1), i}));
        for (int k = 0; k < c[i]->phones.n; k++) {
            phone_plain(c[i]->phones.v[k].value, t, 40);
            const size_t len = strlen(t);
            if (len >= 7) vec_push(&signs, ((Sign){text_sign(t + len - 7, 2), i}));
        }
        name_key(c[i]->name, t, sizeof t);
        if (*t) vec_push(&signs, ((Sign){text_sign(t, 3), i}));
    }
    if (signs.n) qsort(signs.v, (size_t)signs.n, sizeof *signs.v, by_sign);
    for (int i = 0, from = 0; i < signs.n; i++) {
        if (signs.v[i].key != signs.v[from].key) from = i;
        for (int k = MAX(from, i - LOOK_BACK); k < i; k++) {
            int x = root[signs.v[k].at], y = root[signs.v[i].at];
            if (x == y || heap[x].n + heap[y].n > 50) continue;
            if (x > y) { int t = x; x = y; y = t; }
            bool all = true; // everybody in a heap has to be like everybody else: a friend of a friend is a stranger
            for (int p = x; p >= 0 && all; p = heap[p].next) for (int q = y; q >= 0 && all; q = heap[q].next) all = contacts_alike(c[p], c[q]);
            if (!all) continue;
            for (int q = y; q >= 0; q = heap[q].next) root[q] = x;
            heap[heap[x].last].next = y;
            heap[x].last = heap[y].last, heap[x].n += heap[y].n;
        }
    }
    vec_free(&signs);
    for (int i = 0; i < n && found < max; i++) {
        if (root[i] != i || heap[i].n < 2) continue;
        Twins *t = &out[found++];
        t->v = arena_alloc(a, (size_t)heap[i].n * sizeof *t->v);
        t->n = 0;
        for (int k = i; k >= 0; k = heap[k].next) t->v[t->n++] = c[k]->id;
    }
    free(heap); free(root);
    return found;
}
Contact *contacts_merged(const Contact *const *c, int n) {
    Contact *m = contact_copy(n ? c[0] : NULL);
    for (int i = 1; i < n; i++) {
        contact_join(m, c[i]);
        if (!m->photo && !m->photo_there) m->photo = c[i]->photo;
    }
    return m;
}
