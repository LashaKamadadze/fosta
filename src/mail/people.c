// People: contacts, who was written to and how often, and addresses as text.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/pim.h"
#include <errno.h>
#include <sys/stat.h>
#include <math.h>
#include "base/loop.h"
#include <pthread.h>
#include <unistd.h>

// ── Addresses ───────────────────────────────────────────────────
void addrs_free(Addrs *a) {
    for (int i = 0; i < a->n; i++) { free(a->v[i].name); free(a->v[i].email); }
    vec_free(a);
}
void addrs_copy(Addrs *to, const Addrs *from) {
    if (to == from) return;
    addrs_free(to);
    for (int i = 0; i < from->n; i++) addr_push(to, from->v[i].name, from->v[i].email);
}
void addr_push(Addrs *a, const char *name, const char *email) {
    vec_push(a, ((Addr){name && *name ? str_line(xstrdup(name)) : NULL, str_line(xstrdup(email))}));
}
static bool unseen(u32 c) { return c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF; }
bool addr_valid(const char *s) {
    if (!s) return false;
    size_t n = strlen(s);
    const char *at = strrchr(s, '@');
    if (!at || at == s || n > 254 || at - s > 64) return false;
    bool quoted = *s == '"' && at - s > 2 && at[-1] == '"';
    for (const char *p = s; p < at; p++) {
        if ((u8)*p < ' ' || *p == 127) return false;
        if (!quoted && (strchr(" ()<>[]:;@\\,\"", *p) || (*p == '.' && (p == s || p + 1 == at || p[1] == '.')))) return false;
    }
    const char *host = at + 1;
    if (*host == '[') return s[n - 1] == ']' && n - (size_t)(host - s) > 3;
    for (const char *p = s, *end = s + n; p < end;) { const u32 c = utf8_next(&p, end); if (c >= 0x80 && (cp_is_space(c) || (unseen(c) && c != 0x200C && c != 0x200D) || cp_turns(c))) return false; } // the two join letters in some alphabets
    int labels = 0;
    for (const char *p = host; *p;) {
        size_t len = strcspn(p, ".");
        if (!len || len > 63 || *p == '-' || p[len - 1] == '-') return false;
        for (size_t i = 0; i < len; i++) {
            char c = p[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || (u8)c >= 0x80)) return false;
        }
        labels++;
        p += len;
        if (*p == '.' && !*++p) return false;
    }
    return labels >= 2;
}
static void trim(Buf *b) {
    while (b->n && (b->p[b->n - 1] == ' ' || b->p[b->n - 1] == '\t')) b->p[--b->n] = 0;
    size_t i = 0;
    while (i < b->n && (b->p[i] == ' ' || b->p[i] == '\t')) i++;
    if (i) buf_drop(b, i);
}
// What is being read of one address. In mask stands a 1 for each byte of word that stood in quotes: neither @ nor blank means anything there
typedef struct { Buf word, mask, angle, comment; bool quoted, had_angle; } Item;
static void item_put(Item *t, char c, bool quoted) { buf_ch(&t->word, c); buf_ch(&t->mask, quoted ? 1 : 2); }
static bool item_at(const Item *t, size_t from, size_t to) { // an @ that means an address
    for (const char *p = t->word.p + from, *end = t->word.p + to; p && p < end && (p = memchr(p, '@', (size_t)(end - p))); p++) if (t->mask.p[p - t->word.p] == 2) return true;
    return false;
}
static void item_trim(Item *t) {
    size_t i = 0;
    while (t->word.n && strchr(" \t", t->word.p[t->word.n - 1])) t->word.p[--t->word.n] = 0;
    while (i < t->word.n && strchr(" \t", t->word.p[i])) i++;
    if (i) buf_drop(&t->word, i), buf_drop(&t->mask, i);
}
static int mail_push(Addrs *out, const char *name, const char *s, size_t n, bool typed) { // without what nobody sees: a letter to "post.example" and a blank of no width goes nowhere (661)
    Buf b = {0};
    for (const char *end = s + n, *was; (was = s) < end;) {
        const u32 c = utf8_next(&s, end);
        if (!typed || !(unseen(c) || cp_turns(c))) buf_add(&b, was, (size_t)(s - was));
    }
    if (b.n) addr_push(out, name && !str_ieq(name, b.p) ? name : NULL, b.p);
    const int one = b.n > 0;
    buf_free(&b);
    return one;
}
static int words_push(const Item *t, Addrs *out) { // no < in it: each word with an @ is an address, and what stands behind the last of them somebody whose address is still missing
    const char *w = t->word.p;
    size_t rest = 0;
    int n = 0;
    for (size_t i = 0, e; i < t->word.n; i = e + 1) {
        for (e = i; e < t->word.n && !(w[e] == ' ' && t->mask.p[e] == 2); e++) {}
        if (item_at(t, i, e)) n += mail_push(out, t->comment.n && !n && e == t->word.n ? t->comment.p : NULL, w + i, e - i, true), rest = e + 1;
    }
    while (rest < t->word.n && w[rest] == ' ') rest++;
    return rest < t->word.n ? n + mail_push(out, NULL, w + rest, t->word.n - rest, true) : n;
}
// RFC 5322 as people and programs really write it: quotes, comments, groups,
// "Last, First <a@b>" without quotes, semicolons between addresses. typed: by a person, see addrs_read
static int addrs_from(const char *s, Addrs *out, bool typed) {
    Item t = {0};
    int added = 0;
    if (!s) return 0;
    for (;; s++) {
        char c = *s;
        if (c == '"') { // a quoted string
            const char *from = s;
            for (s++; *s && *s != '"'; s++) if (*s == '\\' && s[1]) s++;
            const bool local = *s && s[1] == '@' && (!t.word.n || t.word.p[t.word.n - 1] == ' '); // "john doe"@x.ge: they belong to the address
            for (const char *p = local ? from : from + 1; p < s + local; p++) { if (!local && *p == '\\' && p + 1 < s) p++; if (*p != '\r' && *p != '\n') item_put(&t, *p, true); }
            t.quoted |= !local;
            if (!*s) s--;
            continue;
        }
        if (c == '(') {
            int deep = 1;
            for (s++; *s && deep; s++) {
                if (*s == '\\' && s[1]) s++;
                else if (*s == '(') deep++;
                else if (*s == ')' && !--deep) break;
                buf_ch(&t.comment, *s);
            }
            if (!*s) s--;
            continue;
        }
        if (c == '<') {
            t.angle.n = 0;
            t.had_angle = true;
            bool in = false; // quotes, where > and a blank mean nothing
            for (s++; *s && (in || (*s != '>' && *s != ',')); s++) {
                if (*s == '"') in = !in;
                if (in && *s == '\\' && s[1]) buf_ch(&t.angle, *s++);
                if (in ? *s != '\r' && *s != '\n' : *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') buf_ch(&t.angle, *s);
            }
            if (*s != '>') s--;
            // A source route: <@a,@b:c@d>
            const char *colon = t.angle.n && t.angle.p[0] == '@' ? strchr(t.angle.p, ':') : NULL;
            if (colon) buf_drop(&t.angle, (size_t)(colon - t.angle.p) + 1);
            continue;
        }
        // "Friends: ana@x.ge, nino@x.ge;" — the name of a group is no address
        if (c == ':' && !t.had_angle && !item_at(&t, 0, t.word.n)) { t.word.n = t.mask.n = 0; if (t.word.p) t.word.p[0] = 0; t.quoted = false; continue; }
        const bool line = typed && (c == '\n' || c == '\r');
        if (c && c != ',' && c != ';' && !line) {
            const char *next = s;
            if (typed && (u8)c >= 0x80 && cp_is_space(utf8_next(&next, s + strnlen(s, 4)))) { item_put(&t, ' ', false); s = next - 1; continue; }
            item_put(&t, c == '\r' || c == '\n' || c == '\t' ? ' ' : c, false);
            continue;
        }
        // The end of one address; or a comma in "Beridze, Nino <nino@x.ge>"
        item_trim(&t); trim(&t.comment);
        if (c == ',' && !t.had_angle && !t.quoted && t.word.n && !item_at(&t, 0, t.word.n)) {
            const char *stop = s + 1 + strcspn(s + 1, typed ? ",;<@\"\r\n" : ",;<@\"");
            if (*stop == '<') { item_put(&t, ',', false); continue; }
        }
        if (typed && !t.had_angle) added += t.word.n ? words_push(&t, out) : 0;
        else {
            const char *mail = t.had_angle ? (t.angle.n ? t.angle.p : "") : t.word.n ? t.word.p : "", *name = t.had_angle ? (t.word.n ? t.word.p : NULL) : NULL;
            if (!name && t.comment.n) name = t.comment.p; // nino@x.ge (Nino Beridze)
            if (name == t.word.p && name && *name == '\'' && t.word.n > 2 && t.word.p[t.word.n - 1] == '\'') { t.word.p[t.word.n - 1] = 0; name++; }
            char *swapped = NULL;
            const char *comma = name && !t.quoted ? strstr(name, ", ") : NULL;
            if (comma && !strchr(comma + 1, ',')) { // Beridze, Nino
                Buf b = {0};
                buf_fmt(&b, "%s %.*s", comma + 2, (int)(comma - name), name);
                swapped = b.p;
            }
            if (str_istarts(mail, "mailto:")) mail += 7;
            if (*mail) added += mail_push(out, swapped ? swapped : name, mail, strlen(mail), typed);
            free(swapped);
        }
        t.word.n = t.mask.n = t.angle.n = t.comment.n = 0;
        if (t.word.p) t.word.p[0] = 0;
        t.quoted = t.had_angle = false;
        if (!c) break;
    }
    buf_free(&t.word); buf_free(&t.mask); buf_free(&t.angle); buf_free(&t.comment);
    return added;
}
int addrs_parse(const char *s, Addrs *out) { return addrs_from(s, out, false); }
int addrs_read(const char *s, Addrs *out) { return addrs_from(s, out, true); }
void addrs_format(const Addrs *a, bool short_, Buf *out) {
    if (!out->p) buf_str(out, "");
    for (int i = 0; i < a->n; i++) {
        const char *name = a->v[i].name, *email = a->v[i].email ? a->v[i].email : "";
        if (i) buf_str(out, ", ");
        if (short_) { buf_str(out, person_name(email, name)); continue; }
        if (!name || !*name) { buf_str(out, email); continue; }
        if (strpbrk(name, "()<>[]:;@\\,.\"")) {
            buf_ch(out, '"');
            for (const char *s = name; *s; s++) { if (*s == '"' || *s == '\\') buf_ch(out, '\\'); buf_ch(out, *s); }
            buf_ch(out, '"');
        } else buf_str(out, name);
        buf_fmt(out, " <%s>", email);
    }
}

static u32 upper(u32 c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c == 0xDF || c == 0xFF || c == 0x131) return c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) || (c >= 0x430 && c <= 0x44F)) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1E00 && c <= 0x1EFF)) return c & ~1u;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c : c - 1;
    if (c >= 0x561 && c <= 0x586) return c - 48; // Armenian; Georgian has no capitals in running text
    return c;
}
static bool is_letter(u32 c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && cp_is_word(c) && c < 0x1F000 && !(c >= 0x2070 && c < 0x2C00)); }
void addr_letters(const Addr *a, char out[12]) {
    const char *name = a && a->name ? a->name : "";
    char given[256];
    if (a && a->email && *a->email) name = person_name(a->email, a->name);
    // Leave out what stands in brackets: "Ana (Studio)"
    int n = 0, deep = 0;
    for (const char *s = name; *s && n < (int)sizeof given - 1; s++) {
        if (strchr("([{<", *s)) deep++;
        if (!deep) given[n++] = *s;
        if (strchr(")]}>", *s) && deep) deep--;
    }
    given[n] = 0;
    char *at = strchr(given, '@');
    if (at) *at = 0;
    u32 first = 0, last = 0;
    int words = 0;
    const char *end = given + strlen(given);
    bool in = false;
    for (const char *s = given; s < end;) {
        const char *start = s;
        u32 c = utf8_next(&s, end);
        if (!is_letter(c)) { if (c != '\'' && c != 0x2019) in = false; continue; }
        if (in) continue;
        in = true;
        // "Dr. Nino Beridze", "Nino Beridze Jr."
        const char *e = start;
        while (e < end && *e != ' ') e++;
        if (e > start && e[-1] == '.' && e - start > 2 && e - start < 6) { s = e; in = false; continue; }
        if (c >= '0' && c <= '9' && words) continue;
        if (!words++) first = c;
        last = c;
        if (c >= 0x2E80 && c < 0x20000 && !(c >= 0xA000 && c < 0xF900)) { words = 1; break; } // one character says enough
    }
    if (!first) { snprintf(out, 12, "?"); return; }
    int k = utf8_put(out, upper(first));
    if (words > 1) k += utf8_put(out + k, upper(last));
    out[k] = 0;
}

// ── Contacts ────────────────────────────────────────────────────
static Contact **contact; // by id
static int n_contact, cap_contact;
static Ints by_name;
static Dict by_email, email_more, by_cjid; // email_more: the addresses that more than one has
static bool contacts_dirty;
// What all of them are asked again and again, by id: sorting, and finding with every letter typed. Made anew only for those who are different now, for there may be 50,000
typedef struct { char *name; size_t words; u64 since; bool turned, unsaid; } Ready; // name: as it is shown, in small letters. since: the contacts_stamp of the last time that he was different. words: see words_update; 0: he is not in there
static Ready *ready;
static Ints turned, unsaid; // whose name is no longer right, and whose words
static void contact_turned(int id);

static void fields_free(void *v) {
    struct { Field *v; int n, cap; } *f = v;
    for (int i = 0; i < f->n; i++) { free(f->v[i].label); free(f->v[i].value); }
    vec_free(f);
}
static bool photo_same(const Image *a, const Image *b) {
    if (!a || !b || a->id == b->id) return !a == !b;
    return a->w == b->w && a->h == b->h && !memcmp(a->px, b->px, (size_t)a->w * (size_t)a->h * sizeof *a->px);
}
static bool photo_like(const Image *a, const Image *b) { // the same one, though the server has given it back as a file of its own making
    if (!a || !b || photo_same(a, b)) return !a == !b;
    if (a->w != b->w || a->h != b->h) return false;
    u64 off = 0, n = 0;
    for (size_t i = 0; i < (size_t)a->w * (size_t)a->h; i += 7, n += 3) for (int s = 0; s < 24; s += 8) off += (u64)abs((int)(a->px[i] >> s & 255) - (int)(b->px[i] >> s & 255));
    return off <= n * 8;
}
static bool photo_has(const Image *im) { return __atomic_load_n(&im->file, __ATOMIC_ACQUIRE) != NULL; }
static void photo_encode(Image *im) { // takes 12 ms for one of 640 px: once, and it stays with the photo, for Redo and for an export
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER; // an export and a Redo may both want it
    pthread_mutex_lock(&one);
    if (photo_has(im)) { pthread_mutex_unlock(&one); return; }
    Buf b = {0};
    if (im->opaque) jpeg_encode(im->px, im->w, im->h, im->w, 92, &b); else png_encode(im->px, im->w, im->h, im->w, &b);
    im->file_n = b.n;
    __atomic_store_n(&im->file, (u8 *)b.p, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&one);
}
extern __typeof(photo_bare) photo_bare __attribute__((weak)); // single tests go without
static void photo_file(Image *im, int of, int account, int book, Buf *out) { // what goes to the server: the very file that came from there or another one, else ours
    Buf file = {0}, bare = {0};
    char own[16];
    snprintf(own, sizeof own, "%d/", account); // jmap_photo_name begins with it. This very contact had it there, and Undo gives it back as it was: nothing new is given away with that. Another one may lie in a book that others read, and so may this one by now
    const AddressBook *in = book_get(book);
    const Account *a = account_get(account);
    const bool mine = in && !in->shared && a && !a->parent;
    if (engine_photo(im, &file)) { // one that came with a card from somewhere else may say where it was taken, as any photo
        if (!photo_bare || (mine && im->of == of && im->kept && str_starts(im->kept, own))) buf_add(out, file.p, file.n); else if (photo_bare(file.p, file.n, &bare) > PHOTO_NONE) buf_add(out, bare.p, bare.n);
    }
    buf_free(&file), buf_free(&bare);
    if (out->n) return;
    photo_encode(im);
    buf_add(out, im->file, im->file_n);
}
static void contact_free(void *p) {
    Contact *c = p;
    free(c->jid); free(c->name); free(c->company); free(c->title); free(c->nickname); free(c->notes);
    fields_free(&c->emails); fields_free(&c->phones); fields_free(&c->addresses); fields_free(&c->links);
    vec_free(&c->members);
    free(c->card); free(c->went); free(c->left);
    if (c->photo) image_free(c->photo);
    free(c);
}
static void fields_copy(void *to, const void *from) {
    struct { Field *v; int n, cap; } *t = to;
    const struct { Field *v; int n, cap; } *f = from;
    memset(t, 0, sizeof *t);
    for (int i = 0; i < f->n; i++) vec_push(t, ((Field){xstrdup(f->v[i].label), xstrdup(f->v[i].value)}));
}
static void *contact_copy(const void *p) {
    const Contact *c = p;
    Contact *n = xmalloc(sizeof *n);
    *n = *c;
    n->jid = xstrdup(c->jid); n->name = xstrdup(c->name); n->company = xstrdup(c->company); n->title = xstrdup(c->title);
    n->nickname = xstrdup(c->nickname); n->notes = xstrdup(c->notes);
    fields_copy(&n->emails, &c->emails); fields_copy(&n->phones, &c->phones);
    fields_copy(&n->addresses, &c->addresses); fields_copy(&n->links, &c->links);
    memset(&n->members, 0, sizeof n->members);
    for (int i = 0; i < c->members.n; i++) vec_push(&n->members, c->members.v[i]);
    n->photo = image_hold(c->photo);
    n->card = c->card ? xstrdup(c->card) : NULL, n->went = n->left = NULL;
    return n;
}
static void contacts_changed(void) {
    contacts_dirty = true;
    lists_names();
    journal_all(); // lists sorted by sender, searches for names
    touch(CH_CONTACTS);
}
static void contact_place(int id) {
    if (id >= cap_contact) {
        int cap = MAX(cap_contact * 2, id + 32);
        contact = xrealloc(contact, (size_t)cap * sizeof *contact);
        memset(contact + cap_contact, 0, (size_t)(cap - cap_contact) * sizeof *contact);
        ready = xrealloc(ready, (size_t)cap * sizeof *ready);
        memset(ready + cap_contact, 0, (size_t)(cap - cap_contact) * sizeof *ready);
        cap_contact = cap;
    }
    n_contact = MAX(n_contact, id + 1);
}
Contact *contact_get(int id) { return id > 0 && id < n_contact ? contact[id] : NULL; }
static const char *shown_name(const Contact *c) { return c->name && *c->name ? c->name : c->company && *c->company ? c->company : c->emails.n ? c->emails.v[0].value : ""; }
static int by_name_cmp(const void *pa, const void *pb) {
    const int x = *(const int *)pa, y = *(const int *)pb, d = strcmp(ready[x].name, ready[y].name); // in UTF-8 that is the order of the characters
    return d ? d : x - y;
}
static u64 stamp; // of the last time that something was different
static void email_note(int id) { // two with one address: the older one
    for (int k = 0; k < contact[id]->emails.n; k++) {
        const u64 h = key_nocase(contact[id]->emails.v[k].value);
        const int is = dict_get(&by_email, h);
        if (is && is != id) dict_set(&email_more, h, 1);
        if (!is || id < is) dict_set(&by_email, h, id);
    }
}
static bool email_again; // some have gone whose place in by_email may belong to another one now
static int email_gone;   // so many places in it that nobody has any more
static void contact_turned(int id) { // before he is different or gone: with him go his addresses
    if (ready[id].turned) return;
    ready[id].turned = true;
    vec_push(&turned, id);
    for (int k = 0; contact[id] && k < contact[id]->emails.n; k++) {
        const u64 h = key_nocase(contact[id]->emails.v[k].value);
        if (dict_get(&by_email, h) != id) continue;
        if (dict_get(&email_more, h)) email_again = true; else dict_set(&by_email, h, 0), email_gone++;
    }
}
static void contacts_sort(void) { // who is as before stays where he is, and the others are put in between
    if (!contacts_dirty) return;
    contacts_dirty = false;
    stamp++;
    Buf small = {0};
    int n = 0, k = 0;
    for (int i = 0; i < by_name.n; i++) if (!ready[by_name.v[i]].turned) by_name.v[n++] = by_name.v[i];
    by_name.n = n;
    for (int i = 0; i < turned.n; i++) {
        const int id = turned.v[i];
        Ready *r = &ready[id];
        free(r->name);
        r->name = NULL, r->turned = false, r->since = stamp;
        if (!r->unsaid) r->unsaid = true, vec_push(&unsaid, id);
        if (!contact[id]) continue;
        small.n = 0;
        for (const char *t = shown_name(contact[id]), *end = t + strlen(t); t < end;) buf_utf8(&small, cp_lower(utf8_next(&t, end)));
        r->name = xstrndup(small.n ? small.p : "", small.n);
        turned.v[k++] = id;
    }
    turned.n = 0;
    buf_free(&small);
    if (email_again || email_gone > n + 1000) {
        email_again = false, email_gone = 0;
        dict_free(&by_email), dict_free(&email_more);
        for (int i = 0; i < n; i++) email_note(by_name.v[i]);
    }
    if (!k) return;
    for (int i = 0; i < k; i++) email_note(turned.v[i]), vec_push(&by_name, 0);
    qsort(turned.v, (size_t)k, sizeof(int), by_name_cmp);
    for (; k > 0; k--) { // the last one first: what stands behind him moves on once
        int lo = 0, hi = n;
        while (lo < hi) { const int mid = (lo + hi) / 2; if (by_name_cmp(&turned.v[k - 1], &by_name.v[mid]) < 0) hi = mid; else lo = mid + 1; }
        memmove(by_name.v + lo + k, by_name.v + lo, (size_t)(n - lo) * sizeof(int));
        by_name.v[lo + k - 1] = turned.v[k - 1];
        n = lo;
    }
}
u64 contacts_stamp(void) { contacts_sort(); return stamp; }
u64 contact_since(int id) { contacts_sort(); return id > 0 && id < n_contact ? ready[id].since : 0; }
int contact_count(void) { contacts_sort(); return by_name.n; }
int contact_id_at(int i) { contacts_sort(); return i >= 0 && i < by_name.n ? by_name.v[i] : 0; }
Contact *contact_at(int i) { contacts_sort(); return i >= 0 && i < by_name.n ? contact[by_name.v[i]] : NULL; }
Contact *contact_by_email(const char *email) {
    if (!email || !*email || !n_contact) return NULL;
    contacts_sort();
    return contact_get(dict_get(&by_email, key_nocase(email)));
}
const char *person_name(const char *email, const char *given) {
    const Contact *c = contact_by_email(email);
    if (c && !c->is_group && c->name && *c->name) return c->name;
    return given && *given ? given : email ? email : "";
}
static int members_of; // whose group it is: the id of a stranger would name somebody else there
// The whole card, with what other programs have written into it. The contact has it itself when it was changed here and nothing has come
// from the server since; that may not have gone out yet, so the engine cannot know. Of one that is only in the demo it is made up
static char *card_of(const Contact *c) {
    char *card = c->card ? xstrdup(c->card) : engine_object_goes(c->account, "ContactCard", c->jid);
    return card ? card : contact_to_json(c, NULL);
}
static const char *member_uid(int id) { // by which every program knows somebody in a group
    static char uid[600];
    const Contact *c = contact_get(id);
    if (!c || c->account != members_of) return NULL;
    char *card = c->card ? NULL : engine_object(c->account, "ContactCard", c->jid);
    const char *text = card ? card : c->card;
    Arena a = {0};
    const char *s = text ? json_str(json_parse(&a, text, strlen(text)), "uid") : NULL;
    snprintf(uid, sizeof uid, "%s", s && strlen(s) < sizeof uid ? s : c->jid);
    arena_free(&a);
    free(card);
    return uid;
}
static Vec(char *) along; // the cards of those who go into one with somebody: what is not shown of them goes along
static char *patch_and(char *patch, char *more) { // both in one; takes both
    char *both = patches_joined_json(patch, more);
    if (!both) return free(more), patch;
    free(patch); free(more);
    return both;
}
// What changes in the card of somebody. t is what it should be: as the person has made it, or a state that Undo or Redo brings back,
// which has its own card. What another computer has changed since stays, for only the difference goes into the card that is there now
static char *patch_for(const char *card, const Contact *from, const Contact *old, const Contact *t) {
    if (t->card) return from && from->card ? card_step_json(card, from->card, t->card) : xstrdup("{}");
    Contact all = {0};
    char *patch = xstrdup("{}"), *now = xstrdup(card);
    for (int i = 0; i < along.n; i++) {
        char *more = card_joined_json(now, along.v[i], fields_match), *next = object_patched_json(now, more);
        free(now);
        now = next;
        patch = patch_and(patch, more);
    }
    if (along.n) { // with them it already says more
        Arena a = {0};
        ContactPhoto photo;
        jmap_contact_from_json(json_parse(&a, now, strlen(now)), &all, &photo);
        arena_free(&a);
        for (int i = 0; i < old->members.n; i++) vec_push(&all.members, old->members.v[i]);
    }
    char *more = contact_patch_json(now, along.n ? &all : from ? from : old, t, t->is_group ? member_uid : NULL), *out = NULL;
    if (along.n) { // one patch may not reach into what another one brings: the whole of what differs is asked of the two cards
        char *then = object_patched_json(now, more);
        out = card_step_json(card, card, then);
        free(then); free(patch); free(more);
    } else out = more, free(patch);
    contact_clear(&all);
    free(now);
    return out;
}
static void card_shown(Contact *c, char *card) { // c says what the card says; takes card. Whose it is, who is in the group and the photo stay
    Arena a = {0};
    ContactPhoto photo;
    typeof(c->members) members = c->members;
    memset(&c->members, 0, sizeof c->members);
    jmap_contact_from_json(json_parse(&a, card, strlen(card)), c, &photo);
    c->members = members;
    c->card = card;
    arena_free(&a);
}
static void members_step(Contact *n, const Contact *from, const Contact *old, const Contact *t) { // as with the card: only who came or went
    if (!old || !from) return;
    typeof(n->members) now = {0};
    for (int i = 0; i < old->members.n; i++) if (!ints_has(from->members.v, from->members.n, old->members.v[i]) || ints_has(t->members.v, t->members.n, old->members.v[i])) vec_push(&now, old->members.v[i]);
    for (int i = 0; i < t->members.n; i++) if (!ints_has(now.v, now.n, t->members.v[i]) && !ints_has(from->members.v, from->members.n, t->members.v[i])) vec_push(&now, t->members.v[i]);
    vec_free(&n->members);
    n->members = now;
}
static Ints met; // who is new or changed: an address book brings 20,000 of them, and there may be 100,000 letters, so these are looked through once for all
void people_settled(void) { // somebody known does not write newsletters
    Dict who = {0}; // who has written some, 1, and is known now, 2: they are fewer than the known
    #define NEWS(i) (m.hot[i].bits & H_LIVE && m.hot[i].flags & (F_BULK | F_NOTICE) && m.em[i]->from.n && m.em[i]->from.v[0].email)
    for (int i = 1; met.n && i < m.n_em; i++) if (NEWS(i)) dict_set(&who, key_nocase(m.em[i]->from.v[0].email), 1);
    bool any = false;
    for (int i = 0; who.used && i < met.n; i++) {
        const Contact *c = contact_get(met.v[i]);
        for (int k = 0; c && k < c->emails.n; k++) {
            const u64 key = c->emails.v[k].value ? key_nocase(c->emails.v[k].value) : 0;
            if (key && dict_get(&who, key)) dict_set(&who, key, 2), any = true;
        }
    }
    for (int i = 1; any && i < m.n_em; i++) {
        if (!NEWS(i) || dict_get(&who, key_nocase(m.em[i]->from.v[0].email)) != 2) continue;
        email_begin(m.em[i], false);
        email_classify(m.em[i]);
        email_end(m.em[i], false);
    }
    #undef NEWS
    dict_free(&who);
    vec_free(&met);
}
static void contact_met(const Contact *c) { if (c->emails.n) vec_push(&met, c->id); }
static void contact_comes(int id, int account, ContactMade *made) { // somebody who is not here, all made up. Takes him
    Op *o = op_new(OP_PUT, account);
    Contact *n = made->is;
    o->kind = xstrdup("ContactCard");
    o->temp = temp_next();
    o->json = made->json;
    free(n->jid);
    n->jid = temp_ref(o->temp), n->id = id, n->account = account, n->book = 0;
    contact_place(id);
    contact_turned(id);
    contact[id] = n;
    dict_set(&by_cjid, jid_hash(account, n->jid), id);
    contacts_changed();
    contact_met(n);
    send_op(o);
    made->is = NULL, made->json = NULL;
}
// Somebody who was to be deleted once more stayed, for another computer had written into his card (961), and the next sync has brought him under a number of his own. In the steps of Undo and Redo he
// has the old one still
static Dict became;
int contact_as_now(int id) { for (int k; !contact_get(id) && (k = dict_get(&became, (u64)id)) > id;) id = k; return id; }
static void *kc_get(int id) { return contact_get(contact_as_now(id)); }
static Contact *by_uid(int account, const char *uid) { // the server may have given him his name a moment ago, and the word of it is still on its way to us
    Contact *c = NULL;
    for (int now = 0; uid && !c && now < 2; now++) {
        char *jid = engine_by_uid(account, uid, now);
        c = jid ? contact_get(dict_get(&by_cjid, jid_hash(account, jid))) : NULL;
        free(jid);
    }
    return c;
}
static Contact *stayed(const Contact *t) { // of one that comes back: he was to be deleted, and is here all the same, by the name that the server has for him. In doubt he is made anew: two can be seen, nobody cannot
    Contact *is = t->left ? contact_get(dict_get(&by_cjid, jid_hash(t->account, t->left))) : NULL;
    if (is || !t->left || *t->left != '#') return is;
    char *now = engine_named(t->account, t->left); // he was deleted before the server had named him
    is = now ? contact_get(dict_get(&by_cjid, jid_hash(t->account, now))) : NULL;
    free(now);
    return is;
}
static bool media_same(const char *x, const char *y) { // of two cards, as object_small_json has them
    Arena a = {0};
    Buf p = {0}, q = {0};
    const Json *of[] = {json_get(json_parse(&a, x, strlen(x)), "media"), json_get(json_parse(&a, y, strlen(y)), "media")};
    if (of[0] && of[0]->child) json_write(of[0], &p);
    if (of[1] && of[1]->child) json_write(of[1], &q);
    const bool same = str_eq(p.p ? p.p : "", q.p ? q.p : "");
    buf_free(&p), buf_free(&q), arena_free(&a);
    return same;
}
static void kc_put(int id, const void *from_, const void *to) {
    id = contact_as_now(id);
    Contact *old = contact_get(id), *from = (Contact *)from_;
    const Contact *t = to;
    if (!old && (!t || from)) return; // somebody has deleted them elsewhere: that is not ours to take back
    const Contact *there = old || !t ? NULL : stayed(t);
    if (there) { dict_set(&became, (u64)id, there->id); return; } // and somebody who was to be deleted, but stayed since another computer has written into the card (961), is there: made anew he would be there twice
    char *card = old ? card_of(old) : NULL;
    if (!t && from && !from->went && card) from->went = xstrdup(card); // the first time; done again it is still this that lies in the other one, whatever has been written here since
    char *seen = !t ? xstrdup(from && from->went ? from->went : card) : NULL;
    // Another photo than the one that went along: by its name at the server nobody can tell, for that is another one each time. So none is said to have gone along, and the one that is there is news
    if (seen && from && from->went && old->photo && (from->photo ? !photo_like(from->photo, old->photo) : from->photo_there)) { char *bare = object_patched_json(seen, "{\"media\":null}"); if (bare) free(seen), seen = bare; }
    if (from && card && !(t && t->card)) free(from->card), from->card = xstrdup(card); // what it is changed or deleted from: Undo needs all of it
    if (!t) {
        if (from) free(from->left), from->left = xstrdup(old->jid);
        free(card);
        Op *o = op_new(OP_DEL, old->account);
        o->kind = xstrdup("ContactCard");
        o->json = seen; // batch_people takes it away again where nothing was merged
        op_id(o, &o->jids, &o->n, old->account, old->jid);
        send_op(o);
        dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
        contact_turned(id);
        contact[id] = NULL;
        after_frame(contact_free, old);
        contacts_changed();
        return;
    }
    Contact *n = contact_copy(t);
    n->id = id;
    members_of = n->account;
    char *patch = old ? patch_for(card, from, old, t) : NULL, *now = old ? object_patched_json(card, patch) : t->card ? card_again_json(t->card) : contact_to_json(t, member_uid);
    free(card);
    members_step(n, from, old, t);
    card_shown(n, xstrdup(now));
    // Only what the person did to it counts: the photo itself may have come from the server since they began, or since what is undone here
    bool pictured = !old || !photo_same(from ? from->photo : NULL, n->photo);
    // In Undo a photo that somebody else has chosen or taken away since stays as it is (870); and one that had not come yet when it was replaced here is not known, so it cannot be brought back
    if (pictured && old && from && t->card && ((!t->photo && t->photo_there) || (old->photo || !old->photo_there ? !photo_like(old->photo, from->photo) : false))) pictured = false;
    if (!pictured) {
        if (n->photo) image_free(n->photo);
        n->photo = image_hold(old->photo);
    }
    n->photo_there = !old ? n->photo || n->photo_there : pictured ? n->photo != NULL : old->photo_there;
    Op *o = op_new(OP_PUT, n->account);
    o->kind = xstrdup("ContactCard");
    bool moves = old && old->account != n->account;
    const int book = old ? old->book : n->book; // where it lies there: Undo does not change that
    if (!old || moves) n->book = 0; // the server says which one it came to
    if (moves) batch_forget(old->account, old->jid);
    char *base = moves ? engine_moved_from(old->account, o->kind, old->jid, n->account) : NULL; // asked first: then it is not on its way any more
    char *was = moves ? engine_move_back(old->account, o->kind, old->jid, n->account) : NULL, *raw = moves && !was ? engine_object(old->account, o->kind, old->jid) : NULL;
    if (old && (!moves || was)) {
        free(n->jid);
        n->jid = xstrdup(was ? was : old->jid);
        op_id(o, &o->jids, &o->n, was ? n->account : old->account, n->jid);
    } else {
        if (moves) op_moves(o, old->account, old->jid); // made there first, then deleted here
        o->temp = temp_next();
        free(n->jid);
        n->jid = temp_ref(o->temp);
    }
    if (was && base && !n->is_group) { // it lies there as it set out, or as somebody else has made it since. What was done to it on the way has to get to it, and nothing else
        char *lies = engine_object(n->account, o->kind, was), *small = object_small_json(now);
        if (lies && small) {
            free(patch), patch = card_step_json(lies, base, now);
            pictured |= !media_same(base, small);
        }
        free(lies), free(small);
    }
    free(base);
    const bool whole = !old || (moves && !raw && !was);
    o->json = raw ? object_moved_json(raw, patch, NULL, NULL) : !old ? xstrdup(now) : whole ? object_moved_json(now, "{}", NULL, NULL) : xstrdup(patch);
    if (whole ? n->photo != NULL : pictured) {
        Buf file = {0};
        if (n->photo) photo_file(n->photo, id, n->account, book, &file);
        o->json = contact_photo_json(o->json, whole, n->photo ? &file : NULL);
        buf_free(&file);
    }
    free(was); free(raw); free(patch); free(now);
    if (moves) dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
    if (old && !moves && !n->is_group) o->group = 1; // see batch_people
    if (str_eq(o->json, "{}") && !o->group) op_free(o); else send_op(o); // nothing that the server would have to know. But whether the one is still there into which others go it has to say
    contact_place(id);
    contact_turned(id);
    contact[id] = n;
    dict_set(&by_cjid, jid_hash(n->account, n->jid), id);
    after_frame(contact_free, old); // its row, with the photo, may be drawn already
    contacts_changed();
    contact_met(n);
}
const KindInfo kind_contact = {kc_get, contact_copy, contact_free, kc_put};
static bool keeps_contacts(const Account *a) { // as far as is known
    const bool known = a->state == ACC_OK || a->can_send_later || a->can_sieve || a->can_vacation || a->can_calendar;
    return !a->parent && (a->can_contacts || !known);
}
int contacts_account(void) { // where somebody new goes: the first account, unless its server is known to keep no contacts, for it would refuse all of them (968)
    for (int i = 0; i < m.accounts.n; i++) {
        if (keeps_contacts(m.accounts.v[i])) return m.accounts.v[i]->id;
    }
    return m.accounts.n ? m.accounts.v[0]->id : 0;
}
static bool any_keeps(bool calendars) { // one whose server has not said yet what it can counts as one that does
    bool none = false;
    for (int i = 0; i < m.accounts.n; i++) {
        const Account *a = m.accounts.v[i];
        const bool known = a->state == ACC_OK || a->can_send_later || a->can_sieve || a->can_vacation || a->can_calendar || a->can_contacts;
        if (a->demo || !known || (calendars ? a->can_calendar : a->can_contacts)) return true;
        none = true;
    }
    return !none;
}
bool contacts_kept(void) { return any_keeps(false); }
bool calendars_kept(void) { return any_keeps(true); }
int contact_save(const Contact *c) {
    int id = contact_get(c->id) ? c->id : MAX(n_contact, 1);
    bool fresh = id != c->id;
    Contact t = *c;
    if (!account_of(t.account)) t.account = contacts_account();
    t.card = NULL; // a change by hand: the card comes from the engine
    act_begin();
    change(K_CONTACT, id, &t);
    act_end(fresh ? tr("Added %s to your contacts") : tr("Changed %s"), shown_name(contact[id]));
    return id;
}
typedef struct { int *ids, n, at; bool groups, stopping; Action *a; void (*then)(Action *a, int n, bool stopped); } Gone; // groups: they are out of these
static void gone_groups(const int *ids, int n) { // out of their groups
    Dict who = {0};
    dict_room(&who, n);
    for (int i = 0; i < n; i++) if (contact_get(ids[i])) dict_set(&who, dict_of(ids[i]), 1);
    for (int i = 1; i < n_contact; i++) {
        const Contact *g = contact[i];
        bool of_them = false;
        for (int k = 0; g && k < g->members.n && !of_them; k++) of_them = dict_get(&who, dict_of(g->members.v[k])) != 0;
        if (!of_them) continue;
        Contact *t = contact_copy(g);
        free(t->card), t->card = NULL;
        t->members.n = 0;
        for (int k = 0; k < g->members.n; k++) if (!dict_get(&who, dict_of(g->members.v[k]))) vec_push(&t->members, g->members.v[k]);
        change(K_CONTACT, i, t);
        contact_free(t);
    }
    dict_free(&who);
}
static bool gone_on(void *user, double until) {
    Gone *g = user;
    if (g->stopping) return act_revert(g->a, until);
    act_enter(g->a);
    if (!g->groups) g->groups = true, gone_groups(g->ids, g->n);
    else for (int k = 0; g->at < g->n && (!k++ || now_s() < until); g->at++) if (contact_get(g->ids[g->at])) change(K_CONTACT, g->ids[g->at], NULL);
    act_leave();
    return g->at >= g->n;
}
static void gone_stop(void *user) { ((Gone *)user)->stopping = true; }
static float gone_part(void *user) { const Gone *g = user; return (float)(g->stopping ? act_size(g->a) : g->at) / (float)MAX(g->n, 1); }
static void gone_end(void *user, bool stopped) {
    Gone *g = user;
    g->then(stopped ? NULL : g->a, g->n, stopped);
    free(g->ids); free(g);
}
bool contacts_many(int n, int photos) { return n + 60 * photos >= 1000; } // a photo takes as long as 60 people, for all of it goes to the server
void contacts_gone_long(const int *ids, int n, void (*then)(Action *a, int n, bool stopped)) {
    Gone *g = xcalloc(1, sizeof *g);
    *g = (Gone){.ids = xmalloc((size_t)MAX(n, 1) * sizeof *ids), .n = n, .a = act_apart(), .then = then};
    memcpy(g->ids, ids, (size_t)n * sizeof *ids);
    act_long(&(LongDeed){.some = gone_on, .stop = gone_stop, .part = gone_part, .end = gone_end, .user = g, .kind = LONG_DELETE});
}
void contacts_gone(const int *ids, int n) {
    act_begin();
    gone_groups(ids, n);
    for (int i = 0; i < n; i++) if (contact_get(ids[i])) change(K_CONTACT, ids[i], NULL);
    act_end(tr("Deleted %d contacts"), n);
}
void contact_delete(int id) {
    if (!contact_get(id)) return;
    char *name = xstrdup(shown_name(contact[id]));
    act_begin();
    contacts_gone(&id, 1);
    act_end(tr("Deleted %s"), name);
    free(name);
}
int contact_merge(const Contact *c, const int *others, int n) {
    act_begin();
    for (int i = 0; i < n; i++) if (contact_get(others[i]) && others[i] != c->id) vec_push(&along, card_of(contact[others[i]]));
    const int id = contact_save(c);
    for (int i = 0; i < along.n; i++) free(along.v[i]);
    vec_free(&along);
    for (int i = 0; i < n; i++) if (others[i] != id) contact_delete(others[i]);
    act_end(tr("Merged %d contacts into one"), n + 1);
    return id;
}
// ── Address books ───────────────────────────────────────────────
static Vec(AddressBook *) books;
int book_count(void) { return books.n; }
AddressBook *book_at(int i) { return i >= 0 && i < books.n ? books.v[i] : NULL; }
AddressBook *book_get(int id) { for (int i = 0; id && i < books.n; i++) if (books.v[i]->id == id) return books.v[i]; return NULL; }
static void book_free(void *p) { AddressBook *b = p; free(b->jid); free(b->name); free(b); }
AddressBook *model_book(int account, const char *jid) {
    static int last;
    for (int i = 0; i < books.n; i++) if (books.v[i]->account == account && str_eq(books.v[i]->jid, jid)) return books.v[i];
    AddressBook *b = xcalloc(1, sizeof *b);
    *b = (AddressBook){.id = ++last, .account = account, .jid = xstrdup(jid), .name = xstrdup("")};
    vec_push(&books, b);
    return b;
}
void model_book_gone(int account, const char *jid) {
    for (int i = books.n; i-- > 0;) if (books.v[i]->account == account && str_eq(books.v[i]->jid, jid)) { after_frame(book_free, books.v[i]); vec_del(&books, i); }
}
bool contact_readonly(const Contact *c) {
    const AddressBook *b = c ? book_get(c->book) : NULL;
    return b && b->readonly;
}

Contact *model_contact(int account, const char *jid) {
    int id = dict_get(&by_cjid, jid_hash(account, jid));
    contacts_dirty = true;
    if (id && contact_get(id)) return contact_turned(id), contact[id]; // whoever asks changes him
    id = MAX(n_contact, 1);
    contact_place(id);
    contact_turned(id);
    contact[id] = xcalloc(1, sizeof(Contact));
    contact[id]->id = id;
    contact[id]->account = account;
    contact[id]->jid = xstrdup(jid);
    dict_set(&by_cjid, jid_hash(account, jid), id);
    return contact[id];
}
void contact_moved_back(int account, const char *ref, int from, const char *jid) { // it could not be made in the other account
    int id = dict_get(&by_cjid, jid_hash(account, ref));
    Contact *c = contact_get(id);
    if (!c) return;
    dict_set(&by_cjid, jid_hash(account, ref), 0);
    set_str(&c->jid, jid);
    c->account = from;
    dict_set(&by_cjid, jid_hash(from, jid), id);
    contacts_changed();
}
void model_contact_gone(int account, const char *jid) {
    u64 h = jid_hash(account, jid);
    int id = dict_get(&by_cjid, h);
    if (!contact_get(id)) return;
    dict_set(&by_cjid, h, 0);
    contact_turned(id);
    after_frame(contact_free, contact[id]);
    contact[id] = NULL;
    contacts_changed();
}
void contact_made(const char *ref, const char *jid) {
    int i = 0;
    for (int k = 0; k < m.accounts.n && !i; k++) { // asked, not looked for: an address book brings an answer for each of its 20 000 people
        i = dict_get(&by_cjid, jid_hash(m.accounts.v[k]->id, ref));
        if (i && (!contact_get(i) || !str_eq(contact[i]->jid, ref))) i = 0;
    }
    Contact *c = contact_get(i);
    if (!c) return;
    int twin = dict_get(&by_cjid, jid_hash(c->account, jid));
    bool two = twin && twin != i && contact_get(twin);
    if (two) { contact_turned(twin); after_frame(contact_free, contact[twin]); contact[twin] = NULL; }
    dict_set(&by_cjid, jid_hash(c->account, ref), 0);
    set_str(&c->jid, jid);
    dict_set(&by_cjid, jid_hash(c->account, jid), i);
    if (two) contacts_changed(); else touch(CH_CONTACTS); // nobody is called differently: the order stays, and with it what is sorted by names
}
// Somebody who is in the contacts already comes in a file: what is new is added, and nothing that is known is lost
static Contact *contact_with(const Contact *old, const Contact *new) {
    Contact *c = contact_copy(old);
    free(c->card), c->card = NULL;
    contact_join(c, new);
    if (!c->photo && !c->photo_there) c->photo = image_hold(new->photo);
    for (int i = 0; i < new->members.n; i++) if (!ints_has(c->members.v, c->members.n, new->members.v[i])) vec_push(&c->members, new->members.v[i]);
    return c;
}
// Nothing in new that is not in old to the letter: contact_with would change nothing. In doubt false. Of a file that is brought in once more that is so for each of 50,000
static bool nothing_new(const Contact *old, const Contact *new) {
    #define IN(f) (!new->f || !*new->f || str_eq(old->f, new->f))
    if (!IN(name) || !IN(company) || !IN(title) || !IN(nickname) || !(IN(notes) || (old->notes && text_within(old->notes, new->notes)))) return false;
    #undef IN
    if ((new->birthday && new->birthday != old->birthday) || (new->favorite && !old->favorite) || (new->photo && !old->photo && !old->photo_there)) return false;
    for (int i = 0; i < new->members.n; i++) if (!ints_has(old->members.v, old->members.n, new->members.v[i])) return false;
    #define ALL(l) for (int i = 0; i < new->l.n; i++) { bool is = false; for (int k = 0; k < old->l.n && !is; k++) is = str_eq(old->l.v[k].value, new->l.v[i].value); if (!is) return false; }
    ALL(emails) ALL(phones) ALL(addresses) ALL(links)
    #undef ALL
    return true;
}
static bool gained(const Contact *a, const Contact *b) { // b is what contact_with made of a: fields are only ever added
    #define SAME(f) str_eq(a->f ? a->f : "", b->f ? b->f : "")
    return !SAME(name) || !SAME(company) || !SAME(title) || !SAME(nickname) || !SAME(notes) || a->favorite != b->favorite ||
           a->emails.n != b->emails.n || a->phones.n != b->phones.n || a->addresses.n != b->addresses.n || a->links.n != b->links.n || a->members.n != b->members.n ||
           a->birthday != b->birthday || !a->photo != !b->photo;
    #undef SAME
}
static bool says_more(const Contact *old, const char *more) { // the card in the file has something that is not shown and that his does not say. more NULL: it has nothing of that kind
    if (!more) return false;
    char *card = card_of(old), *joined = card_joined_json(card, more, fields_match);
    const bool is = !str_eq(joined, "{}");
    free(card), free(joined);
    return is;
}
static const char *called(const Contact *c) { return c->name && *c->name ? c->name : c->company ? c->company : ""; }
// Who is here while a file comes in, by address and by name. The usual index is made anew after every change, which is too slow for that
typedef struct { int id, next; } Called;
typedef struct { Dict emails, names; Vec(Called) same; } Here; // chains of all with one address, or of one name
static void here_note(Here *h, Dict *d, u64 key, int id) {
    for (int i = dict_get(d, key); i; i = h->same.v[i - 1].next) if (h->same.v[i - 1].id == id) return;
    vec_push(&h->same, ((Called){id, dict_get(d, key)}));
    dict_set(d, key, h->same.n);
}
static u64 name_hash(const Contact *c) {
    char *name = text_folded(called(c));
    u64 key = key_nocase(name) ^ (u64)c->is_group;
    free(name);
    return key;
}
static u64 *here_keys(const Contact *c) { // of his name, and of each address. Any thread
    u64 *k = xmalloc((size_t)(c->emails.n + 1) * sizeof *k);
    k[0] = name_hash(c);
    for (int i = 0; i < c->emails.n; i++) k[i + 1] = key_nocase(c->emails.v[i].value);
    return k;
}
static void here_add(Here *h, int id, const u64 *keys) {
    for (int k = 0; k < contact[id]->emails.n; k++) here_note(h, &h->emails, keys[k + 1], id);
    here_note(h, &h->names, keys[0], id);
}
static void here_look(Here *h, int id) { u64 *keys = here_keys(contact[id]); here_add(h, id, keys); free(keys); }
// Whom the file means, of those who are here; NULL: somebody new. An address alone does not say who it is: a family has one, an office has one
// for everybody. So the names have to agree too, and when in doubt they stay two. In this account before any other, or in no other (only)
static bool photo_known(const Contact *x, const Contact *c) { // to see whether that one is the same it has to be here
    if (!c->photo) return true;
    Image *is = x->photo ? image_hold(x->photo) : NULL;
    const bool same = is && photo_like(is, c->photo);
    if (is) image_free(is);
    return same;
}
static Contact *here_find(const Here *h, const Contact *c, const ContactMade *made, int account, bool only) {
    const u64 *keys = made->keys;
    const int first = dict_get(&h->names, keys[0]), least = only; // groups among groups
    #define EACH(from, x) (int i = from, at; i && (at = h->same.v[i - 1].id, true); i = h->same.v[i - 1].next) if ((x = contact[at]))
    Contact *x;
    if (c->emails.n && !c->is_group) {
        for (int own = 1; own >= least; own--) for EACH(first, x) if ((x->account == account) == own && fields_share(&x->emails, &c->emails, false) && contacts_agree(x, c)) return x;
        for (int own = 1; own >= least; own--) {
            Contact *one = NULL;
            bool several = false;
            for (int k = 0; k < c->emails.n; k++) for EACH(dict_get(&h->emails, keys[k + 1]), x) {
                if (x == one || x->is_group || (x->account == account) != own) continue;
                Contact ageless = *x; // father and son of one name: then a name that fits both of them says nothing
                ageless.birthday = 0;
                if (contacts_agree(x, c)) several |= one != NULL, one = x; else several |= contacts_agree(&ageless, c);
            }
            if (one) return several ? NULL : one;
        }
    }
    for (int own = 1; own >= least; own--) for EACH(first, x) {
        if ((x->account == account) != own) continue;
        if (c->is_group) { if (*called(c)) return x; continue; }
        // No name, no address, no number: there is only the rest. Whoever says all of that already is the one; one word more, or another picture, and they are two
        if (!*called(c) && !c->emails.n && !c->phones.n) { if (!x->emails.n && !x->phones.n && nothing_new(x, c) && photo_known(x, c) && !says_more(x, made->more)) return x; continue; }
        // Without an address: the name, and the number, for an office has one number for many. Who has no number either: the name and the company
        if (!contacts_agree(x, c)) continue;
        if (c->phones.n ? fields_share(&x->phones, &c->phones, true) : !c->emails.n && *called(c) && text_same(x->company, c->company)) return x;
    }
    #undef EACH
    return NULL;
}
static int came_new, came_known; // with the last file
void contacts_imported(int *fresh, int *known) { *fresh = came_new; *known = came_known; }
bool contacts_import(const char *path, char err[256]) {
    ContactFile f;
    contacts_read(path, &f);
    return contacts_import_read(&f, err);
}
void contacts_read(const char *path, ContactFile *out) {
    *out = (ContactFile){.n = -1};
    Map f = map_file(path);
    if (!f.p) { file_unread(path, out->err); return; }
    contacts_read_text((const char *)f.p, f.n, out);
    unmap(f);
}
extern __typeof(vcard_set) vcard_set __attribute__((weak)); // tests without pim
static char *uid_new(void) {
    char *bare = contact_to_json(&(Contact){.is_group = true}, NULL);
    Arena arena = {0};
    char *uid = xstrdup(json_str(json_parse(&arena, bare, strlen(bare)), "uid"));
    arena_free(&arena), free(bare);
    return uid;
}
static char *card_ours(char *card) { // takes card. Of what a stranger has written: without what its server alone says, and without files that lie there
    static const char *const THEIRS[] = {"id", "blobId", "addressBookIds", "myRights", "updated", "members"};
    Arena a = {0};
    Json *j = json_parse(&a, card, strlen(card)), *media = json_get(j, "media");
    bool any = false;
    if (!j || j->type != J_OBJ) { arena_free(&a); free(card); return xstrdup("{}"); } // the box reads what a stranger wrote, and nobody knows what it says by then
    for (Json **x = &j->child; *x;) { bool drop = false; for (int i = 0; i < COUNT(THEIRS); i++) drop |= str_eq((*x)->key, THEIRS[i]); if (drop) *x = (*x)->next, any = true; else x = &(*x)->next; }
    for (Json **f = media && media->type == J_OBJ ? &media->child : NULL; f && *f;) {
        bool there = false;
        for (Json **x = (*f)->type == J_OBJ ? &(*f)->child : NULL; x && *x;) if (str_eq((*x)->key, "blobId")) *x = (*x)->next, there = any = true; else x = &(*x)->next;
        if (there && !json_str(*f, "uri")) *f = (*f)->next; else f = &(*f)->next;
    }
    if (any) { if (media && media->type == J_OBJ && !media->child) media->type = J_NULL; Buf b = {0}; json_write(j, &b); free(card), card = b.p; }
    arena_free(&a);
    return card;
}
static u64 uid_hash(const char *uid) { return hash_str(str_istarts(uid, "urn:uuid:") ? uid + 9 : uid); }
// Of cards that say more than is shown here (vcard.c), and that shows as much as a server's would. Each gets a uid of its own, for the one in the file may be that of somebody who is here; who is named in another one as her
// husband is still that
static void cards_read(ContactFile *f) {
    Dict who = {0};
    for (int i = 0; i < f->n; i++) {
        Contact *c = f->v[i];
        char *card = c->card;
        Arena a = {0};
        const Json *j = card ? json_parse(&a, card, strlen(card)) : NULL;
        c->card = NULL;
        if (j && str_eq(json_str(j, "@type"), VCARD_BESIDE)) { // of a card without more only what he is called where his links lead: the rest stands in its fields
            Contact *bare = contact_copy(c);
            const Json *in = json_get(j, "onlineServices");
            for (int k = bare->links.n; k-- > 0;) for (const Json *e = in && in->type == J_OBJ ? in->child : NULL; e; e = e->next) if (str_eq(json_str(e, "uri"), bare->links.v[k].value)) { free(bare->links.v[k].label), free(bare->links.v[k].value), vec_del(&bare->links, k); break; }
            Buf b = {0}, all = {0};
            json_write(in, &b);
            buf_fmt(&all, "{\"onlineServices\":%s}", b.n ? b.p : "null");
            char *made = contact_to_json(bare, NULL);
            free(card), card = object_patched_json(made, all.p);
            free(made), buf_free(&b), buf_free(&all), contact_free(bare);
            j = json_parse(&a, card, strlen(card));
        }
        if (!j || j->type != J_OBJ) free(card);
        else {
            f->made[i].was = json_str(j, "uid") ? xstrdup(json_str(j, "uid")) : NULL, f->made[i].as_of = json_str(j, "updated") ? time_parse_iso(json_str(j, "updated")) : 0;
            card_shown(c, card_ours(card));
            f->made[i].uid = uid_new();
            if (json_str(j, "uid")) dict_set(&who, uid_hash(json_str(j, "uid")), i + 1);
        }
        arena_free(&a);
    }
    for (int i = 0; i < f->n; i++) {
        if (!f->v[i]->card) continue;
        Arena a = {0};
        Json *j = json_parse(&a, f->v[i]->card, strlen(f->v[i]->card)), *uid = json_get(j, "uid"), *related = json_get(j, "relatedTo"), own = {.type = J_STR, .key = "uid", .next = j->child};
        Buf b = {0};
        if (!uid) uid = j->child = &own;
        *uid = (Json){.type = J_STR, .key = "uid", .str = f->made[i].uid, .len = (int)strlen(f->made[i].uid), .next = uid->next};
        for (Json *x = related && related->type == J_OBJ ? related->child : NULL; x; x = x->next) { const int k = dict_get(&who, uid_hash(x->key)); if (k) x->key = f->made[k - 1].uid, x->b = true; }
        json_write(j, &b);
        free(f->v[i]->card), f->v[i]->card = b.p, b = (Buf){0};
        // And for somebody who is here already, what he may not have. Not who of this file is his: they may be here too, and go by another name
        for (Json **x = related && related->type == J_OBJ ? &related->child : NULL; x && *x;) if ((*x)->b) *x = (*x)->next; else x = &(*x)->next;
        json_write(j, &b);
        char *shown = contact_to_json(f->v[i], NULL), *more = card_joined_json(shown, b.p, fields_match);
        if (str_eq(more, "{}")) buf_free(&b); else f->made[i].more = b.p;
        free(shown), free(more);
        arena_free(&a);
    }
    dict_free(&who);
}
static char *photo_put(char *json, const Image *im) { // takes json. Of several the first is shown: this one. Other pictures that his card has stay behind it
    const Buf file = {.p = (char *)im->file, .n = im->file_n};
    Arena a = {0};
    const Json *media = json_get(json_parse(&a, json, strlen(json)), "media");
    if (!media || media->type != J_OBJ) { arena_free(&a); return contact_photo_json(json, true, &file); }
    char *with = contact_photo_json(object_patched_json(json, "{\"media\":null}"), true, &file);
    Json *j = json_parse(&a, with, strlen(with)), *now = json_get(j, "media");
    if (now) {
        for (Json *x = media->child; x; x = x->next) if (json_get(now, x->key)) x->key = "photo-before";
        now->child->next = media->child;
        Buf b = {0};
        json_write(j, &b);
        free(json), json = b.p;
    }
    free(with), arena_free(&a);
    return json;
}
void contacts_file_of(Contact **v, int n, ContactFile *out) { // the only place where one is made. Takes them
    *out = (ContactFile){.v = v, .n = n};
    // Most of them will be new: what that takes is made here, beside the window
    if (n > 0) out->made = xcalloc((size_t)n, sizeof *out->made);
    cards_read(out);
    for (int i = 0; i < out->n; i++) {
        out->made[i].keys = here_keys(out->v[i]);
        if (out->v[i]->is_group) { // who is in it is known when it comes; its name among the programs already now
            if (!out->made[i].uid) out->made[i].uid = uid_new();
            continue;
        }
        Contact *c = contact_copy(out->v[i]);
        char *json = c->card ? xstrdup(c->card) : contact_to_json(c, NULL);
        if (!c->card) {
            Arena arena = {0};
            const char *uid = json_str(json_parse(&arena, json, strlen(json)), "uid");
            out->made[i].uid = uid ? xstrdup(uid) : NULL;
            arena_free(&arena);
            card_shown(c, xstrdup(json));
        }
        c->photo_there |= c->photo != NULL;
        if (c->photo) {
            photo_encode(c->photo);
            json = photo_put(json, c->photo);
        }
        out->made[i].is = c, out->made[i].after = contact_copy(c), out->made[i].json = json;
    }
}
void contacts_read_text(const char *p, size_t size, ContactFile *out) {
    *out = (ContactFile){0};
    out->n = vcard_foreign(p, size, &out->v, import_seconds(size));
    if (vcard_set) memcpy(out->set, vcard_set()->set, sizeof out->set), out->unsure = !vcard_set()->sure;
    if (out->n < 0) snprintf(out->err, sizeof out->err, "%s", tr("This file could not be read."));
    else if (vcard_set && vcard_set()->cut) {
        snprintf(out->err, sizeof out->err, tr("There are more than %d contacts in this file. Nothing was imported. Split it into smaller files."), VCARD_MOST);
        for (int i = 0; i < out->n; i++) contact_free(out->v[i]);
        free(out->v), out->v = NULL, out->n = -1;
    }
    ContactFile all;
    contacts_file_of(out->v, out->n, &all);
    out->made = all.made;
}
static void import_free(struct Import *x);
static void import_drop(struct Import *x);
static void *file_free(void *user) { // on any thread
    ContactFile *f = user;
    for (int i = 0; i < f->n; i++) {
        contact_free(f->v[i]);
        if (f->made && f->made[i].is) contact_free(f->made[i].is), contact_free(f->made[i].after), free(f->made[i].json);
        if (f->made) free(f->made[i].keys), free(f->made[i].uid), free(f->made[i].more), free(f->made[i].was);
    }
    free(f->v); free(f->made);
    if (f->in) import_free(f->in);
    free(f);
    return NULL;
}
void contacts_read_free(ContactFile *f) { // to throw away 20,000 people takes a while too
    if (f->in) import_drop(f->in);
    ContactFile *all = xmalloc(sizeof *all);
    pthread_t t;
    *all = *f;
    *f = (ContactFile){0};
    if (all->n > 500 && !pthread_create(&t, NULL, file_free, all)) pthread_detach(t); else file_free(all);
}
bool contacts_import_text(const char *p, size_t size, char err[256]) {
    ContactFile f;
    contacts_read_text(p, size, &f);
    return contacts_import_read(&f, err);
}
static int contact_new(int id, int account, ContactMade *made) { // as somebody new
    Contact *after = made->after;
    contact_comes(id, account, made);
    free(after->jid), after->jid = xstrdup(contact[id]->jid), after->id = id, after->account = account;
    change_made(K_CONTACT, id, after);
    made->after = NULL;
    return id;
}
// It is done a piece at a time where there are very many (contacts_import_long), and else in one go
enum { NEWS = 2, CAME = 1, OURS = 4 }; // of a contact: it came in the file, it got something from it, it was made of it. One may come twice
typedef struct Import {
    ContactFile *f;
    Action *a;             // NULL: in one go, and what is done now is the action
    Here here;
    // only: into this account and no other, and no other server hears of it. out: who of another account each of the file is, all the same; strict: he is needed here as well
    bool only, strict; int *out;
    int *ids, account, pass, i, looked; // looked: everybody with a smaller id stands in here, but for whom the server has brought since and nothing can be added to
    Vec(u8) seen;          // by id
    int fresh, known, changed;
    bool counting; int all, there; // nothing is done: of how many entries of the file everything is here already (contacts_left)
    bool stopping, stopped;
    void (*then)(void *user, bool stopped); void *user;
} Import;
static int import_into;
void contacts_import_into(int account) { import_into = account; }
static Import *import_begin(ContactFile *f, int account, bool named) { // 0: where it goes now. named: that one and no other, import_one
    Import *x = xcalloc(1, sizeof *x);
    x->f = f;
    x->ids = xcalloc((size_t)MAX(f->n, 1), sizeof *x->ids);
    x->account = account ? account : import_into ? import_into : contacts_account(), x->looked = 1;
    x->only = named || (!account && import_into);
    if (x->only) x->out = xcalloc((size_t)MAX(f->n, 1), sizeof *x->out);
    dict_room(&x->here.emails, 2 * f->n), dict_room(&x->here.names, f->n), dict_room(&by_cjid, f->n);
    return x;
}
static void import_drop(struct Import *x) { if (x->a) act_revert(x->a, INFINITY), x->a = NULL; } // nobody has asked for it any more
static void import_free(struct Import *x) {
    dict_free(&x->here.emails); dict_free(&x->here.names); vec_free(&x->here.same);
    free(x->ids); free(x->out); vec_free(&x->seen);
    free(x);
}
static char *uid_turn(const char *uid, int turn) { // a group whose people lie in two accounts is made in each
    char *s = xstrdup(uid), *last = s + strlen(s) - 1;
    const char *hex = "0123456789abcdef", *at = *s ? strchr(hex, *last) : NULL;
    if (at) *last = hex[(at - hex + turn) % 16];
    return s;
}
static void group_named(Contact *c, const char *uid, int turn, int account) { // the card it is to get, under this uid
    JW w = {0};
    char *is = uid_turn(uid, turn), *bare;
    members_of = account;
    bare = contact_to_json(c, member_uid);
    jw_obj(&w), jw_kstr(&w, "uid", is);
    if (c->card) { // what the file says of it, with those who are in it here
        Arena a = {0};
        Buf who = {0};
        json_write(json_get(json_parse(&a, bare, strlen(bare)), "members"), &who);
        jw_key(&w, "members"), jw_raw(&w, who.p);
        buf_free(&who), arena_free(&a), free(bare), bare = xstrdup(c->card);
    }
    jw_end_obj(&w);
    free(c->card), c->card = object_patched_json(bare, w.b.p);
    free(is), free(bare), buf_free(&w.b);
}
static u8 *import_seen(Import *x, int id) { while (x->seen.n <= id) vec_push(&x->seen, 0); return &x->seen.v[id]; }
static void import_one(Import *x, int i);
// Who is known in another account, and of whom the file says nothing new, is known: whoever reads in what was written out here does not have everybody twice. But what the file says more than that is
// told to the server of the account where it goes, and to no other. So with a group: it is known where one of this name has all of them; else it is made here, whole, with those of other accounts
// once more. True: nothing is left to be done for it
static bool group_elsewhere(Import *x, int i, bool *whole) {
    const ContactFile *f = x->f;
    const Contact *c = f->v[i], *g = NULL;
    Dict in = {0};
    bool all = c->members.n > 0, missing = false;
    for (int k = 0; k < c->members.n && all; k++) {
        const int at = -1 - c->members.v[k];
        const Contact *o = at >= 0 && at < f->n ? contact_get(x->out[at]) : NULL;
        if (o && !g && (g = here_find(&x->here, c, &f->made[i], o->account, true))) for (int j = 0; j < g->members.n; j++) dict_set(&in, (u64)g->members.v[j], 1);
        all = o && g && dict_get(&in, (u64)o->id);
    }
    dict_free(&in);
    if (all) { x->ids[i] = g->id, *import_seen(x, g->id) |= CAME; return true; }
    for (int k = 0; k < c->members.n; k++) {
        const int at = -1 - c->members.v[k];
        const Contact *o = at >= 0 && at < f->n ? contact_get(x->ids[at]) : NULL;
        if (!o || o->account == x->account) continue;
        if (x->counting) { missing = true; continue; }
        *import_seen(x, o->id) &= (u8)~CAME; // he is counted as new
        x->strict = true, import_one(x, at), x->strict = false;
    }
    if (missing) *whole = false;
    return missing;
}
// Whoever writes out an account and reads that into another one: somebody was changed in the first one since. What the file says of him and his card there does not is old then, and no reason to have him twice.
// It has to be this very card, by its uid, and both have to say when they were as they are
static Contact *since_changed(const ContactMade *made, const Contact *c, int account) {
    if (!made->was || !made->as_of) return NULL;
    Contact *is = by_uid(account, made->was);
    if (!is && !str_istarts(made->was, "urn:uuid:")) { // 3.0 is written without it
        Buf urn = {0};
        buf_fmt(&urn, "urn:uuid:%s", made->was);
        is = by_uid(account, urn.p), buf_free(&urn);
    }
    if (!is || is->is_group || !(contacts_agree(is, c) || fields_share(&is->emails, &c->emails, false) || fields_share(&is->phones, &c->phones, true))) return NULL;
    char *card = card_of(is);
    Arena a = {0};
    const char *at = json_str(json_parse(&a, card, strlen(card)), "updated");
    const i64 now = at ? time_parse_iso(at) : 0;
    const bool later = now > made->as_of || (now == made->as_of && is->card); // the second: by the person just now, and the server has not said so yet
    arena_free(&a), free(card);
    return later ? is : NULL;
}
static void import_one(Import *x, int i) {
    ContactFile *f = x->f;
    Contact *c = f->v[i];
    Ints who = {0}; // written as -1 - place in the file
    int turn = 0;
    bool whole = true;
    for (int k = 0; k < c->members.n; k++) { const int at = -1 - c->members.v[k]; if (at >= 0 && at < f->n && contact_get(x->ids[at])) vec_push(&who, x->ids[at]); else whole = false; }
    if (x->only && c->is_group && who.n) {
        if (group_elsewhere(x, i, &whole)) { x->all++, x->there += whole, vec_free(&who); return; }
        for (int k = who.n = 0; k < c->members.n; k++) { const int at = -1 - c->members.v[k]; if (at >= 0 && at < f->n && contact_get(x->ids[at])) vec_push(&who, x->ids[at]); }
    }
    do { // a group can name only those of its own account. Where its people lie in two, there is one of this name in each: nobody drops out of it in silence (964)
        int home = who.n ? contact[who.v[0]]->account : x->account, left = 0;
        for (int k = 0; k < who.n; k++) if (contact[who.v[k]]->account == x->account) home = x->account;
        c->members.n = 0;
        for (int k = 0; k < who.n; k++) if (contact[who.v[k]]->account == home) vec_push(&c->members, who.v[k]); else who.v[left++] = who.v[k];
        who.n = left;
        Contact *old = here_find(&x->here, c, &f->made[i], home, x->only);
        if (x->only && !x->strict && !c->is_group) {
            Contact *o = NULL;
            for (int a = 0; a < m.accounts.n && !o; a++) if (m.accounts.v[a]->id != x->account) o = here_find(&x->here, c, &f->made[i], m.accounts.v[a]->id, true);
            x->out[i] = o ? o->id : 0;
            if (!old && o) { // does it say anything that does not stand there?
                Contact *b = nothing_new(o, c) ? NULL : contact_with(o, c);
                if ((!b || !gained(o, b)) && !says_more(o, f->made[i].more)) old = o;
                if (b) contact_free(b);
            }
            Contact *is = NULL;
            for (int a = 0; a < m.accounts.n && !old && !is; a++) if (m.accounts.v[a]->id != x->account) is = since_changed(&f->made[i], c, m.accounts.v[a]->id);
            if (is) { // nothing of the file is brought to him, here or there
                x->out[i] = x->ids[i] = is->id, *import_seen(x, is->id) |= CAME;
                break;
            }
        }
        if (old && c->members.n && old->account != home) old = NULL;
        c->account = old ? old->account : home;
        const bool unseen = old && says_more(old, f->made[i].more);
        Contact *both = old && (unseen || !nothing_new(old, c)) ? contact_with(old, c) : NULL;
        const bool more = !old || unseen || (both && gained(old, both));
        if (x->counting) {
            x->ids[i] = old ? old->id : 0, whole &= !more;
            if (old) *import_seen(x, old->id) |= CAME;
            if (both) contact_free(both);
            continue;
        }
        if (!old && c->is_group && f->made[i].uid) group_named(c, f->made[i].uid, turn++, home);
        const int id = x->ids[i] = old ? old->id : MAX(n_contact, 1);
        u8 *seen = import_seen(x, id);
        *seen |= !old ? OURS : more ? CAME | NEWS : CAME;
        x->fresh += !old && !c->is_group;
        if (!old && f->made[i].is) here_add(&x->here, contact_new(id, home, &f->made[i]), f->made[i].keys);
        else if (more) {
            if (unseen) vec_push(&along, f->made[i].more);
            change(K_CONTACT, id, both ? both : c), here_look(&x->here, id);
            vec_free(&along);
        }
        if (both) contact_free(both);
    } while (who.n);
    x->all++, x->there += whole;
    vec_free(&who);
}
static bool import_some(Import *x, double until) { // true: all of it
    for (int n = 0;; n++) {
        for (; x->looked < n_contact; x->looked++, n++) {
            const Contact *c = contact[x->looked];
            if (n % 32 == 31 && now_s() >= until) return false;
            if (c && !contact_readonly(c) && !(*import_seen(x, x->looked) & OURS)) here_look(&x->here, x->looked); // where nothing can be added to somebody, they come in beside
        }
        if (x->i >= x->f->n) { x->i = 0; if (++x->pass > 1) return true; } // people first, then the groups they are in
        else if ((n % 8 == 7 || (n && x->f->made[x->i].more)) && now_s() >= until) return false; // his card comes from the disk
        for (; x->i < x->f->n && x->f->v[x->i]->is_group != (x->pass == 1); x->i++) {}
        if (x->i < x->f->n) import_one(x, x->i++);
    }
}
static void import_count(Import *x) {
    for (int i = 1; i < x->seen.n; i++) if (x->seen.v[i] & CAME && !(x->seen.v[i] & OURS) && contact_get(i) && !contact[i]->is_group) x->known++, x->changed += (x->seen.v[i] & NEWS) != 0;
}
static bool import_on(void *user, double until) {
    Import *x = user;
    if (x->stopping) return act_revert(x->a, until);
    act_enter(x->a);
    const bool all = import_some(x, until);
    act_leave();
    return all;
}
static void import_stop(void *user) { ((Import *)user)->stopping = true; }
static float import_part(void *user) { const Import *x = user; return x->stopping ? (float)act_size(x->a) / (float)MAX(x->f->n, 1) : x->pass ? 1 : (float)x->i / (float)MAX(x->f->n, 1); } // the groups at the end are few
static void import_end(void *user, bool stopped) {
    Import *x = user;
    x->stopped |= stopped;
    if (x->stopped) x->a = NULL; else import_count(x);
    x->f->in = x;
    if (x->then) x->then(x->user, x->stopped);
}
static void import_long(ContactFile *f, int account, bool named, void (*then)(void *user, bool stopped), void *user) {
    Import *x = import_begin(f, account, named);
    x->a = act_apart(), x->then = then, x->user = user;
    act_long(&(LongDeed){.some = import_on, .stop = import_stop, .part = import_part, .end = import_end, .user = x, .kind = LONG_IMPORT, .back = true});
}
static void import_back(ContactFile *f, void (*then)(void *user, bool stopped), void *user) {
    Import *x = f->in;
    if (!x || !x->a) { then(user, true); return; }
    x->then = then, x->user = user;
    act_long(&(LongDeed){.some = import_on, .stop = import_stop, .part = import_part, .end = import_end, .user = x, .kind = LONG_IMPORT, .back = true, .stopping = true});
    x->stopping = x->stopped = true;
}
void contacts_import_long(ContactFile *f, void (*then)(void *user, bool stopped), void *user) { import_long(f, 0, false, then, user); }
// What is written down before the first of them comes, until the last one is there: whom a run that is killed meanwhile was bringing, people and groups, each under the uid that he gets if he is
// new. Who was here before has another one, and what he got is found by the file itself, as long as it is the same one
typedef struct { char *path, *mark, set[16]; } BookFile; // mark: how large it was and when it was written; set: in which character set it was read, where somebody had to say it
static struct { Vec(BookFile) files; Vec(char *) uids, first; Vec(char *) paths; int account; bool left, on; u32 turn; BookState state; int all, there, before; Ints came; bool known; } bringing; // left: by the run before. on: the rest of it is being brought in now, and first is who came then
static void bringing_over(void) {
    bringing.turn++;
    if (!bringing.uids.n && !bringing.files.n && !bringing.first.n) return;
    for (int i = 0; i < bringing.files.n; i++) free(bringing.files.v[i].path), free(bringing.files.v[i].mark);
    for (int i = 0; i < bringing.uids.n; i++) free(bringing.uids.v[i]);
    for (int i = 0; i < bringing.first.n; i++) free(bringing.first.v[i]);
    vec_free(&bringing.first), vec_free(&bringing.files), vec_free(&bringing.uids), vec_free(&bringing.came), vec_free(&bringing.paths);
    bringing.left = bringing.on = bringing.known = false;
    bringing.state = BOOK_UNREAD;
    keep(KEEP_BOOK);
}
static void book_mark(const char *path, char out[60]) { // "": it is not there
    struct stat st;
    *out = 0;
    if (*path == '/' && !access(path, R_OK) && !stat(path, &st)) snprintf(out, 60, "%lld %lld.%09ld", (long long)st.st_size, (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
}
static void bringing_add(const char *path, const char *set, const ContactFile *f) {
    BookFile b = {.path = xstrdup(path)};
    char mark[60];
    book_mark(path, mark);
    b.mark = xstrdup(mark);
    snprintf(b.set, sizeof b.set, "%s", set);
    vec_push(&bringing.files, b);
    for (int k = 0; f && k < f->n; k++) if (f->made[k].uid) vec_push(&bringing.uids, xstrdup(f->made[k].uid));
}
void book_save(JW *w) {
    if (!bringing.files.n) return;
    jw_kint(w, "account", bringing.account);
    jw_key(w, "files"); jw_arr(w);
    for (int i = 0; i < bringing.files.n; i++) { const BookFile *f = &bringing.files.v[i]; jw_obj(w); jw_kstr(w, "path", f->path); jw_kstr(w, "mark", f->mark); jw_kstr(w, "set", f->set); jw_end_obj(w); }
    jw_end_arr(w);
    jw_key(w, "uids"); jw_arr(w); for (int i = 0; i < bringing.uids.n; i++) jw_str(w, bringing.uids.v[i]); for (int i = 0; i < bringing.first.n; i++) jw_str(w, bringing.first.v[i]); jw_end_arr(w);
}
void book_load(const Json *j) {
    const Json *files = json_get(j, "files"), *uids = json_get(j, "uids");
    if (bringing.files.n || !files || files->type != J_ARR || !uids || uids->type != J_ARR) return;
    bringing.account = (int)json_int(j, "account", 0);
    for (const Json *x = files->child; x; x = x->next) {
        if (!json_str(x, "path")) continue;
        BookFile f = {.path = xstrdup(json_str(x, "path")), .mark = xstrdup(json_str(x, "mark") ? json_str(x, "mark") : "")};
        snprintf(f.set, sizeof f.set, "%s", json_str(x, "set") ? json_str(x, "set") : "");
        vec_push(&bringing.files, f);
    }
    for (const Json *x = uids->child; x; x = x->next) if (x->type == J_STR) vec_push(&bringing.uids, xstrdup(x->str));
    bringing.left = bringing.files.n;
}
static bool book_there(void) { // all files, as they were
    bool there = bringing.files.n > 0;
    for (int i = 0; there && i < bringing.files.n; i++) { char mark[60]; book_mark(bringing.files.v[i].path, mark); there = *mark && str_eq(mark, bringing.files.v[i].mark); }
    return there;
}
bool contacts_left(BookLeft *out) {
    if (!bringing.left || !account_of(bringing.account) || !engine_all_shown(bringing.account)) return false;
    if (!bringing.known) for (int i = 0; i < bringing.uids.n; i++) { // once: there may be 50,000
        const Contact *c = NULL;
        int turn = 0;
        do { // a group may be there in each account
            char *uid = uid_turn(bringing.uids.v[i], turn++);
            c = NULL;
            for (int a = 0; a < m.accounts.n && !c; a++) c = by_uid(m.accounts.v[a]->id, uid);
            if (c) vec_push(&bringing.came, c->id);
            free(uid);
        } while (c && c->is_group && turn < m.accounts.n);
    }
    bringing.known = true;
    const bool there = book_there();
    if (bringing.state == BOOK_UNREAD && !there) bringing.state = BOOK_GONE;
    bringing.paths.n = 0;
    for (int i = 0; i < bringing.files.n; i++) vec_push(&bringing.paths, bringing.files.v[i].path);
    *out = (BookLeft){.state = bringing.state, .account = bringing.account, .came = bringing.there, .all = bringing.all, .fresh = bringing.came.n, .before = bringing.before, .n = bringing.files.n, .paths = bringing.paths.v, .there = there};
    if (bringing.state == BOOK_COUNTED && out->came == out->all) { bringing_over(); return false; } // killed between the last of them and this being wiped out: nothing is missing
    return true;
}
const char *contacts_left_set(int i) { return bringing.files.v[i].set; }
void contacts_left_on(void) { // the rest comes now. Until that has begun, and while it goes on, it stands on the disk who came the first time: it may be cut short once more
    bringing.turn++;
    bringing.left = false, bringing.on = true;
}
int *contacts_left_over(int *n) {
    int *ids = xmalloc((size_t)MAX(bringing.came.n, 1) * sizeof *ids);
    *n = 0;
    for (int i = 0; i < bringing.came.n; i++) if (contact_get(bringing.came.v[i])) ids[(*n)++] = bringing.came.v[i];
    bringing_over();
    return ids;
}
// Of everybody in these files: is he here, with all that stands there of him? As it would be found if they were brought in once more, a little at a time
typedef struct { ContactFile **f; int n, at; u32 turn; Import *x; Dict came, before; int all, there; void (*then)(void *user); void *user; } BookCount;
static void left_count(void *user) {
    BookCount *c = user;
    const double until = now_s() + act_long_piece;
    while (c->turn == bringing.turn && c->at < c->n) {
        if (!c->x) c->x = import_begin(c->f[c->at], bringing.account, true), c->x->counting = true;
        if (!import_some(c->x, until)) { loop_timer(.001, left_count, c); return; }
        c->all += c->x->all, c->there += c->x->there;
        for (int i = 1; i < c->x->seen.n; i++) if (c->x->seen.v[i] & CAME && !dict_get(&c->came, (u64)i) && !dict_get(&c->before, (u64)i)) dict_set(&c->before, (u64)i, 1), bringing.before++;
        import_free(c->x), c->x = NULL, c->at++;
    }
    if (c->x) import_free(c->x);
    if (c->turn == bringing.turn) bringing.all = c->all, bringing.there = c->there, bringing.state = BOOK_COUNTED, touch(CH_CONTACTS);
    dict_free(&c->came), dict_free(&c->before);
    c->then(c->user);
    free(c->f), free(c);
}
u32 contacts_left_look(void) { bringing.state = BOOK_COUNTING; return bringing.turn; } // the files are being read. What is given back tells whether it is still the same question then
void contacts_left_read(u32 turn, ContactFile *const *f, int n, void (*then)(void *user), void *user) {
    BookCount *c = xcalloc(1, sizeof *c);
    c->f = xmalloc((size_t)MAX(n, 1) * sizeof *c->f), c->n = n, c->turn = turn, c->then = then, c->user = user;
    memcpy(c->f, f, (size_t)n * sizeof *c->f);
    if (turn == bringing.turn) {
        bringing.before = 0;
        for (int i = 0; i < bringing.came.n; i++) dict_set(&c->came, (u64)bringing.came.v[i], 1);
        for (int i = 0; i < n; i++) if (f[i]->n < 0) bringing.state = BOOK_GONE, c->n = 0, c->turn--; // it cannot be read any more
    }
    left_count(c);
}
// Several at once: one after the other, as they stand, for what the second one adds to somebody of the first is done behind him, and so in Redo too. Stopped, all of them go back
typedef struct { ContactFile **f; int n, at, account; bool named, back; void (*then)(void *user, bool stopped); void *user; } Files;
static void files_on(void *user, bool stopped) {
    Files *s = user;
    if (stopped && !s->back) s->back = true; // the one that was at it has gone by itself
    if (!s->back && ++s->at < s->n) { import_long(s->f[s->at], s->account, s->named, files_on, s); return; }
    while (s->back && s->at-- > 0) if (s->f[s->at]->in) { import_back(s->f[s->at], files_on, s); return; }
    if (s->back && bringing.first.n) { // stopped: what this one brought goes back, and what came before it was cut short is still here. The next start asks once more
        for (int i = 0; i < bringing.uids.n; i++) free(bringing.uids.v[i]);
        bringing.uids.n = 0;
        for (int i = 0; i < bringing.first.n; i++) vec_push(&bringing.uids, bringing.first.v[i]);
        vec_free(&bringing.first);
        bringing.turn++, keep(KEEP_BOOK);
    } else bringing_over();
    s->then(s->user, s->back);
    free(s->f), free(s);
}
// The rest of an import that was cut short goes where its first part went, whatever account the reader of the files has in mind, or nowhere
static struct { int files, account; } rest; // so many of the files that contacts_import_read gets next belong to it
bool contacts_import_files(ContactFile *const *f, const char *const *paths, int n, void (*then)(void *user, bool stopped), void *user) {
    int all = 0, photos = 0;
    bool same = bringing.on;
    for (int i = 0, k = 0; i < n && same; i++) if (f[i]->n > 0) same = k < bringing.files.n && str_eq(paths[i], bringing.files.v[k++].path);
    rest = (typeof(rest)){same ? n : 0, same ? bringing.account : 0};
    const Account *to = account_get(same ? bringing.account : import_into);
    if ((same || import_into) && (!to || (same && !keeps_contacts(to)))) return false; // contacts_import_read says so
    Files *s = xcalloc(1, sizeof *s);
    s->account = to ? to->id : contacts_account(), s->named = to != NULL;
    s->f = xmalloc((size_t)MAX(n, 1) * sizeof *s->f);
    for (int i = 0; i < n; i++) if (f[i]->n > 0) { s->f[s->n++] = f[i], all += f[i]->n; for (int k = 0; k < f[i]->n; k++) photos += f[i]->v[k]->photo != NULL; }
    if (!contacts_many(all, photos)) { free(s->f), free(s); return false; }
    s->at = -1, s->then = then, s->user = user;
    typeof(bringing.uids) was = {0};
    if (same) was.v = bringing.uids.v, was.n = bringing.uids.n, was.cap = bringing.uids.cap, memset(&bringing.uids, 0, sizeof bringing.uids);
    bringing_over(); // whoever brings in something else has let the other be
    for (int i = 0; i < was.n; i++) vec_push(&bringing.first, was.v[i]);
    vec_free(&was);
    for (int i = 0; i < n; i++) if (f[i]->n > 0) {
        bringing_add(paths[i], f[i]->unsure ? f[i]->set : "", f[i]);
    }
    bringing.account = s->account;
    keep(KEEP_BOOK), keep_now(); // before the first of them
    files_on(s, false);
    return true;
}
bool contacts_import_read(ContactFile *f, char err[256]) {
    came_new = came_known = 0;
    const bool of_rest = rest.files > 0, last = of_rest && !--rest.files;
    const int into = of_rest ? rest.account : import_into;
    const Account *to = account_get(into);
    if (of_rest && to && !keeps_contacts(to)) { // who came the first time stays noted: the next start asks again
        snprintf(err, 256, tr("The rest was to go to %.80s, and that account offers no contacts now. Nothing more was imported."), to->name && *to->name ? to->name : to->email ? to->email : "?");
        if (last) bringing.on = false;
        contacts_read_free(f);
        return false;
    }
    if (into && !to) {
        snprintf(err, 256, "%s", into < 0 ? tr("There is no account yet") : tr("This account is no longer here."));
        contacts_read_free(f);
        return false;
    }
    const int n = f->n;
    if (n >= 0 && !contacts_kept()) { snprintf(err, 256, "%s", tr("Your mail server keeps no contacts.")); contacts_read_free(f); return false; }
    if (n < 0) { snprintf(err, 256, "%s", f->err); contacts_read_free(f); return false; }
    Import *x = f->in; // it has been done already
    if (x && x->stopped) { snprintf(err, 256, "%s", tr("Stopped. Nothing was changed.")); contacts_read_free(f); return false; }
    act_begin();
    if (x) act_adopt(x->a), x->a = NULL;
    else {
        f->in = x = import_begin(f, into, into != 0);
        import_some(x, INFINITY);
        import_count(x);
    }
    came_new = x->fresh, came_known = x->known;
    if (bringing.on && last) bringing_over(); // the rest was so little that it came in one go
    const int changed = x->changed;
    if (came_new) act_end(came_new == 1 ? tr("Imported 1 contact") : tr("Imported %d contacts"), came_new);
    else if (changed) act_end(changed == 1 ? tr("Updated 1 contact") : tr("Updated %d contacts"), changed);
    else act_end("%s", tr("Imported groups of contacts")); // or nothing at all, and then there is nothing to take back
    contacts_read_free(f);
    if (!n) snprintf(err, 256, "%s", tr("There are no contacts in this file."));
    return n > 0;
}
// The file is written beside the window (loop_aside): of photos that did not come from the server each takes 12 ms, and the disk, or a stick, its own time
typedef struct { Contact **v; int n, at, late; char *path; bool ok; char err[256]; ExportFn fn; void *user; } BookOut;
static BookOut *book_out; // the one that is under way
static bool photo_came_as(const void *image, Buf *file) {
    Image *im = (Image *)image;
    if (engine_photo(im, file)) return true;
    if (!photo_has(im)) return false;
    buf_add(file, im->file, im->file_n);
    return true;
}
static char *card_without(char *card, bool photo, int *late) { // takes card. Without the photo that is shown, which goes along as a file; late: pictures that lie at the server alone
    Arena a = {0};
    Json *j = json_parse(&a, card, strlen(card)), *media = json_get(j, "media");
    const Json *shown = photo ? jmap_card_photo(j) : NULL;
    for (Json **f = media && media->type == J_OBJ ? &media->child : NULL; f && *f;) if (*f == shown) *f = (*f)->next; else *late += json_str(*f, "blobId") && !json_str(*f, "uri"), f = &(*f)->next;
    if (shown) {
        if (!media->child) media->type = J_NULL;
        Buf b = {0};
        json_write(j, &b);
        free(card), card = b.p;
    }
    arena_free(&a);
    return card;
}
static bool book_cards(BookOut *x, double until) { // what is not shown of them, as their servers have it: from the disk, so a few at a time. True: all of them
    for (int n = 0; x->at < x->n; x->at++) {
        if (n++ && now_s() >= until) return false; // one with photos in it takes a millisecond
        Contact *c = x->v[x->at];
        if (!c->card) c->card = engine_object(c->account, "ContactCard", c->jid);
        if (c->card && strstr(c->card, "\"media\"")) c->card = card_without(c->card, c->photo, &x->late); else x->late += c->photo_there && !c->photo; // a photo that has not come from the server yet
    }
    return true;
}
static BookOut *book_begin(const char *path) { // what it takes from here; the photos are only held
    BookOut *x = xcalloc(1, sizeof *x);
    x->path = xstrdup(path);
    x->v = xmalloc((size_t)MAX(n_contact, 1) * sizeof *x->v);
    for (int i = 1; i < n_contact; i++) if (contact[i]) x->v[x->n++] = contact_copy(contact[i]); // as they came, for so their cards lie together on the disk. By their names it would take a minute, here and when the file comes in again
    return x;
}
static void book_write(BookOut *x) { // any thread
    Buf b = {0};
    vcard_write_with((const Contact *const *)x->v, x->n, 30, photo_came_as, &b);
    x->ok = write_chosen(x->path, b.p ? b.p : "", b.n, 0600);
    if (!x->ok) file_unwritten(x->err);
    if (x->ok && x->late == 1) snprintf(x->err, sizeof x->err, "%s", tr("Exported, but without 1 photo that has not been loaded."));
    else if (x->ok && x->late) snprintf(x->err, sizeof x->err, tr("Exported, but without %d photos that have not been loaded."), x->late);
    buf_free(&b);
    for (int i = 0; i < x->n; i++) contact_free(x->v[i]);
    free(x->v), x->v = NULL;
}
static void book_done(void *user) {
    BookOut *x = user;
    if (book_out == x) book_out = NULL, exports_other(-1);
    if (x->fn) x->fn(x->ok, x->err, x->user);
    free(x->path); free(x);
}
static void book_run(void *user) { book_write(user); }
static void book_on(void *user) { if (book_cards(user, now_s() + act_long_piece)) loop_aside(book_run, book_done, user); else loop_timer(.001, book_on, user); }
bool contacts_export_then(const char *path, ExportFn fn, void *user) {
    if (book_out) return false;
    BookOut *x = book_out = book_begin(path);
    x->fn = fn, x->user = user;
    exports_other(1);
    book_on(x);
    return true;
}
bool contacts_export(const char *path, char err[256]) { // now, for who can wait
    BookOut *x = book_begin(path);
    book_cards(x, INFINITY);
    book_write(x);
    const bool ok = x->ok;
    if (x->err[0]) snprintf(err, 256, "%s", x->err);
    free(x->path); free(x);
    return ok;
}

// ── People written to ───────────────────────────────────────────
// Each letter counts one; what lies back counts half as much every 40 days
typedef struct { char *email, *name; double score, seen; i64 last; int got; } Person; // seen: from letters in Sent, told anew at every start. got: the last letter from them; nobody has written to them where the other two are 0
static Vec(Person) people;
static Dict by_person;
static const double HALF_LIFE = 40 * 86400.0;

static double faded(double score, i64 from, i64 to) { return to > from ? score * exp2(-(double)(to - from) / HALF_LIFE) : score; }
static Person *person_of(const char *email) { int i = dict_get(&by_person, key_nocase(email)); return i ? &people.v[i - 1] : NULL; }
static Person *person_add(const char *email, const char *name) {
    Person *p = person_of(email);
    if (!p) {
        vec_push(&people, ((Person){.email = xstrdup(email)}));
        dict_set(&by_person, key_nocase(email), people.n);
        p = &people.v[people.n - 1];
    }
    if (name && *name && !str_ieq(name, email)) set_str(&p->name, name), str_line(p->name);
    return p;
}
void people_wrote(const Addrs *a) {
    i64 now = clock_now();
    for (int i = 0; i < a->n; i++) {
        if (!addr_valid(a->v[i].email)) continue;
        Person *p = person_add(a->v[i].email, a->v[i].name);
        p->score = faded(p->score, p->last, now) + 1;
        p->last = now;
    }
    keep(KEEP_PEOPLE);
}
void people_sent(const Email *e) {
    i64 now = clock_now();
    const Addrs *l[] = {&e->to, &e->cc};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < l[k]->n; i++) {
            if (me_in_account(e->account, l[k]->v[i].email) || !addr_valid(l[k]->v[i].email)) continue;
            Person *p = person_of(l[k]->v[i].email);
            if (!p) p = person_add(l[k]->v[i].email, l[k]->v[i].name);
            p->seen += faded(1, e->date, now);
        }
}
static bool written_to(const Person *p) { return p && (p->score > 0 || p->seen > 0); }
static bool from_a_person(const Email *e) { // no machine, no list, nothing that was put away: that may change after the letter came
    return e && email_live(e->id) && !(e->flags & (F_BULK | F_NOTICE | F_JUNK)) && !e->list_id && !e->list_unsub && !email_in_role(e, ROLE_JUNK) && !email_in_role(e, ROLE_TRASH);
}
void people_got(const Email *e) {
    const Addr *a = &e->from.v[0];
    if (!addr_valid(a->email) || !from_a_person(e)) return;
    Person *p = person_of(a->email);
    const Email *was = p ? email_get(p->got) : NULL;
    if (from_a_person(was) && was->date >= e->date) return;
    if (!written_to(p)) p = person_add(a->email, a->name); // else the name stays that one writes to
    p->got = e->id;
}
bool people_known(const char *address) { return address && (written_to(person_of(address)) || contact_by_email(address)); }

// ── Finding them ────────────────────────────────────────────────
static int word_start(const char *text, const char *prefix) { // of any word; the prefix folded. 1: as it is written, 2: in the other alphabet
    char w[64];
    if (!text) return 0;
    const char *end = text + strlen(text);
    size_t n = strlen(prefix);
    int best = 0;
    while (fold_word(&text, end, w)) if (!strncmp(w, prefix, n)) return 1; else if (!best && word_spelt(w, prefix, false)) best = 2;
    return best;
}
bool name_spelt(const char *name, const char *word) {
    char w[64];
    const char *end = word ? word + strlen(word) : word;
    if (!name || !word || !fold_word(&word, end, w)) return false;
    return word_start(name, w) != 0;
}
void words_folded(const char *text, Buf *out) { // each with a blank before it
    char w[64];
    for (const char *end = text ? text + strlen(text) : NULL; text && fold_word(&text, end, w);) buf_ch(out, ' '), buf_str(out, w);
}
int words_begin(const char *words, const char *w) { // as word_start, in words that are folded already
    size_t n = 0;
    int best = 0;
    for (const char *p = words; *p;) {
        if (*++p == *w && (n || (n = strlen(w))) && !strncmp(p, w, n)) return 1;
        if (!best && ((u8)*p >= 0x80) != ((u8)*w >= 0x80) && word_spelt(p, w, false)) best = 2;
        while (*p && *p != ' ') p++;
    }
    return best;
}
// Every word typed has to start a word of the name or address. 1: as they are written, 2: some in the other alphabet
typedef struct { Vec(struct { char w[64]; }) words; char *small; } Typed; // folded; small: all of it as in an address
static void typed_begin(const char *s, Typed *t) {
    *t = (Typed){.small = xstrdup(s)};
    for (char *p = t->small; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    char w[64];
    for (const char *end = s + strlen(s); fold_word(&s, end, w);) { vec_push(&t->words, ((typeof(*t->words.v)){0})); memcpy(t->words.v[t->words.n - 1].w, w, sizeof w); }
}
static void typed_end(Typed *t) { vec_free(&t->words); free(t->small); }
static int person_fits(const Typed *t, const char *email, const char *of_email, const char *of_name) { // email in small letters; of_: their words, folded
    if (!*t->small || (*email == *t->small && str_starts(email, t->small))) return 1;
    int how = 1;
    for (int i = 0; i < t->words.n; i++) {
        const int a = words_begin(of_name, t->words.v[i].w), b = a == 1 ? 1 : words_begin(of_email, t->words.v[i].w);
        if (!a && !b) return 0;
        if (a != 1 && b != 1) how = 2;
    }
    return t->words.n ? how : 0;
}
static void email_ready(const char *email, Buf *out) { // in small letters, and after a NUL its words
    const size_t from = out->n;
    buf_str(out, email);
    for (size_t i = from; i < out->n; i++) if (out->p[i] >= 'A' && out->p[i] <= 'Z') out->p[i] += 32;
    buf_ch(out, 0);
    words_folded(email, out);
}
// All that is looked at while somebody types, of everybody in one piece, since with every letter all of them are asked: for each his id, then the words of his name, nickname and
// company, then after a \1 each address, and its words. Who changes stands at the end once more, and where he stood there is 0
static struct { Buf b; size_t dead; } said;
static size_t said_next(size_t at) { // behind him
    const char *w = said.b.p + at + sizeof(int);
    for (w += strlen(w) + 1; *w == 1; w += strlen(w) + 1) w += strlen(w) + 1;
    return (size_t)(w + 1 - said.b.p);
}
static void words_add(int id) {
    const Contact *c = contact[id];
    ready[id].words = said.b.n + 1;
    buf_add(&said.b, &id, sizeof id);
    words_folded(c->name, &said.b); words_folded(c->nickname, &said.b); words_folded(c->company, &said.b);
    buf_ch(&said.b, 0);
    for (int k = 0; k < c->emails.n; k++) buf_ch(&said.b, 1), email_ready(c->emails.v[k].value, &said.b), buf_ch(&said.b, 0);
    buf_ch(&said.b, 0);
}
static void words_update(void) {
    contacts_sort();
    for (int i = 0; i < unsaid.n; i++) {
        const int id = unsaid.v[i];
        ready[id].unsaid = false;
        if (ready[id].words) { const size_t at = ready[id].words - 1; memset(said.b.p + at, 0, sizeof id); said.dead += said_next(at) - at; }
        ready[id].words = 0;
        if (contact[id] && !contact[id]->is_group) words_add(id);
    }
    unsaid.n = 0;
    if (said.dead < said.b.n / 2 + 1) return;
    said.b.n = said.dead = 0;
    for (int i = 1; i < n_contact; i++) if (ready[i].words) words_add(i);
}
typedef struct { const char *name, *email; double score; int how; } Hit;
static int hit_cmp(const void *a, const void *b) {
    const Hit *x = a, *y = b;
    if ((x->score < 0) != (y->score < 0)) return x->score < 0 ? 1 : -1; // whoever only wrote to us comes last: Enter must not take a stranger who has the name of a friend
    if (x->how != y->how) return x->how - y->how; // as it is written always comes first
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    int d = strcmp(x->name ? x->name : x->email, y->name ? y->name : y->email);
    return d ? d : strcmp(x->email, y->email);
}
static double score_of(const char *email, i64 now) {
    const Person *p = person_of(email);
    return p ? MAX(faded(p->score, p->last, now), p->seen) : 0;
}
typedef struct { Hit *v; int n, max; } Best;
static void best_add(Best *b, Hit h) { // the first max of them, in their order: with one letter typed it may be everybody
    int at = b->n;
    if (at == b->max && (!at || hit_cmp(&h, &b->v[at - 1]) >= 0)) return;
    for (at -= at == b->max; at > 0 && hit_cmp(&h, &b->v[at - 1]) < 0; at--) b->v[at] = b->v[at - 1];
    b->v[at] = h;
    b->n += b->n < b->max;
}
static int match(const char *prefix, Addr *out, int max, bool writers) {
    Best best = {xmalloc((size_t)MAX(max, 1) * sizeof(Hit)), 0, max};
    Typed typed;
    Buf mail = {0}, name = {0};
    i64 now = clock_now();
    while (prefix && *prefix == ' ') prefix++;
    typed_begin(prefix ? prefix : "", &typed);
    words_update();
    for (const char *w = said.b.p, *end = w + said.b.n; w < end; w++) {
        int id;
        memcpy(&id, w, sizeof id);
        const char *of_name = w += sizeof id;
        w += strlen(w) + 1;
        for (int k = 0; *w == 1; k++) {
            const char *small = w + 1, *of_email = small + strlen(small) + 1;
            w = of_email + strlen(of_email) + 1;
            const int how = id ? person_fits(&typed, small, of_email, of_name) : 0;
            if (!how) continue;
            const Contact *c = contact[id];
            if (k >= c->emails.n) continue; // never
            const char *email = c->emails.v[k].value;
            if (!is_mine(email)) best_add(&best, (Hit){c->name, email, score_of(email, now) + 0.3 + (c->favorite ? 0.5 : 0) - 0.01 * k, how});
        }
    }
    for (int i = 0; i < people.n; i++) {
        const Person *p = &people.v[i];
        const Email *got = written_to(p) ? NULL : email_get(p->got);
        if (!written_to(p) && !(writers && from_a_person(got))) continue;
        mail.n = name.n = 0;
        buf_str(&name, "");
        email_ready(p->email, &mail); words_folded(p->name, &name);
        const int how = person_fits(&typed, mail.p, mail.p + strlen(mail.p) + 1, name.p);
        if (how && !contact_by_email(p->email) && !is_mine(p->email) && !is_blocked(p->email)) best_add(&best, (Hit){p->name, p->email, got ? (double)got->date - 1e12 : score_of(p->email, now), how});
    }
    for (int i = 0; i < best.n; i++) out[i] = (Addr){(char *)best.v[i].name, (char *)best.v[i].email};
    free(best.v); typed_end(&typed); buf_free(&mail); buf_free(&name);
    return best.n;
}
int people_match(const char *prefix, Addr *out, int max) { return match(prefix, out, max, false); }
int contact_complete(const char *prefix, Addr *out, int max) { return match(prefix, out, max, false); }
int contact_complete_to(const char *prefix, Addr *out, int max) { return match(prefix, out, max, true); }
void people_reset(void) {
    for (int i = 1; i < n_contact; i++) after_frame(contact_free, contact[i]), free(ready[i].name);
    free(contact); free(ready);
    contact = NULL;
    ready = NULL;
    vec_free(&turned); vec_free(&unsaid);
    buf_free(&said.b);
    said = (typeof(said)){0};
    n_contact = cap_contact = 0;
    contacts_dirty = true, email_again = false, email_gone = 0;
    vec_free(&by_name);
    dict_free(&by_email); dict_free(&email_more); dict_free(&by_cjid); dict_free(&by_person); dict_free(&became);
    for (int i = 0; i < people.n; i++) { after_frame(free, people.v[i].email); after_frame(free, people.v[i].name); }
    vec_free(&people);
}
void people_save(JW *w) {
    jw_key(w, "people");
    jw_arr(w);
    i64 now = clock_now();
    for (int i = 0; i < people.n; i++) {
        const Person *p = &people.v[i];
        if (faded(p->score, p->last, now) < 0.01) continue; // forgotten
        jw_obj(w);
        jw_kstr(w, "email", p->email);
        if (p->name) jw_kstr(w, "name", p->name);
        jw_key(w, "score"); jw_num(w, p->score);
        jw_kint(w, "last", p->last);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
void people_load(const Json *j) {
    for (const Json *p = json_get(j, "people") ? json_get(j, "people")->child : NULL; p; p = p->next) {
        if (!json_str(p, "email")) continue;
        Person *n = person_add(json_str(p, "email"), json_str(p, "name"));
        if (json_int(p, "last", 0) < n->last) continue; // written to since
        n->score = json_num(p, "score", 0);
        n->last = json_int(p, "last", 0);
    }
}
