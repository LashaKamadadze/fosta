// People: contacts, who was written to and how often, and addresses as text.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/pim.h"
#include <errno.h>
#include <math.h>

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
// RFC 5322 as people and programs really write it: quotes, comments, groups,
// "Last, First <a@b>" without quotes, semicolons between addresses
int addrs_parse(const char *s, Addrs *out) {
    Buf word = {0}, angle = {0}, comment = {0};
    bool quoted = false, had_angle = false;
    int added = 0;
    if (!s) return 0;
    for (;; s++) {
        char c = *s;
        if (c == '"') { // a quoted string
            quoted = true;
            for (s++; *s && *s != '"'; s++) { if (*s == '\\' && s[1]) s++; if (*s != '\r' && *s != '\n') buf_ch(&word, *s); }
            if (!*s) s--;
            continue;
        }
        if (c == '(') {
            int deep = 1;
            for (s++; *s && deep; s++) {
                if (*s == '\\' && s[1]) s++;
                else if (*s == '(') deep++;
                else if (*s == ')' && !--deep) break;
                buf_ch(&comment, *s);
            }
            if (!*s) s--;
            continue;
        }
        if (c == '<') {
            angle.n = 0;
            had_angle = true;
            for (s++; *s && *s != '>' && *s != ','; s++) if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') buf_ch(&angle, *s);
            if (*s != '>') s--;
            // A source route: <@a,@b:c@d>
            const char *colon = angle.n && angle.p[0] == '@' ? strchr(angle.p, ':') : NULL;
            if (colon) buf_drop(&angle, (size_t)(colon - angle.p) + 1);
            continue;
        }
        // "Friends: ana@x.ge, nino@x.ge;" — the name of a group is no address
        if (c == ':' && !had_angle && !(word.n && memchr(word.p, '@', word.n))) { word.n = 0; if (word.p) word.p[0] = 0; quoted = false; continue; }
        if (c && c != ',' && c != ';') { buf_ch(&word, c == '\r' || c == '\n' || c == '\t' ? ' ' : c); continue; }
        // The end of one address; or a comma in "Beridze, Nino <nino@x.ge>"
        trim(&word); trim(&comment);
        if (c == ',' && !had_angle && !quoted && word.n && !memchr(word.p, '@', word.n)) {
            const char *stop = s + 1 + strcspn(s + 1, ",;<@\"");
            if (*stop == '<') { buf_str(&word, ","); continue; }
        }
        const char *mail = had_angle ? (angle.n ? angle.p : "") : word.n ? word.p : "", *name = had_angle ? (word.n ? word.p : NULL) : NULL;
        if (!name && comment.n) name = comment.p; // nino@x.ge (Nino Beridze)
        if (name && *name == '\'' && name[strlen(name) - 1] == '\'' && strlen(name) > 2) { word.p[word.n - 1] = 0; name++; }
        char *swapped = NULL;
        const char *comma = name && !quoted ? strstr(name, ", ") : NULL;
        if (comma && !strchr(comma + 1, ',')) { // Beridze, Nino
            Buf b = {0};
            buf_fmt(&b, "%s %.*s", comma + 2, (int)(comma - name), name);
            swapped = b.p;
        }
        if (str_istarts(mail, "mailto:")) mail += 7;
        if (*mail) { addr_push(out, str_ieq(name, mail) ? NULL : swapped ? swapped : name, mail); added++; }
        free(swapped);
        word.n = angle.n = comment.n = 0;
        if (word.p) word.p[0] = 0;
        quoted = had_angle = false;
        if (!c) break;
    }
    buf_free(&word); buf_free(&angle); buf_free(&comment);
    return added;
}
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
void addr_json(JW *w, const Addrs *a) {
    jw_arr(w);
    for (int i = 0; i < a->n; i++) {
        jw_obj(w);
        if (a->v[i].name) jw_kstr(w, "name", a->v[i].name);
        jw_kstr(w, "email", a->v[i].email);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
void addr_load(const Json *j, Addrs *a) {
    for (const Json *x = j ? j->child : NULL; x; x = x->next) if (json_str(x, "email")) addr_push(a, json_str(x, "name"), json_str(x, "email"));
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
static void photo_file(const Image *im, Buf *out) { // what goes to the server: the very file that came from there or another one, else ours
    if (engine_photo(im->id, out)) return;
    if (im->opaque) jpeg_encode(im->px, im->w, im->h, im->w, 92, out); else png_encode(im->px, im->w, im->h, im->w, out);
}
static void contact_free(void *p) {
    Contact *c = p;
    free(c->jid); free(c->name); free(c->company); free(c->title); free(c->nickname); free(c->notes);
    fields_free(&c->emails); fields_free(&c->phones); fields_free(&c->addresses); fields_free(&c->links);
    vec_free(&c->members);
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
        cap_contact = cap;
    }
    n_contact = MAX(n_contact, id + 1);
}
Contact *contact_get(int id) { return id > 0 && id < n_contact ? contact[id] : NULL; }
static const char *shown_name(const Contact *c) { return c->name && *c->name ? c->name : c->company && *c->company ? c->company : c->emails.n ? c->emails.v[0].value : ""; }
static int by_name_cmp(const void *pa, const void *pb) {
    const Contact *x = contact[*(const int *)pa], *y = contact[*(const int *)pb];
    const char *a = shown_name(x), *b = shown_name(y), *ae = a + strlen(a), *be = b + strlen(b);
    while (a < ae && b < be) {
        u32 p = cp_lower(utf8_next(&a, ae)), q = cp_lower(utf8_next(&b, be));
        if (p != q) return p < q ? -1 : 1;
    }
    int d = (a < ae) - (b < be);
    return d ? d : x->id - y->id;
}
static void contacts_sort(void) {
    if (!contacts_dirty) return;
    contacts_dirty = false;
    by_name.n = 0;
    dict_free(&by_email);
    for (int i = 1; i < n_contact; i++) {
        if (!contact[i]) continue;
        vec_push(&by_name, i);
        for (int k = 0; k < contact[i]->emails.n; k++) {
            u64 h = key_nocase(contact[i]->emails.v[k].value);
            if (!dict_get(&by_email, h)) dict_set(&by_email, h, i);
        }
    }
    if (by_name.n) qsort(by_name.v, (size_t)by_name.n, sizeof(int), by_name_cmp);
}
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
static const char *member_jid(int id) { Contact *c = contact_get(id); return c && c->account == members_of ? c->jid : NULL; }
static void contact_reclassify(const Contact *c) { // somebody known does not write newsletters
    for (int i = 1; c && i < m.n_em; i++) {
        Email *e = email_get(i);
        if (!e || !e->from.n || !(e->flags & (F_BULK | F_NOTICE))) continue;
        int k = 0;
        while (k < c->emails.n && !str_ieq(c->emails.v[k].value, e->from.v[0].email)) k++; // not contact_by_email: its index is made anew after each change
        if (k == c->emails.n) continue;
        email_begin(e, false);
        email_classify(e);
        email_end(e, false);
    }
}
static void *kc_get(int id) { return contact_get(id); }
static void kc_put(int id, const void *from, const void *to) {
    Contact *old = contact_get(id);
    const Contact *t = to;
    if (!t && !old) return;
    if (!t) {
        Op *o = op_new(OP_DEL, old->account);
        o->kind = xstrdup("ContactCard");
        op_id(o, &o->jids, &o->n, old->account, old->jid);
        send_op(o);
        dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
        contact[id] = NULL;
        after_frame(contact_free, old);
        contacts_changed();
        return;
    }
    Contact *n = contact_copy(t);
    n->id = id;
    // Only what the person did to it counts: the photo itself may have come from the server since they began, or since what is undone here
    bool pictured = !old || !photo_same(from ? ((const Contact *)from)->photo : NULL, n->photo);
    if (!pictured) {
        if (n->photo) image_free(n->photo);
        n->photo = image_copy(old->photo);
    }
    n->photo_there = pictured ? n->photo != NULL : old->photo_there;
    Op *o = op_new(OP_PUT, n->account);
    o->kind = xstrdup("ContactCard");
    members_of = n->account;
    bool moves = old && old->account != n->account;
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
    o->json = contact_to_json(n, moves && !raw && !was ? NULL : old, member_jid);
    bool whole = !old || (moves && !raw && !was);
    if (whole ? n->photo != NULL : pictured) {
        Buf file = {0};
        if (n->photo) photo_file(n->photo, &file);
        o->json = contact_photo_json(o->json, whole, n->photo ? &file : NULL);
        buf_free(&file);
    }
    if (raw) { char *patch = o->json; o->json = object_moved_json(raw, patch, 0, false); free(patch); }
    free(was); free(raw);
    if (moves) dict_set(&by_cjid, jid_hash(old->account, old->jid), 0);
    send_op(o);
    contact_place(id);
    contact[id] = n;
    dict_set(&by_cjid, jid_hash(n->account, n->jid), id);
    after_frame(contact_free, old); // its row, with the photo, may be drawn already
    contacts_changed();
    contact_reclassify(n);
}
const KindInfo kind_contact = {kc_get, contact_copy, contact_free, kc_put};
int contact_save(const Contact *c) {
    int id = contact_get(c->id) ? c->id : MAX(n_contact, 1);
    bool fresh = id != c->id;
    Contact t = *c;
    if (!account_of(t.account)) t.account = m.accounts.n ? m.accounts.v[0]->id : 0;
    act_begin();
    change(K_CONTACT, id, &t);
    act_end(fresh ? tr("Added %s to your contacts") : tr("Changed %s"), shown_name(contact[id]));
    return id;
}
void contact_delete(int id) {
    Contact *c = contact_get(id);
    if (!c) return;
    char *name = xstrdup(shown_name(c));
    act_begin();
    for (int i = 1; i < n_contact; i++) { // out of its groups
        Contact *g = contact[i];
        if (!g || !ints_has(g->members.v, g->members.n, id)) continue;
        Contact *t = contact_copy(g);
        for (int k = t->members.n; k-- > 0;) if (t->members.v[k] == id) vec_del(&t->members, k);
        change(K_CONTACT, i, t);
        contact_free(t);
    }
    change(K_CONTACT, id, NULL);
    act_end(tr("Deleted %s"), name);
    free(name);
}
Contact *model_contact(int account, const char *jid) {
    int id = dict_get(&by_cjid, jid_hash(account, jid));
    contacts_dirty = true;
    if (id && contact_get(id)) return contact[id];
    id = MAX(n_contact, 1);
    contact_place(id);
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
    if (two) { after_frame(contact_free, contact[twin]); contact[twin] = NULL; }
    dict_set(&by_cjid, jid_hash(c->account, ref), 0);
    set_str(&c->jid, jid);
    dict_set(&by_cjid, jid_hash(c->account, jid), i);
    if (two) contacts_changed(); else touch(CH_CONTACTS); // nobody is called differently: the order stays, and with it what is sorted by names
}
static size_t digits_of(const char *s, char out[40]) {
    size_t n = 0;
    for (; *s && n < 39; s++) if (*s >= '0' && *s <= '9') out[n++] = *s;
    out[n] = 0;
    return n;
}
static bool same_value(const char *a, const char *b, bool phone) {
    char x[40], y[40];
    if (str_ieq(a, b)) return true;
    size_t nx = phone ? digits_of(a, x) : 0, ny = phone ? digits_of(b, y) : 0, n = MIN(MIN(nx, ny), 9);
    return n >= 7 && !strcmp(x + nx - n, y + ny - n); // +995 599 12 34 56 and 599 12 34 56 are the same line
}
static void fields_add(void *to, const void *from, bool phone) {
    struct { Field *v; int n, cap; } *t = to;
    const struct { Field *v; int n, cap; } *f = from;
    for (int i = 0; i < f->n; i++) {
        int k = 0;
        while (k < t->n && !same_value(t->v[k].value, f->v[i].value, phone)) k++;
        if (k == t->n) vec_push(t, ((Field){xstrdup(f->v[i].label), xstrdup(f->v[i].value)}));
    }
}
static char *folded(const char *s) { // small letters, and one space where there are some
    Buf b = {0};
    buf_str(&b, "");
    bool gap = false;
    for (const char *end = s ? s + strlen(s) : s; s < end;) {
        u32 c = utf8_next(&s, end);
        if (c <= 32 || cp_is_space(c)) { gap = b.n > 0; continue; }
        if (gap) buf_ch(&b, ' ');
        gap = false;
        buf_utf8(&b, cp_lower(c));
    }
    return b.p;
}
static bool holds(const char *a, const char *b, bool all) { // b stands in a, or is all of it
    char *x = folded(a), *y = folded(b);
    bool yes = all ? !strcmp(x, y) : strstr(x, y) != NULL;
    free(x); free(y);
    return yes;
}
static void note_add(Contact *c, const char *s) {
    if (!s || !*s || (c->notes && strstr(c->notes, s))) return;
    Buf b = {0};
    if (c->notes && *c->notes) buf_fmt(&b, "%s\n", c->notes);
    buf_str(&b, s);
    free(c->notes);
    c->notes = b.p;
}
static void word_add(Contact *c, char **to, const char *from) { // there is room for one: the longer way to write it, and another one goes to the notes
    if (!from || !*from || (*to && holds(*to, from, false))) return;
    if (!*to || holds(from, *to, false)) set_str(to, from); else note_add(c, from);
}
// Somebody who is in the contacts already comes in a file: what is new is added, and nothing that is known is lost. The rules are
// those of contacts_merged (app/contacts_data.c), but there the person looks at the two before; here nobody asks, so what finds no room goes to the notes
static Contact *contact_with(const Contact *old, const Contact *new) {
    Contact *c = contact_copy(old);
    word_add(c, &c->name, new->name);
    word_add(c, &c->company, new->company);
    word_add(c, &c->title, new->title);
    word_add(c, &c->nickname, new->nickname);
    note_add(c, new->notes);
    fields_add(&c->emails, &new->emails, false); fields_add(&c->phones, &new->phones, true);
    fields_add(&c->addresses, &new->addresses, false); fields_add(&c->links, &new->links, false);
    if (!c->birthday || (c->birthday < 10000 && new->birthday % 10000 == c->birthday)) c->birthday = new->birthday ? new->birthday : c->birthday;
    if (!c->photo && !c->photo_there) c->photo = image_copy(new->photo);
    for (int i = 0; i < new->members.n; i++) if (!ints_has(c->members.v, c->members.n, new->members.v[i])) vec_push(&c->members, new->members.v[i]);
    return c;
}
static bool gained(const Contact *a, const Contact *b) { // b is what contact_with made of a: fields are only ever added
    return !str_eq(a->name, b->name) || !str_eq(a->company, b->company) || !str_eq(a->title, b->title) || !str_eq(a->nickname, b->nickname) || !str_eq(a->notes, b->notes) ||
           a->emails.n != b->emails.n || a->phones.n != b->phones.n || a->addresses.n != b->addresses.n || a->links.n != b->links.n || a->members.n != b->members.n ||
           a->birthday != b->birthday || !a->photo != !b->photo;
}
static const char *called(const Contact *c) { return c->name && *c->name ? c->name : c->company ? c->company : ""; }
static bool any_same(const void *va, const void *vb, bool phone) {
    const struct { Field *v; int n, cap; } *a = va, *b = vb;
    for (int i = 0; i < a->n; i++) for (int k = 0; k < b->n; k++) if (*a->v[i].value && same_value(a->v[i].value, b->v[k].value, phone)) return true;
    return false;
}
// Who is here while a file comes in, by address and by name. The usual index is made anew after every change, which is too slow for that
typedef struct { int id, next; } Called;
typedef struct { Dict emails, names; Vec(Called) same; } Here;
static void here_add(Here *h, int id) {
    const Contact *c = contact[id];
    for (int k = 0; k < c->emails.n; k++) { u64 e = key_nocase(c->emails.v[k].value); if (!dict_get(&h->emails, e)) dict_set(&h->emails, e, id); }
    char *name = folded(called(c));
    u64 key = key_nocase(name) ^ (u64)c->is_group;
    free(name);
    for (int i = dict_get(&h->names, key); i; i = h->same.v[i - 1].next) if (h->same.v[i - 1].id == id) return;
    vec_push(&h->same, ((Called){id, dict_get(&h->names, key)}));
    dict_set(&h->names, key, h->same.n);
}
static Contact *here_find(const Here *h, const Contact *c, int account) { // in this account before any other
    char *name = folded(called(c));
    int first = dict_get(&h->names, key_nocase(name) ^ (u64)c->is_group); // a hash of 64 bits; groups among groups
    free(name);
    #define EACH(x) (int i = first, at; i && (at = h->same.v[i - 1].id, true); i = h->same.v[i - 1].next) if ((x = contact[at]))
    Contact *x;
    if (c->emails.n && !c->is_group) { // an address says who it is. Two may share one: then the one of this name
        for EACH(x) if (any_same(&x->emails, &c->emails, false)) return x;
        x = contact_get(dict_get(&h->emails, key_nocase(c->emails.v[0].value)));
        if (x && !x->is_group) return x;
    }
    for (int own = 1; own >= 0; own--) for EACH(x) {
        if ((x->account == account) != own) continue;
        if (c->is_group) { if (*called(c)) return x; continue; }
        // Without an address: the name, and the number, for an office has one number for many. Who has no number either: the name and the company
        if (x->birthday && c->birthday && x->birthday % 10000 != c->birthday % 10000) continue;
        if (c->phones.n ? any_same(&x->phones, &c->phones, true) : !c->emails.n && *called(c) && holds(x->company, c->company, true)) return x;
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
void contacts_read_text(const char *p, size_t size, ContactFile *out) {
    *out = (ContactFile){0};
    out->n = vcard_foreign(p, size, &out->v, import_seconds(size));
    if (out->n < 0) snprintf(out->err, sizeof out->err, "%s", tr("This file could not be read."));
}
void contacts_read_free(ContactFile *f) {
    for (int i = 0; i < f->n; i++) contact_free(f->v[i]);
    free(f->v);
    *f = (ContactFile){0};
}
bool contacts_import_text(const char *p, size_t size, char err[256]) {
    ContactFile f;
    contacts_read_text(p, size, &f);
    return contacts_import_read(&f, err);
}
bool contacts_import_read(ContactFile *f, char err[256]) {
    came_new = came_known = 0;
    Contact **v = f->v;
    const int n = f->n;
    if (n < 0) { snprintf(err, 256, "%s", f->err); contacts_read_free(f); return false; }
    int *ids = xcalloc((size_t)MAX(n, 1), sizeof *ids), before = MAX(n_contact, 1), changed = 0, account = m.accounts.n ? m.accounts.v[0]->id : 0;
    u8 *seen = xcalloc((size_t)before, 1); // of those who were here: 1 came in the file, 2 and got something from it. One may come twice
    Here here = {0};
    for (int i = before - 1; i > 0; i--) if (contact_get(i)) here_add(&here, i);
    // Of two with one address the first in the list counts, as in contact_by_email
    for (int i = before - 1; i > 0; i--) for (int k = 0; contact_get(i) && k < contact[i]->emails.n; k++) dict_set(&here.emails, key_nocase(contact[i]->emails.v[k].value), i);
    act_begin();
    for (int pass = 0; pass < 2; pass++) // people first, then the groups they are in
        for (int i = 0; i < n; i++) {
            Contact *c = v[i];
            if (c->is_group != (pass == 1)) continue;
            Contact *old = here_find(&here, c, account);
            c->account = old ? old->account : account;
            for (int k = c->members.n; !old && k-- > 0;) { int at = -1 - c->members.v[k]; if (at >= 0 && at < n && contact_get(ids[at])) c->account = contact[ids[at]]->account; } // where its people are
            for (int k = c->members.n; k-- > 0;) { // written as -1 - place in the file. A group can name only those of its own account
                int at = -1 - c->members.v[k];
                const Contact *who = at >= 0 && at < n ? contact_get(ids[at]) : NULL;
                if (who && who->account == c->account) c->members.v[k] = who->id; else vec_del(&c->members, k);
            }
            Contact *both = old ? contact_with(old, c) : NULL;
            bool more = !old || gained(old, both);
            ids[i] = old ? old->id : MAX(n_contact, 1);
            if (ids[i] < before) seen[ids[i]] |= more ? 3 : 1; else if (!old && !c->is_group) came_new++;
            if (more) change(K_CONTACT, ids[i], both ? both : c), here_add(&here, ids[i]);
            if (both) contact_free(both);
        }
    for (int i = 1; i < before; i++) if (seen[i] && !contact[i]->is_group) came_known++, changed += seen[i] > 1;
    if (came_new) act_end(came_new == 1 ? tr("Imported 1 contact") : tr("Imported %d contacts"), came_new);
    else if (changed) act_end(changed == 1 ? tr("Updated 1 contact") : tr("Updated %d contacts"), changed);
    else act_end("%s", tr("Imported groups of contacts")); // or nothing at all, and then there is nothing to take back
    contacts_read_free(f);
    free(ids); free(seen);
    dict_free(&here.emails); dict_free(&here.names); vec_free(&here.same);
    if (!n) snprintf(err, 256, "%s", tr("There are no contacts in this file."));
    return n > 0;
}
bool contacts_export(const char *path, char err[256]) {
    contacts_sort();
    const Contact **v = xmalloc((size_t)MAX(by_name.n, 1) * sizeof *v);
    for (int i = 0; i < by_name.n; i++) v[i] = contact[by_name.v[i]];
    Buf b = {0};
    vcard_write(v, by_name.n, &b);
    free(v);
    bool ok = write_chosen(path, b.p ? b.p : "", b.n, 0600);
    if (!ok) file_unwritten(err);
    buf_free(&b);
    return ok;
}

// ── People written to ───────────────────────────────────────────
// Each letter counts one; what lies back counts half as much every 40 days
typedef struct { char *email, *name; double score, seen; i64 last; } Person; // seen: from letters in Sent, told anew at every start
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
bool people_known(const char *address) { return address && (person_of(address) || contact_by_email(address)); }

// ── Names in the other alphabet ─────────────────────────────────
// ნინო is Nino, and ყიფიანი Kipiani, Qipiani or Yipiani. Both words are folded (fold_word), one is Georgian, one Latin
static const char *const SPELT[33][4] = { // from ა on; the national transliteration first, then what people write
    {"a"}, {"b"}, {"g"}, {"d"}, {"e"}, {"v", "w"}, {"z"}, {"t"}, {"i"}, {"k", "c"}, {"l"}, {"m"}, {"n"}, {"o"}, {"p"}, {"zh", "j"}, {"r"}, {"s"}, {"t"}, {"u"}, {"p", "f", "ph"},
    {"k", "q"}, {"gh", "g"}, {"q", "y", "k"}, {"sh"}, {"ch"}, {"ts", "c", "tz"}, {"dz"}, {"ts", "w", "tz", "c"}, {"ch", "tch"}, {"kh", "x", "h"}, {"j", "dj"}, {"h"}};
static int geo_letter(const char *s) { // its place in SPELT, or -1
    const u8 *u = (const u8 *)s;
    if (u[0] != 0xE1 || u[1] != 0x83 || u[2] < 0x90 || u[2] > 0xB0) return -1;
    return u[2] - 0x90;
}
static bool spelt(const char *g, const char *l, bool latin_typed, bool whole) {
    if (latin_typed ? !*l : !*g) return !whole || (!*l && !*g);
    int at = *g ? geo_letter(g) : -1;
    if (at < 0) return false;
    for (int i = 0; i < 4 && SPELT[at][i]; i++) {
        const char *w = SPELT[at][i];
        size_t n = 0;
        while (w[n] && w[n] == l[n]) n++;
        if (w[n]) { if (latin_typed && !whole && n && !l[n]) return true; continue; } // "nino k" on the way to "kh"
        if (spelt(g + 3, l + n, latin_typed, whole)) return true;
        if (l[n] && l[n] == l[n - 1] && geo_letter(g + 3) != at && spelt(g + 3, l + n + 1, latin_typed, whole)) return true; // Anna is ანა
    }
    return false;
}
bool word_spelt(const char *word, const char *typed, bool whole) { // typed begins this word, or is it, written in the other alphabet
    bool g = geo_letter(typed) >= 0;
    if (g == (geo_letter(word) >= 0) || (u8)*(g ? word : typed) >= 0x80) return false;
    return g ? spelt(typed, word, false, whole) : spelt(word, typed, true, whole);
}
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
// Every word typed has to start a word of the name or address. 1: as they are written, 2: some in the other alphabet
static int person_fits(const char *name, const char *email, const char *more, const char *typed) {
    if (email && str_istarts(email, typed)) return 1;
    char w[64];
    const char *s = typed, *end = typed + strlen(typed);
    int k = 0, how = 1;
    while (fold_word(&s, end, w)) {
        int a = word_start(name, w), b = a == 1 ? 1 : word_start(email, w), c = a == 1 || b == 1 ? 1 : word_start(more, w);
        if (!a && !b && !c) return 0;
        if (a != 1 && b != 1 && c != 1) how = 2;
        k++;
    }
    return k > 0 || !*typed ? how : 0;
}
typedef struct { const char *name, *email; double score; int how; } Hit;
static int hit_cmp(const void *a, const void *b) {
    const Hit *x = a, *y = b;
    if (x->how != y->how) return x->how - y->how; // as it is written always comes first
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    int d = strcmp(x->name ? x->name : x->email, y->name ? y->name : y->email);
    return d ? d : strcmp(x->email, y->email);
}
static double score_of(const char *email, i64 now) {
    const Person *p = person_of(email);
    return p ? MAX(faded(p->score, p->last, now), p->seen) : 0;
}
int people_match(const char *prefix, Addr *out, int max) {
    Vec(Hit) hits = {0};
    i64 now = clock_now();
    while (prefix && *prefix == ' ') prefix++;
    if (!prefix) prefix = "";
    contacts_sort();
    for (int i = 1; i < n_contact; i++) {
        const Contact *c = contact[i];
        if (!c || c->is_group) continue;
        for (int k = 0; k < c->emails.n; k++) {
            const char *email = c->emails.v[k].value;
            char more[256];
            snprintf(more, sizeof more, "%s %s", c->nickname ? c->nickname : "", c->company ? c->company : "");
            int how = is_mine(email) ? 0 : person_fits(c->name, email, more, prefix);
            if (how) vec_push(&hits, ((Hit){c->name, email, score_of(email, now) + 0.3 + (c->favorite ? 0.5 : 0) - 0.01 * k, how}));
        }
    }
    for (int i = 0; i < people.n; i++) {
        const Person *p = &people.v[i];
        if (contact_by_email(p->email) || is_mine(p->email) || is_blocked(p->email)) continue;
        int how = person_fits(p->name, p->email, NULL, prefix);
        if (how) vec_push(&hits, ((Hit){p->name, p->email, score_of(p->email, now), how}));
    }
    if (hits.n) qsort(hits.v, (size_t)hits.n, sizeof(Hit), hit_cmp);
    int n = MIN(hits.n, max);
    for (int i = 0; i < n; i++) out[i] = (Addr){(char *)hits.v[i].name, (char *)hits.v[i].email};
    vec_free(&hits);
    return n;
}
int contact_complete(const char *prefix, Addr *out, int max) { return people_match(prefix, out, max); }
void people_reset(void) {
    for (int i = 1; i < n_contact; i++) after_frame(contact_free, contact[i]);
    free(contact);
    contact = NULL;
    n_contact = cap_contact = 0;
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
