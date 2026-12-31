// People: contacts, who was written to and how often, and addresses as text.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/pim.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>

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
static Dict by_email, by_cjid;
static bool contacts_dirty;
// What all of them are asked again and again, by id: sorting, and finding with every letter typed. Made anew only for those who are different now, for there may be 50,000
typedef struct { char *name; size_t words; bool turned, unsaid; } Ready; // name: as it is shown, in small letters. words: see words_update; 0: he is not in there
static Ready *ready;
static Ints turned, unsaid; // whose name is no longer right, and whose words
static void contact_turned(int id) { if (!ready[id].turned) ready[id].turned = true, vec_push(&turned, id); }

static void fields_free(void *v) {
    struct { Field *v; int n, cap; } *f = v;
    for (int i = 0; i < f->n; i++) { free(f->v[i].label); free(f->v[i].value); }
    vec_free(f);
}
static Image *image_copy(const Image *im) {
    if (!im) return NULL;
    Image *c = image_new(im->w, im->h);
    memcpy(c->px, im->px, (size_t)im->w * (size_t)im->h * sizeof *c->px); // photos stand still
    c->opaque = im->opaque;
    c->id = im->id; // the same picture: engine_photo knows it by that, and nothing is drawn anew
    return c;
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
static void photo_encode(const Image *im, Buf *out) {
    if (im->opaque) jpeg_encode(im->px, im->w, im->h, im->w, 92, out); else png_encode(im->px, im->w, im->h, im->w, out);
}
static void photo_file(const Image *im, Buf *out) { // what goes to the server: the very file that came from there or another one, else ours
    if (!engine_photo(im->id, out)) photo_encode(im, out);
}
static void contact_free(void *p) {
    Contact *c = p;
    free(c->jid); free(c->name); free(c->company); free(c->title); free(c->nickname); free(c->notes);
    fields_free(&c->emails); fields_free(&c->phones); fields_free(&c->addresses); fields_free(&c->links);
    vec_free(&c->members);
    free(c->card);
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
    n->photo = image_copy(c->photo);
    n->card = c->card ? xstrdup(c->card) : NULL;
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
        if (!is || id < is) dict_set(&by_email, h, id);
    }
}
static void contacts_sort(void) { // who is as before stays where he is, and the others are put in between
    if (!contacts_dirty) return;
    contacts_dirty = false;
    stamp++;
    Buf small = {0};
    int n = 0, k = 0;
    for (int i = 0; i < by_name.n; i++) if (!ready[by_name.v[i]].turned) by_name.v[n++] = by_name.v[i];
    const bool less = n < by_name.n; // whose addresses may be in the index still
    by_name.n = n;
    for (int i = 0; i < turned.n; i++) {
        const int id = turned.v[i];
        Ready *r = &ready[id];
        free(r->name);
        r->name = NULL, r->turned = false;
        if (!r->unsaid) r->unsaid = true, vec_push(&unsaid, id);
        if (!contact[id]) continue;
        small.n = 0;
        for (const char *t = shown_name(contact[id]), *end = t + strlen(t); t < end;) buf_utf8(&small, cp_lower(utf8_next(&t, end)));
        r->name = xstrndup(small.n ? small.p : "", small.n);
        turned.v[k++] = id;
    }
    turned.n = 0;
    buf_free(&small);
    if (less) dict_free(&by_email);
    for (int i = 0; less && i < n; i++) email_note(by_name.v[i]);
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
int contact_count(void) { contacts_sort(); return by_name.n; }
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
    char *card = c->card ? xstrdup(c->card) : engine_object(c->account, "ContactCard", c->jid);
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
static Dict met; // the addresses of those who are new or changed: an address book brings 20,000 of them, and there may be 100,000 letters, so these are looked through once for all
void people_settled(void) { // somebody known does not write newsletters
    for (int i = 1; met.used && i < m.n_em; i++) {
        Email *e = email_get(i);
        if (!e || !e->from.n || !(e->flags & (F_BULK | F_NOTICE)) || !e->from.v[0].email || !dict_get(&met, key_nocase(e->from.v[0].email))) continue;
        email_begin(e, false);
        email_classify(e);
        email_end(e, false);
    }
    dict_free(&met);
}
static void contact_met(const Contact *c) { for (int k = 0; k < c->emails.n; k++) if (c->emails.v[k].value) dict_set(&met, key_nocase(c->emails.v[k].value), 1); }
static void *kc_get(int id) { return contact_get(id); }
static void kc_put(int id, const void *from_, const void *to) {
    Contact *old = contact_get(id), *from = (Contact *)from_;
    const Contact *t = to;
    if (!old && (!t || from)) return; // somebody has deleted them elsewhere: that is not ours to take back
    char *card = old ? card_of(old) : NULL;
    char *seen = !t ? xstrdup(from && from->card ? from->card : card) : NULL; // what went into the one it was merged with
    if (from && card && !(t && t->card)) free(from->card), from->card = xstrdup(card); // what it is changed or deleted from: Undo needs all of it
    if (!t) {
        free(card);
        Op *o = op_new(OP_DEL, old->account);
        o->kind = xstrdup("ContactCard");
        o->json = seen; // batch_people takes it away again where nothing was merged
        op_id(o, &o->jids, &o->n, old->account, old->jid);
        send_op(o);
        dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
        contact[id] = NULL;
        after_frame(contact_free, old);
        contact_turned(id);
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
        n->photo = image_copy(old->photo);
    }
    n->photo_there = !old ? n->photo || n->photo_there : pictured ? n->photo != NULL : old->photo_there;
    Op *o = op_new(OP_PUT, n->account);
    o->kind = xstrdup("ContactCard");
    bool moves = old && old->account != n->account;
    if (!old || moves) n->book = 0; // the server says which one it came to
    if (moves) batch_forget(old->account, old->jid);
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
    const bool whole = !old || (moves && !raw && !was);
    o->json = raw ? object_moved_json(raw, patch, NULL, NULL) : !old ? xstrdup(now) : whole ? object_moved_json(now, "{}", NULL, NULL) : xstrdup(patch);
    if (whole ? n->photo != NULL : pictured) {
        Buf file = {0};
        if (n->photo) photo_file(n->photo, &file);
        o->json = contact_photo_json(o->json, whole, n->photo ? &file : NULL);
        buf_free(&file);
    }
    free(was); free(raw); free(patch); free(now);
    if (moves) dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
    if (old && !moves && !n->is_group) o->group = 1; // see batch_people
    if (str_eq(o->json, "{}") && !o->group) op_free(o); else send_op(o); // nothing that the server would have to know. But whether the one is still there into which others go it has to say
    contact_place(id);
    contact[id] = n;
    dict_set(&by_cjid, jid_hash(n->account, n->jid), id);
    after_frame(contact_free, old); // its row, with the photo, may be drawn already
    contact_turned(id);
    contacts_changed();
    contact_met(n);
}
const KindInfo kind_contact = {kc_get, contact_copy, contact_free, kc_put};
int contacts_account(void) { // where somebody new goes: the first account, unless its server is known to keep no contacts, for it would refuse all of them (968)
    for (int i = 0; i < m.accounts.n; i++) {
        const Account *a = m.accounts.v[i];
        const bool known = a->state == ACC_OK || a->can_send_later || a->can_sieve || a->can_vacation || a->can_calendar;
        if (!a->parent && (a->can_contacts || !known)) return a->id;
    }
    return m.accounts.n ? m.accounts.v[0]->id : 0;
}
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
void contacts_gone(const int *ids, int n) {
    Dict who = {0};
    for (int i = 0; i < n; i++) if (contact_get(ids[i])) dict_set(&who, dict_of(ids[i]), 1);
    act_begin();
    for (int i = 1; i < n_contact; i++) { // out of their groups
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
    for (int i = 0; i < n; i++) if (contact_get(ids[i])) change(K_CONTACT, ids[i], NULL);
    act_end(tr("Deleted %d contacts"), n);
    dict_free(&who);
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
    after_frame(contact_free, contact[id]);
    contact[id] = NULL;
    contact_turned(id);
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
    if (two) { after_frame(contact_free, contact[twin]); contact[twin] = NULL; contact_turned(twin); }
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
    if (!c->photo && !c->photo_there) c->photo = image_copy(new->photo);
    for (int i = 0; i < new->members.n; i++) if (!ints_has(c->members.v, c->members.n, new->members.v[i])) vec_push(&c->members, new->members.v[i]);
    return c;
}
static bool gained(const Contact *a, const Contact *b) { // b is what contact_with made of a: fields are only ever added
    #define SAME(f) str_eq(a->f ? a->f : "", b->f ? b->f : "")
    return !SAME(name) || !SAME(company) || !SAME(title) || !SAME(nickname) || !SAME(notes) || a->favorite != b->favorite ||
           a->emails.n != b->emails.n || a->phones.n != b->phones.n || a->addresses.n != b->addresses.n || a->links.n != b->links.n || a->members.n != b->members.n ||
           a->birthday != b->birthday || !a->photo != !b->photo;
    #undef SAME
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
static void here_add(Here *h, int id) {
    const Contact *c = contact[id];
    for (int k = 0; k < c->emails.n; k++) here_note(h, &h->emails, key_nocase(c->emails.v[k].value), id);
    here_note(h, &h->names, name_hash(c), id);
}
// Whom the file means, of those who are here; NULL: somebody new. An address alone does not say who it is: a family has one, an office has one
// for everybody. So the names have to agree too, and when in doubt they stay two. In this account before any other
static Contact *here_find(const Here *h, const Contact *c, int account) {
    const int first = dict_get(&h->names, name_hash(c)); // groups among groups
    #define EACH(from, x) (int i = from, at; i && (at = h->same.v[i - 1].id, true); i = h->same.v[i - 1].next) if ((x = contact[at]))
    Contact *x;
    if (c->emails.n && !c->is_group) {
        for (int own = 1; own >= 0; own--) for EACH(first, x) if ((x->account == account) == own && fields_share(&x->emails, &c->emails, false) && contacts_agree(x, c)) return x;
        for (int own = 1; own >= 0; own--) {
            Contact *one = NULL;
            bool several = false;
            for (int k = 0; k < c->emails.n; k++) for EACH(dict_get(&h->emails, key_nocase(c->emails.v[k].value)), x) {
                if (x == one || x->is_group || (x->account == account) != own) continue;
                Contact ageless = *x; // father and son of one name: then a name that fits both of them says nothing
                ageless.birthday = 0;
                if (contacts_agree(x, c)) several |= one != NULL, one = x; else several |= contacts_agree(&ageless, c);
            }
            if (one) return several ? NULL : one;
        }
    }
    for (int own = 1; own >= 0; own--) for EACH(first, x) {
        if ((x->account == account) != own) continue;
        if (c->is_group) { if (*called(c)) return x; continue; }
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
void contacts_read_text(const char *p, size_t size, ContactFile *out) {
    *out = (ContactFile){0};
    out->n = vcard_foreign(p, size, &out->v, import_seconds(size));
    if (vcard_set) memcpy(out->set, vcard_set()->set, sizeof out->set), out->unsure = !vcard_set()->sure;
    if (out->n < 0) snprintf(out->err, sizeof out->err, "%s", tr("This file could not be read."));
    // Most of them will be new: what that takes is made here, beside the window
    if (out->n > 0) out->made = xcalloc((size_t)out->n, sizeof *out->made);
    for (int i = 0; i < out->n; i++) {
        if (out->v[i]->is_group) continue;
        Contact *c = contact_copy(out->v[i]);
        char *json = contact_to_json(c, NULL);
        card_shown(c, xstrdup(json));
        c->photo_there |= c->photo != NULL;
        if (c->photo) {
            Buf file = {0};
            photo_encode(c->photo, &file);
            json = contact_photo_json(json, true, &file);
            buf_free(&file);
        }
        out->made[i] = (ContactMade){c, contact_copy(c), json};
    }
}
void contacts_read_free(ContactFile *f) {
    for (int i = 0; i < f->n; i++) {
        contact_free(f->v[i]);
        if (f->made && f->made[i].is) contact_free(f->made[i].is), contact_free(f->made[i].after), free(f->made[i].json);
    }
    free(f->v); free(f->made);
    *f = (ContactFile){0};
}
bool contacts_import_text(const char *p, size_t size, char err[256]) {
    ContactFile f;
    contacts_read_text(p, size, &f);
    return contacts_import_read(&f, err);
}
static void contact_new(int id, int account, ContactMade *made) { // what kc_put does for somebody new. Takes him
    Op *o = op_new(OP_PUT, account);
    o->kind = xstrdup("ContactCard");
    o->temp = temp_next();
    o->json = made->json;
    Contact *both[] = {made->is, made->after};
    for (int i = 0; i < 2; i++) free(both[i]->jid), both[i]->jid = temp_ref(o->temp), both[i]->id = id, both[i]->account = account;
    contact_place(id);
    contact[id] = made->is;
    dict_set(&by_cjid, jid_hash(account, made->is->jid), id);
    contact_turned(id);
    contacts_changed();
    contact_met(made->is);
    send_op(o);
    change_made(K_CONTACT, id, made->after);
    *made = (ContactMade){0};
}
static void *file_free(void *user) { contacts_read_free(user); free(user); return NULL; }
static void file_done(ContactFile *f) { // to throw away 20,000 people takes a while too
    ContactFile *all = xmalloc(sizeof *all);
    pthread_t t;
    *all = *f;
    *f = (ContactFile){0};
    if (all->n > 500 && !pthread_create(&t, NULL, file_free, all)) pthread_detach(t); else file_free(all);
}
bool contacts_import_read(ContactFile *f, char err[256]) {
    came_new = came_known = 0;
    Contact **v = f->v;
    const int n = f->n;
    if (n < 0) { snprintf(err, 256, "%s", f->err); contacts_read_free(f); return false; }
    int *ids = xcalloc((size_t)MAX(n, 1), sizeof *ids), before = MAX(n_contact, 1), changed = 0, account = contacts_account();
    u8 *seen = xcalloc((size_t)before, 1); // of those who were here: 1 came in the file, 2 and got something from it. One may come twice
    Here here = {0};
    for (int i = before - 1; i > 0; i--) if (contact_get(i) && !contact_readonly(contact[i])) here_add(&here, i); // where nothing can be added to somebody, they come in beside
    act_begin();
    for (int pass = 0; pass < 2; pass++) // people first, then the groups they are in
        for (int i = 0; i < n; i++) {
            Contact *c = v[i];
            if (c->is_group != (pass == 1)) continue;
            Ints who = {0}; // written as -1 - place in the file
            for (int k = 0; k < c->members.n; k++) { const int at = -1 - c->members.v[k]; if (at >= 0 && at < n && contact_get(ids[at])) vec_push(&who, ids[at]); }
            do { // a group can name only those of its own account. Where its people lie in two, there is one of this name in each: nobody drops out of it in silence (964)
                int home = who.n ? contact[who.v[0]]->account : account, left = 0;
                for (int k = 0; k < who.n; k++) if (contact[who.v[k]]->account == account) home = account;
                c->members.n = 0;
                for (int k = 0; k < who.n; k++) if (contact[who.v[k]]->account == home) vec_push(&c->members, who.v[k]); else who.v[left++] = who.v[k];
                who.n = left;
                Contact *old = here_find(&here, c, home);
                if (old && c->members.n && old->account != home) old = NULL;
                c->account = old ? old->account : home;
                Contact *both = old ? contact_with(old, c) : NULL;
                bool more = !old || gained(old, both);
                ids[i] = old ? old->id : MAX(n_contact, 1);
                if (ids[i] < before) seen[ids[i]] |= more ? 3 : 1; else if (!old && !c->is_group) came_new++;
                if (!old && f->made[i].is) contact_new(ids[i], home, &f->made[i]), here_add(&here, ids[i]);
                else if (more) change(K_CONTACT, ids[i], both ? both : c), here_add(&here, ids[i]);
                if (both) contact_free(both);
            } while (who.n);
            vec_free(&who);
        }
    for (int i = 1; i < before; i++) if (seen[i] && !contact[i]->is_group) came_known++, changed += seen[i] > 1;
    if (came_new) act_end(came_new == 1 ? tr("Imported 1 contact") : tr("Imported %d contacts"), came_new);
    else if (changed) act_end(changed == 1 ? tr("Updated 1 contact") : tr("Updated %d contacts"), changed);
    else act_end("%s", tr("Imported groups of contacts")); // or nothing at all, and then there is nothing to take back
    file_done(f);
    free(ids); free(seen);
    dict_free(&here.emails); dict_free(&here.names); vec_free(&here.same);
    if (!n) snprintf(err, 256, "%s", tr("There are no contacts in this file."));
    return n > 0;
}
static bool photo_came_as(const void *im, Buf *file) { return engine_photo(((const Image *)im)->id, file); }
bool contacts_export(const char *path, char err[256]) {
    contacts_sort();
    const Contact **v = xmalloc((size_t)MAX(by_name.n, 1) * sizeof *v);
    for (int i = 0; i < by_name.n; i++) v[i] = contact[by_name.v[i]];
    Buf b = {0};
    vcard_photo = photo_came_as;
    vcard_write(v, by_name.n, &b);
    vcard_photo = NULL;
    int late = 0; // photos that have not come from the server yet
    for (int i = 0; i < by_name.n; i++) late += v[i]->photo_there && !v[i]->photo;
    free(v);
    bool ok = write_chosen(path, b.p ? b.p : "", b.n, 0600);
    if (!ok) file_unwritten(err);
    else if (late == 1) snprintf(err, 256, "%s", tr("Exported, but without 1 photo that has not been loaded."));
    else if (late) snprintf(err, 256, tr("Exported, but without %d photos that have not been loaded."), late);
    buf_free(&b);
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
    contacts_dirty = true;
    vec_free(&by_name);
    dict_free(&by_email); dict_free(&by_cjid); dict_free(&by_person);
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
