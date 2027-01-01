// The lists: which conversations or emails a mailbox shows, and in what order.
// A list is built once in full and then follows the journal of changed emails,
// so that acting on one letter among 100 000 costs a walk over some memory.
#include "mail/model.h"
#include <time.h>

typedef struct { u64 key; u32 date; int id, rep; } Item; // rep: the email that gave date and key
typedef struct { int account, seen; SearchEnd end; } Answer; // seen: so many letters were here when it was asked
typedef struct {
    bool used;
    Query q;
    char *search;         // of the query and of a saved search together
    SNode *ast;
    bool hidden_too;      // shows trash and spam
    u64 *hits; int n_hits; // one bit per email, for searches
    u64 *server; int n_server; // found by the server
    Vec(Item) it;
    int *ids; int cap_ids;
    u64 epoch; int journal; // caught up to here
    i64 day;              // for "today"
    double at;
    int kinds, token, timer;   // of the search on the server. kinds: see search_kinds
    u64 online;                // who had a connection when it was asked
    u64 *blind; int n_blind;   // named by the server when their text was not here
    Vec(Answer) answers;
    Ints look; int look_at, looking; // letters whose text has to be fetched before they count
    bool cut, unseen;
    bool behind;               // not every letter was in the index yet
} Entry;
enum { MAX_ENTRIES = 16 };
static Entry entries[MAX_ENTRIES];
static Entry *view_entry; // the one asked for last
static u64 view_stamp;
static int next_token;

static i64 today(void) {
    static i64 day, until; // mktime is slow, and this is asked for in every frame
    i64 now = clock_now();
    if (now >= day && now < until) return day;
    time_t t = (time_t)now;
    struct tm tm;
    localtime_r(&t, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    day = (i64)mktime(&tm);
    until = MIN(day + 82800, now + 3600); // asked again before any change of the clock could matter
    return day;
}

// ── Does an email belong ────────────────────────────────────────
static inline bool bit(const u64 *b, int n, int i) { return b && i < n && b[i >> 6] >> (i & 63) & 1; }

static int category(u32 flags) { return flags & F_NOTICE ? FILT_NOTICES : flags & F_BULK ? FILT_NEWS : FILT_PEOPLE; }

static bool asks(const Entry *L) { return L->ast && !m.demo && *L->q.search; } // the server too. A saved search alone does not: its number in the sidebar is made of what is here
static bool found(const Entry *L, int id) {
    const bool hit = bit(L->hits, L->n_hits, id), named = bit(L->server, L->n_server, id);
    if (!hit && !named) return false;
    if (hit && (!(L->kinds & SEARCH_NEGATES) || text_whole(m.em[id]) || !asks(L))) return true;
    const SearchIs is = search_is(L->ast, id, bit(L->blind, L->n_blind, id));
    if (is != IS_ASK || named) return is == IS_SO || is == IS_ASK;
    for (int i = 0; i < L->answers.n; i++) // "not this word", and the server has named all that lack it
        if (L->answers.v[i].account == m.em[id]->account && L->answers.v[i].end == SEARCH_DONE && id < L->answers.v[i].seen) return false;
    return true;
}
static bool belongs(const Entry *L, int id) {
    const Hot *h = &m.hot[id];
    if (!(h->bits & H_LIVE)) return false;
    if (L->q.account && h->account != L->q.account) return false;
    bool hidden = hidden_away(h->roles);
    if (L->q.box > 0) {
        if (h->box[0] != L->q.box && h->box[1] != L->q.box && (h->nbox <= 2 || !email_in(m.em[id], L->q.box))) return false;
    } else {
        if (hidden && !L->hidden_too) return false;
        switch (L->q.box) {
        case SMART_ALL_INBOXES: if (!(h->roles & ROLE_BIT(ROLE_INBOX))) return false; break;
        case SMART_UNREAD: if (h->flags & (F_SEEN | F_DRAFT)) return false; break;
        case SMART_STARRED: if (!(h->flags & F_STAR)) return false; break;
        case SMART_ATTACHMENTS: if (!(h->flags & F_ATTACH)) return false; break;
        case SMART_TODAY: if (h->date < L->day || h->flags & F_DRAFT || h->roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_SNOOZED) | ROLE_BIT(ROLE_SCHEDULED))) return false; break;
        default: break;
        }
    }
    if (L->q.label && !ints_has(m.em[id]->labels.v, m.em[id]->labels.n, L->q.label)) return false;
    if (L->ast && !found(L, id)) return false;
    if (L->q.filter & FILT_TO_ME && !(h->bits & H_TO_ME)) return false;
    return true;
}
static bool flags_pass(u32 filter, u32 flags) {
    return !(filter & FILT_UNREAD && flags & F_SEEN) && !(filter & FILT_STAR && !(flags & F_STAR)) && !(filter & FILT_ATTACH && !(flags & F_ATTACH));
}
enum { CATEGORIES = FILT_PEOPLE | FILT_NOTICES | FILT_NEWS };

// ── Order ───────────────────────────────────────────────────────
const char *subject_base(const char *s) {
    static const char *const RE[] = {"re", "fwd", "fw", "aw", "wg", "sv", "vs", "ref", "tr", "rv", "отв", "отн", "პასუხი", "გადაგზავნილი"};
    for (int round = 0; s && round < 8; round++) {
        while (*s == ' ') s++;
        const char *next = NULL;
        for (int i = 0; i < COUNT(RE) && !next; i++) {
            const char *p = s, *end = s + strnlen(s, 64), *r = RE[i], *re = r + strlen(r);
            bool same = true;
            while (same && r < re) same = p < end && cp_lower(utf8_next(&p, end)) == utf8_next(&r, re);
            if (!same) continue;
            if (*p == '[') { while (*p && *p != ']') p++; if (*p) p++; } // Re[2]:
            if (*p == ':') next = p + 1;
        }
        if (!next) break;
        s = next;
    }
    return s ? s : "";
}
static const char *sort_text(const Entry *L, int id) {
    const Email *e = m.em[id];
    if (!e) return "";
    if (L->q.sort == SORT_SUBJECT) return subject_base(e->subject);
    const Addrs *a = m.hot[id].bits & H_MINE && e->to.n ? &e->to : &e->from; // sent mail goes by whom it went to
    if (!a->n) return "";
    return person_name(a->v[0].email, a->v[0].name);
}
static inline bool by_text(const Entry *L) { return L->q.sort == SORT_SUBJECT || L->q.sort == SORT_SENDER; }

// The next four characters as a number; 0 where the text has ended
static u64 text_key(const char **sp) {
    const char *s = *sp;
    u64 k = 0;
    for (int i = 0; i < 4; i++) {
        u32 c = (u8)*s;
        if (c && c < 0x80) { s++; c = c >= 'A' && c <= 'Z' ? c + 32 : c; }
        else if (c) c = cp_lower(utf8_next(&s, s + 5)); // stops at the end of the text by itself
        k = k << 15 | (c ? MIN(c + 1, 0x7FFFu) : 0);
    }
    *sp = s;
    return k;
}
// The beginnings of subjects and names, 28 and 12 characters, side by side in
// memory; found out while the mail is indexed, so that sorting need not fetch
// a hundred thousand texts from all over
enum { AHEAD_SUBJECT = 7, AHEAD_SENDER = 3 };
typedef struct { u64 subject[AHEAD_SUBJECT], sender[AHEAD_SENDER]; u32 seen; } TextKeys; // seen: the generation of names it was made in
static TextKeys *text_keys;
static int n_text_keys;
static u32 names = 1;
static const TextKeys *keys_of(int id) {
    if (id >= n_text_keys) {
        int cap = MAX(m.cap_em, id + 1);
        text_keys = xrealloc(text_keys, (size_t)cap * sizeof *text_keys);
        memset(text_keys + n_text_keys, 0, (size_t)(cap - n_text_keys) * sizeof *text_keys);
        n_text_keys = cap;
    }
    TextKeys *t = &text_keys[id];
    if (t->seen == names) return t;
    t->seen = names;
    Entry by = {.q = {.sort = SORT_SUBJECT}};
    const char *s = sort_text(&by, id);
    for (int i = 0; i < AHEAD_SUBJECT; i++) t->subject[i] = text_key(&s);
    by.q.sort = SORT_SENDER;
    s = sort_text(&by, id);
    for (int i = 0; i < AHEAD_SENDER; i++) t->sender[i] = text_key(&s);
    return t;
}
void lists_text(int id, bool changed) { // its text is known, or new
    if (changed && id < n_text_keys) text_keys[id].seen = 0;
    if (!changed && m.em[id]) keys_of(id);
}
void lists_names(void) { names++; } // people are called differently now
static u64 text_level(const Entry *L, int id, int level, const char **rest) {
    int ahead = L->q.sort == SORT_SUBJECT ? AHEAD_SUBJECT : AHEAD_SENDER;
    if (level < ahead) { const TextKeys *t = keys_of(id); return L->q.sort == SORT_SUBJECT ? t->subject[level] : t->sender[level]; }
    if (level == ahead) { rest[id] = sort_text(L, id); for (int i = 0; i < ahead; i++) text_key(&rest[id]); }
    return text_key(&rest[id]);
}
static u64 key_of(const Entry *L, int rep, u32 date, u64 size, bool unread, bool pinned) {
    const u64 all = ~0ull >> 1;
    u64 k = 0;
    switch (L->q.sort) {
    case SORT_DATE: k = L->q.ascending ? date : all - date; break;
    case SORT_SIZE: k = L->q.ascending ? size : all - size; break;
    case SORT_UNREAD: k = unread != L->q.ascending ? 0 : 1; break;
    case SORT_SENDER:
    case SORT_SUBJECT: {
        k = text_level(L, rep, 0, NULL);
        k = L->q.ascending ? k : all - k;
        break;
    }
    }
    // Pinned ones come first, but a search shows what was found by its own merit
    return k | (pinned && !L->ast ? 0 : 1ull << 63);
}
static inline bool before(const Item *a, const Item *b) {
    if (a->key != b->key) return a->key < b->key;
    if (a->date != b->date) return a->date > b->date;
    return a->id > b->id;
}
static int item_cmp(const Entry *L, const Item *a, const Item *b) {
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    if (by_text(L)) {
        const char *s = sort_text(L, a->rep), *t = sort_text(L, b->rep), *se = s + strlen(s), *te = t + strlen(t);
        while (s < se && t < te) {
            u32 x = cp_lower(utf8_next(&s, se)), y = cp_lower(utf8_next(&t, te));
            if (x != y) return (x < y) == L->q.ascending ? -1 : 1;
        }
        if ((s < se) != (t < te)) return (t < te) == L->q.ascending ? -1 : 1;
    }
    return before(a, b) ? -1 : before(b, a);
}
// By key, then the newest, then the highest id. Radix sort, a byte at a time from
// the lowest; bytes that are the same everywhere cost nothing
static void items_sort(Item *v, int n, Item *tmp, bool dated) { // dated: they are in the order of time already, and stay so
    int first = dated ? 8 : 0;
    if (n < 48) {
        for (int k = 1; k < n; k++) {
            Item x = v[k];
            int j = k;
            while (j > 0 && before(&x, &v[j - 1])) { v[j] = v[j - 1]; j--; }
            v[j] = x;
        }
        return;
    }
    static u32 count[16][256];
    memset(count[first], 0, sizeof count[0] * (size_t)(16 - first));
    for (int i = 0; i < n; i++) {
        u64 low = (u64)~v[i].date << 32 | (u32)~v[i].id, high = v[i].key;
        for (int b = 0; b < 8; b++) count[8 + b][high >> (8 * b) & 255]++;
        for (int b = first; b < 8; b++) count[b][low >> (8 * b) & 255]++;
    }
    Item *from = v, *to = tmp;
    for (int b = first; b < 16; b++) {
        u32 *c = count[b], sum = 0;
        const Item *x = &from[0];
        u64 word = b < 8 ? (u64)~x->date << 32 | (u32)~x->id : x->key;
        if (c[word >> (8 * (b & 7)) & 255] == (u32)n) continue;
        for (int i = 0; i < 256; i++) { u32 k = c[i]; c[i] = sum; sum += k; }
        int shift = 8 * (b & 7);
        if (b < 4) for (int i = 0; i < n; i++) to[c[(u32)~from[i].id >> shift & 255]++] = from[i];
        else if (b < 8) for (int i = 0; i < n; i++) to[c[~from[i].date >> (shift - 32) & 255]++] = from[i];
        else for (int i = 0; i < n; i++) to[c[from[i].key >> shift & 255]++] = from[i];
        Item *t = from; from = to; to = t;
    }
    if (from != v) memcpy(v, from, (size_t)n * sizeof *v);
}
// Runs whose first characters are equal are sorted again by the next ones. rest[id]:
// where the text of an item goes on
static void items_deepen(const Entry *L, Item *v, int n, Item *tmp, const char **rest, int depth) {
    const u64 all = ~0ull >> 1, pin = 1ull << 63;
    for (int a = 0; a < n;) {
        int b = a + 1;
        while (b < n && v[b].key == v[a].key) b++;
        u64 k = v[a].key & all, same = v[a].key;
        if (!L->q.ascending) k = all - k;
        if (b - a > 1 && k & 0x7FFF && depth < 64) { // the last of the four was a character: there may be more
            for (int i = a; i < b; i++) {
                u64 t = text_level(L, v[i].rep, depth, rest);
                v[i].key = (same & pin) | (L->q.ascending ? t : all - t);
            }
            items_sort(v + a, b - a, tmp, true);
            items_deepen(L, v + a, b - a, tmp, rest, depth + 1);
            for (int i = a; i < b; i++) v[i].key = same;
        }
        a = b;
    }
}

// ── Building ────────────────────────────────────────────────────
static bool thread_item(const Entry *L, int t, Item *out) {
    const TNode *n = &m.th[t];
    if (!n->n || (L->q.account && n->account != L->q.account) || (L->q.filter && !flags_pass(L->q.filter, n->flags))) return false;
    const int *v = thread_ids(n);
    int rep = 0;
    u32 date = 0, cats = 0;
    u64 size = 0;
    for (int i = 0; i < n->n; i++) {
        if (!belongs(L, v[i])) continue;
        const Hot *h = &m.hot[v[i]];
        if (!rep || h->date >= date) { date = h->date; rep = v[i]; }
        cats |= (u32)category(h->flags);
        size += h->size;
    }
    if (!rep) return false;
    if (L->q.filter & CATEGORIES) {
        // One person in a conversation makes it one among people
        u32 cat = cats & FILT_PEOPLE ? FILT_PEOPLE : cats & FILT_NOTICES ? FILT_NOTICES : FILT_NEWS;
        if (!(L->q.filter & cat)) return false;
    }
    *out = (Item){key_of(L, rep, date, size, !(n->flags & F_SEEN), n->flags & F_PINNED), date, t, rep};
    return true;
}
static bool email_item(const Entry *L, int id, Item *out) {
    if (id >= m.n_em || !belongs(L, id)) return false;
    const Hot *h = &m.hot[id];
    if (!flags_pass(L->q.filter, h->flags)) return false;
    if (L->q.filter & CATEGORIES && !(L->q.filter & (u32)category(h->flags))) return false;
    u64 size = h->size;
    *out = (Item){key_of(L, id, h->date, size, !(h->flags & F_SEEN), h->flags & F_PINNED), h->date, id, id};
    return true;
}
static inline bool item_for(const Entry *L, int id, Item *out) { return L->q.threads ? thread_item(L, id, out) : email_item(L, id, out); }

static void ids_room(Entry *L, int n) {
    if (n <= L->cap_ids) return;
    int *was = L->ids, had = L->cap_ids;
    L->cap_ids = n + n / 4 + 64;
    L->ids = xmalloc((size_t)L->cap_ids * sizeof *L->ids);
    if (had) memcpy(L->ids, was, (size_t)had * sizeof *was);
    after_frame(free, was); // a view may be walking along it
}
static int ids_find(const int *v, int n, int id) { // sixteen at a time, which the compiler turns into a few instructions
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        int any = 0;
        for (int k = 0; k < 16; k++) any |= v[i + k] == id;
        if (any) break;
    }
    for (; i < n; i++) if (v[i] == id) return i;
    return -1;
}
static int item_place(const Entry *L, const Item *v, int n, const Item *x) {
    int lo = 0, hi = n;
    while (lo < hi) { int mid = (lo + hi) / 2; if (item_cmp(L, x, &v[mid]) < 0) hi = mid; else lo = mid + 1; }
    return lo;
}
static void ids_out(Entry *L) {
    ids_room(L, L->it.n);
    for (int i = 0; i < L->it.n; i++) L->ids[i] = L->it.v[i].id;
}
static void bits_grow(u64 **b, int *n, int want) {
    if (*n >= want) return;
    int have = (*n + 63) / 64, need = (want + 63) / 64 + 64;
    *b = xrealloc(*b, (size_t)need * sizeof **b);
    memset(*b + have, 0, (size_t)(need - have) * sizeof **b);
    *n = need * 64;
}
static void build(Entry *L) {
    if (L->ast) {
        bits_grow(&L->hits, &L->n_hits, m.n_em);
        L->behind = !search_run(L->ast, L->hits);
    }
    L->it.n = 0;
    L->day = today();
    Item x;
    int n = L->q.threads ? m.n_th : m.n_em;
    vec_room(&L->it, 1);
    for (int i = 1; i < n; i++) if (item_for(L, i, &x)) vec_push(&L->it, x);
    Item *tmp = xmalloc((size_t)L->it.n * sizeof *tmp);
    items_sort(L->it.v, L->it.n, tmp, false);
    if (by_text(L)) {
        const char **rest = xmalloc((size_t)MAX(m.n_em, 1) * sizeof *rest);
        items_deepen(L, L->it.v, L->it.n, tmp, rest, 1);
        free(rest);
    }
    free(tmp);
    ids_out(L);
    L->epoch = m.epoch;
    L->journal = m.journal.n;
}
static void follow(Entry *L) {
    static u32 *mark; static int n_mark; static u32 stamp;
    if (L->epoch != m.epoch || L->day != today() || (L->behind && !search_behind())) { build(L); return; }
    int from = L->journal, n_new = 0;
    if (from == m.journal.n) return;
    int span = MAX(m.n_em, m.n_th);
    if (span > n_mark) {
        int cap = span + span / 2 + 64;
        mark = xrealloc(mark, (size_t)cap * sizeof *mark);
        memset(mark + n_mark, 0, (size_t)(cap - n_mark) * sizeof *mark);
        n_mark = cap;
    }
    if (!++stamp) { memset(mark, 0, (size_t)n_mark * sizeof *mark); stamp = 1; }
    if (L->ast) bits_grow(&L->hits, &L->n_hits, m.n_em);
    Ints dirty = {0};
    for (int i = from; i < m.journal.n; i++) {
        int j = m.journal.v[i];
        if (j > 0 && L->ast) {
            u64 b = 1ull << (j & 63);
            if (email_live(j) && search_one(L->ast, j)) L->hits[j >> 6] |= b; else L->hits[j >> 6] &= ~b;
        }
        int id = !L->q.threads ? MAX(j, 0) : j < 0 ? -j : m.hot[j].thread;
        if (id && mark[id] != stamp) { mark[id] = stamp; vec_push(&dirty, id); }
    }
    L->journal = m.journal.n;
    // Take the changed ones out, then put each where it belongs now
    if (dirty.n <= 6) {
        for (int i = 0; i < dirty.n; i++) {
            int at = ids_find(L->ids, L->it.n, dirty.v[i]);
            if (at < 0) continue;
            memmove(L->ids + at, L->ids + at + 1, (size_t)(L->it.n - at - 1) * sizeof *L->ids);
            vec_del(&L->it, at);
        }
    } else {
        int k = 0;
        for (int i = 0; i < L->it.n; i++) {
            L->it.v[k] = L->it.v[i];
            k += mark[L->it.v[i].id] != stamp;
        }
        L->it.n = k;
    }
    Item *add = xmalloc((size_t)MAX(dirty.n, 1) * sizeof *add);
    for (int i = 0; i < dirty.n; i++) n_new += item_for(L, dirty.v[i], &add[n_new]);
    for (int i = 1; i < n_new; i++) {
        Item x = add[i];
        int at = item_place(L, add, i, &x);
        memmove(add + at + 1, add + at, (size_t)(i - at) * sizeof *add);
        add[at] = x;
    }
    vec_room(&L->it, n_new);
    if (dirty.n <= 6) {
        ids_room(L, L->it.n + n_new);
        for (int i = 0; i < n_new; i++) {
            int at = item_place(L, L->it.v, L->it.n, &add[i]);
            memmove(L->it.v + at + 1, L->it.v + at, (size_t)(L->it.n - at) * sizeof(Item));
            memmove(L->ids + at + 1, L->ids + at, (size_t)(L->it.n - at) * sizeof *L->ids);
            L->it.v[at] = add[i];
            L->ids[at] = add[i].id;
            L->it.n++;
        }
    } else {
        int end = L->it.n;
        L->it.n += n_new;
        for (int i = n_new; i-- > 0;) {
            int at = item_place(L, L->it.v, end, &add[i]);
            memmove(L->it.v + at + i + 1, L->it.v + at, (size_t)(end - at) * sizeof(Item));
            L->it.v[at + i] = add[i];
            end = at;
        }
        ids_out(L);
    }
    free(add);
    vec_free(&dirty);
}

// ── The cache ───────────────────────────────────────────────────
static void drop(Entry *L) {
    if (!L->used) return;
    if (L->timer) loop_cancel(L->timer);
    search_free(L->ast);
    free(L->search); free(L->hits); free(L->server); free(L->blind); after_frame(free, L->ids);
    vec_free(&L->answers); vec_free(&L->look);
    vec_free(&L->it);
    if (view_entry == L) view_entry = NULL;
    *L = (Entry){0};
}
void smart_forget(void);
void lists_reset(void) {
    for (int i = 0; i < MAX_ENTRIES; i++) drop(&entries[i]);
    view_stamp++;
    smart_forget();
    free(text_keys);
    text_keys = NULL;
    n_text_keys = 0;
}
void lists_drop_search(void) { for (int i = 0; i < MAX_ENTRIES; i++) if (entries[i].ast) drop(&entries[i]); }

// The server looks too, once the typing rests
static u64 who_is_online(void) {
    u64 h = 1;
    for (int i = 0; i < m.accounts.n; i++) if (m.accounts.v[i]->state == ACC_OK) h = h * 31 + (u64)m.accounts.v[i]->id;
    return mail_online() ? h : 0;
}
static bool waits(const Entry *L) { // for a server. One whose account is gone says nothing any more
    for (int i = 0; i < L->answers.n; i++) if (L->answers.v[i].end == SEARCH_GOES_ON && account_of(L->answers.v[i].account)) return true;
    return false;
}
static bool missed(const Entry *L) { for (int i = 0; i < L->answers.n; i++) if (L->answers.v[i].end == SEARCH_OFFLINE || L->answers.v[i].end == SEARCH_FAILED) return true; return false; }
static void ask_server(void *user) {
    Entry *L = user;
    L->timer = 0;
    L->token = ++next_token;
    L->cut = L->unseen = false;
    L->online = who_is_online();
    L->answers.n = L->look.n = L->look_at = L->looking = 0;
    for (int i = 0; i < m.accounts.n; i++)
        if (!L->q.account || m.accounts.v[i]->id == L->q.account) vec_push(&L->answers, ((Answer){m.accounts.v[i]->id, m.n_em, mail_online() ? SEARCH_GOES_ON : SEARCH_OFFLINE}));
    for (int i = 0; i < L->answers.n && mail_online(); i++) engine_search(L->answers.v[i].account, L->search, L->token); // may answer at once
    touch(CH_SEARCH);
}
static void ask_again(Entry *L) { // it is shown, and was not finished: another one came in between, or there was no connection and now there is one
    if (!asks(L) || L->timer || waits(L) || !(L->cut || (missed(L) && mail_online() && L->online != who_is_online()))) return;
    for (int i = 0; i < MAX_ENTRIES; i++) if (entries[i].used && &entries[i] != L && waits(&entries[i])) return; // or the two would cut each other short for ever. It says when it is over
    L->timer = loop_timer(0.35, ask_server, L);
}
static Entry *entry_of(int token) { for (int i = 0; token && i < MAX_ENTRIES; i++) if (entries[i].used && entries[i].token == token) return &entries[i]; return NULL; }
static void look_on(Entry *L);
static void looked(int email, bool ok, void *user) {
    Entry *L = entry_of((int)(intptr_t)user);
    if (email_live(email)) email_end(m.em[email], false); // the lists look at it again
    touch(CH_SEARCH | CH_EMAILS);
    if (!L) return;
    L->looking = MAX(L->looking - 1, 0);
    L->unseen |= !ok && email_live(email);
    if (!ok && !mail_online()) L->look_at = L->look.n;
    look_on(L);
}
static void look_on(Entry *L) { // a few at a time, the newest first, and only while it is looked at
    enum { AT_ONCE = 6 };
    while (L == view_entry && L->looking < AT_ONCE && L->look_at < L->look.n) {
        const int id = L->look.v[L->look_at++];
        if (!email_live(id) || text_here(m.em[id]) || search_is(L->ast, id, true) != IS_LOOK) continue;
        L->looking++;
        mail_when_here(id, looked, (void *)(intptr_t)L->token);
    }
}
void model_search_result(int token, int account, const char *const *jids, int n, SearchEnd end) {
    Entry *L = entry_of(token);
    if (!L) { touch(CH_SEARCH); return; } // another one may wait for the end of it
    bits_grow(&L->server, &L->n_server, m.n_em);
    bits_grow(&L->blind, &L->n_blind, m.n_em);
    for (int k = 0; k < n; k++) {
        Email *e = model_find(account, jids[k]);
        if (!e || !email_live(e->id)) continue;
        const u64 b = 1ull << (e->id & 63);
        L->server[e->id >> 6] |= b;
        if (text_here(e)) continue;
        L->blind[e->id >> 6] |= b;
        if (search_is(L->ast, e->id, true) == IS_LOOK) vec_push(&L->look, e->id);
    }
    for (int i = 0; end && i < L->answers.n; i++) if (L->answers.v[i].account == account) L->answers.v[i].end = end;
    L->cut |= end == SEARCH_CUT;
    if (n || (end && L->kinds & SEARCH_NEGATES)) L->epoch = 0; // build again
    touch(CH_SEARCH | CH_EMAILS);
    look_on(L);
}
static SearchPart part_of(const Entry *L) {
    int off = 0, failed = 0, most = 0;
    for (int i = 0; i < L->answers.n; i++) {
        const SearchEnd end = L->answers.v[i].end;
        off += end == SEARCH_OFFLINE, failed += end == SEARCH_FAILED, most += end == SEARCH_MOST;
    }
    if (off + failed) return off + failed < L->answers.n ? PART_SOME : off ? PART_HERE : PART_FAILED;
    return L->unseen ? PART_UNSEEN : !most ? PART_NONE : L->kinds & SEARCH_WIDE ? PART_LOOKED : PART_MOST;
}
static Entry *entry_for(const Query *q) {
    static double clock;
    const char *s = q->search ? q->search : "";
    while (*s == ' ') s++;
    Entry *old = &entries[0];
    clock++;
    for (int i = 0; i < MAX_ENTRIES; i++) {
        Entry *L = &entries[i];
        const Query *o = &L->q;
        if (L->used && o->box == q->box && o->account == q->account && o->sort == q->sort && o->ascending == q->ascending && o->threads == q->threads &&
            o->filter == q->filter && o->label == q->label && !strcmp(o->search, s)) { L->at = clock; follow(L); return L; }
        if (L->at < old->at) old = L;
    }
    drop(old);
    Entry *L = old;
    L->used = true;
    L->at = clock;
    L->q = *q;
    const char *saved = q->box <= SMART_SAVED ? saved_query(q->box) : NULL;
    size_t n = strlen(s) + (saved ? strlen(saved) : 0) + 16;
    // One allocation: the query as asked, then what is searched for
    L->search = xmalloc(n + strlen(s) + 1);
    if (saved && *s) snprintf(L->search, n, "(%s) (%s)", saved, s);
    else snprintf(L->search, n, "%s", saved ? saved : s);
    L->q.search = strcpy(L->search + strlen(L->search) + 1, s);
    L->ast = search_parse(L->search);
    L->hidden_too = L->ast && search_hidden_too(L->ast);
    L->kinds = search_kinds(L->ast);
    build(L);
    if (asks(L)) L->timer = loop_timer(0.35, ask_server, L);
    return L;
}

// How many of a mailbox's emails are here
static int box_have(int box) {
    static u64 version; static int *have; static int n;
    if (version != m.version || n != m.n_box) {
        version = m.version;
        n = m.n_box;
        have = xrealloc(have, (size_t)(n + 1) * sizeof *have);
        memset(have, 0, (size_t)(n + 1) * sizeof *have);
        for (int i = 1; i < m.n_em; i++) {
            const Hot *h = &m.hot[i];
            if (!(h->bits & H_LIVE)) continue;
            if (h->nbox <= 2) { have[h->box[0]] += h->nbox > 0; have[h->box[1]] += h->nbox > 1; }
            else for (int k = 0; k < m.em[i]->boxes.n; k++) if (box_get(m.em[i]->boxes.v[k])) have[m.em[i]->boxes.v[k]]++;
        }
    }
    return box > 0 && box < n ? have[box] : 0;
}
static int missing(Mailbox *b) {
    const int n = MAX(b->total - box_have(b->id), 0);
    b->odd = MIN(b->odd, n);
    return n - b->odd;
}
bool box_unfetched(int id) { Mailbox *b = box_get(id); return b && missing(b); }
int mail_missing(int box) { Mailbox *b = m.demo ? NULL : box_get(box); return b ? missing(b) : 0; }
void model_nothing_older(int account, const char *jid) { // the server may count otherwise, or a letter is not shown. Else the list would ask for it in each frame, and nobody would rest again
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->account == account && (!jid || str_eq(m.box[i]->jid, jid))) m.box[i]->odd = MAX(m.box[i]->total - box_have(i), 0);
    touch(CH_BOXES | CH_EMAILS);
}
static bool more(const Query *q) {
    if (m.demo || (q->search && *q->search)) return false;
    if (q->box > 0) return box_unfetched(q->box);
    for (int i = 1; i < m.n_box; i++) {
        Mailbox *b = m.box[i];
        if (!b || (q->account && b->account != q->account) || (q->box == SMART_ALL_INBOXES && b->role != ROLE_INBOX)) continue;
        if (missing(b)) return true;
    }
    return false;
}
List mail_list(const Query *q) {
    Entry *L = entry_for(q);
    if (view_entry != L) {
        view_entry = L; view_stamp++;
        const Mailbox *b = q->box > 0 ? box_get(q->box) : NULL;
        if (!m.demo) engine_watch(b ? b->account : 0);
    }
    ask_again(L);
    look_on(L);
    const bool searching = L->behind || L->timer || waits(L) || L->cut || L->looking || L->look_at < L->look.n;
    const bool further = more(q);
    SearchPart part = searching ? PART_NONE : part_of(L);
    if (L->ast && !asks(L) && !m.demo && (further || L->kinds & SEARCH_TEXT)) part = PART_HERE; // a saved one: the server is not asked
    return (List){L->ids, L->it.n, searching, further, part};
}
bool mail_list_row(int i, i64 *date, bool *pinned) {
    const Entry *L = view_entry;
    if (!L || i < 0 || i >= L->it.n) return false;
    const Item *x = &L->it.v[i];
    *date = x->date;
    *pinned = (L->q.threads ? m.th[x->id].flags : m.hot[x->id].flags) & F_PINNED;
    return true;
}
int list_count(const Query *q) { return entry_for(q)->it.n; }
int list_ids(const Query *q, const int **ids) { Entry *L = entry_for(q); *ids = L->ids; return L->it.n; }
bool mail_list_more(const Query *q) {
    if (m.demo) return false;
    if (q->box > 0) {
        Mailbox *b = box_get(q->box);
        const Account *a = b ? account_of(b->account) : NULL;
        const bool asks_ = a && a->state == ACC_OK && box_ready(b) && more(q);
        if (asks_) engine_older(b->account, b->jid);
        return asks_;
    }
    bool any = false;
    for (int i = 0; i < m.accounts.n; i++) {
        int a = m.accounts.v[i]->id;
        if ((q->account && q->account != a) || m.accounts.v[i]->state != ACC_OK || !more(&(Query){.box = q->box, .account = a})) continue;
        Mailbox *in = q->box == SMART_ALL_INBOXES ? box_role(a, ROLE_INBOX) : NULL;
        engine_older(a, in ? in->jid : NULL);
        any = true;
    }
    return any;
}

// ── What the list in view says about a thread ───────────────────
u64 list_stamp(void) { return view_stamp; }
bool list_shows(int id) { return view_entry && belongs(view_entry, id); }
void list_unread(const Query *q, Ints *out) {
    const Entry *L = entry_for(q);
    for (int i = 0; i < L->it.n; i++) {
        const int id = L->it.v[i].id, *v = L->q.threads ? thread_ids(&m.th[id]) : &id;
        for (int k = 0, n = L->q.threads ? m.th[id].n : 1; k < n; k++) if (!(m.hot[v[k]].flags & (F_SEEN | F_DRAFT)) && belongs(L, v[k])) vec_push(out, v[k]);
    }
}
bool list_threads(void) { return !view_entry || view_entry->q.threads; }
bool list_hidden_too(void) {
    if (!view_entry) return false;
    Mailbox *b = box_get(view_entry->q.box);
    return view_entry->hidden_too || (b && ROLE_BIT(b->role) & HIDDEN_ROLES);
}

// Unread in the smart mailboxes, kept up with every change
static int smart_n[8];
static i64 smart_day;
static bool smart_known;
static void smart_add(const Hot *h, int by) {
    if (!(h->bits & H_LIVE) || h->flags & (F_SEEN | F_DRAFT) || hidden_away(h->roles)) return;
    smart_n[-SMART_ALL_INBOXES] += h->roles & ROLE_BIT(ROLE_INBOX) ? by : 0;
    smart_n[-SMART_UNREAD] += by;
    smart_n[-SMART_STARRED] += h->flags & F_STAR ? by : 0;
    smart_n[-SMART_ATTACHMENTS] += h->flags & F_ATTACH ? by : 0;
    smart_n[-SMART_TODAY] += h->date >= smart_day && !(h->roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_SNOOZED) | ROLE_BIT(ROLE_SCHEDULED))) ? by : 0;
    smart_n[-SMART_ALL_MAIL] += by;
}
void smart_track(int id, int by) { if (smart_known) smart_add(&m.hot[id], by); }
void smart_forget(void) { smart_known = false; }
int smart_unread(int smart) {
    if (smart <= SMART_SAVED) {
        Query q = {.box = smart, .filter = FILT_UNREAD};
        return list_count(&q);
    }
    if (smart > -1 || smart < SMART_ALL_MAIL) return 0;
    i64 day = today();
    if (!smart_known || smart_day != day) {
        smart_known = true;
        smart_day = day;
        memset(smart_n, 0, sizeof smart_n);
        for (int i = 1; i < m.n_em; i++) smart_add(&m.hot[i], 1);
    }
    return smart_n[-smart];
}
