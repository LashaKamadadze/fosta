// The contact editor, groups, twins, and deleting.
#include "app/contacts.h"
#include "app/calendar.h"
#include "app/shell.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include <math.h>
#include <pthread.h>

typedef Vec(Field) Fields;
enum { K_EMAIL, K_PHONE, K_ADDRESS, K_LINK, KINDS };
static const struct { const char *add, *hint; Icon icon; const char *labels[4]; } kinds[KINDS] = {
    {"Address", "name@example.com", IC_INBOX, {"home", "work", "other", NULL}},
    {"Phone", "+995 599 12 34 56", IC_NONE, {"mobile", "home", "work", "other"}},
    {"Postal address", "Street, town, country", IC_LOCATION, {"home", "work", "other", NULL}},
    {"Web page", "https://", IC_LINK, {"home", "work", "other", NULL}},
};
typedef struct { int kind, serial; char *label; Buf value; } Line;
static struct {
    bool open, started, shut;
    Contact *c;
    Buf name, company, title, nickname, birthday, notes;
    Vec(Line) lines;
    int serial, focus;       // the line to put the cursor into
    bool more;               // title and nickname shown
    bool birthday_bad;
    bool notes_done;         // Ctrl+Enter in the notes: the field has taken the key (791)
    Image *own_photo;        // the one shown: the contact may be replaced or deleted while it is open here
    bool photo_changed;      // chosen or taken away here
    bool waits, photo_came;  // Save was pressed while a photo was being read: it is done with that photo
    int gone;                // the contact it was, deleted meanwhile
    char *before;
    char *first;             // the form as it was opened: what differs from it has been written by somebody here
    Contact *raw;            // the contact as it was then; NULL: a new one
    char *photo_text;        // the new photo as it is kept
    int label_of;
    Vec(int) groups, were;   // which it is in here; and which it was in when the form was opened
} ed;

static u32 opened; // how often: a photo that comes late is for the contact it was dropped on
static struct { bool open, started; int group, with; Buf name; } gn; // naming a group

static Fields *fields_of(Contact *c, int kind) {
    return (Fields *)(kind == K_EMAIL ? (void *)&c->emails : kind == K_PHONE ? (void *)&c->phones : kind == K_ADDRESS ? (void *)&c->addresses : (void *)&c->links);
}

// ── Opening and saving ──────────────────────────────────────────
static void add_line(int kind, const char *label, const char *value) {
    Line l = {.kind = kind, .serial = ++ed.serial, .label = xstrdup(label ? label : "")};
    cal_set_text(&l.value, value);
    // Lines of a kind stay together
    int at = ed.lines.n;
    for (int i = 0; i < ed.lines.n; i++) if (ed.lines.v[i].kind > kind) { at = i; break; }
    vec_push(&ed.lines, l);
    for (int i = ed.lines.n - 1; i > at; i--) ed.lines.v[i] = ed.lines.v[i - 1];
    ed.lines.v[at] = l;
}
static void clear(void) {
    photo_close();
    for (int i = 0; i < ed.lines.n; i++) free(ed.lines.v[i].label), buf_free(&ed.lines.v[i].value);
    ed.lines.n = 0;
    contact_free(ed.c);
    ed.c = NULL;
    photo_free(ed.own_photo);
    ed.own_photo = NULL;
    free(ed.before), free(ed.first), free(ed.photo_text);
    ed.before = ed.first = ed.photo_text = NULL;
    contact_free(ed.raw);
    ed.raw = NULL;
    ed.groups.n = ed.were.n = 0;
    ed.photo_changed = ed.waits = false;
    ed.gone = 0;
}
static void set_string(char **to, const Buf *b) {
    free(*to);
    *to = b->n ? xstrdup(b->p) : NULL;
}
static bool has_scheme(const char *s) { // "xmpp:nino@post.example", and not "post.example:8080"
    size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+.-");
    return n > 1 && s[n] == ':' && (str_starts(s + n, "://") || (!memchr(s, '.', n) && !(s[n + 1] >= '0' && s[n + 1] <= '9')));
}
static bool was_there(int kind, const char *value) { // as somebody else has written it: it stays so
    const Fields *f = ed.raw ? fields_of(ed.raw, kind) : NULL;
    for (int i = 0; f && i < f->n; i++) if (str_eq(f->v[i].value, value)) return true;
    return false;
}
static bool birthday_written(int *b) { // what stands there since the form was opened is right as it is: the 30th of February, a year of two digits. Read again it would say something else, or keep the form from being saved (861)
    char t[64];
    birthday_text(ed.c->birthday, t, sizeof t);
    if (ed.c->birthday && str_eq(ed.birthday.p, t)) { *b = ed.c->birthday; return true; }
    return birthday_parse(ed.birthday.p ? ed.birthday.p : "", b);
}
static void collect(Contact *c) {
    set_string(&c->name, &ed.name);
    set_string(&c->company, &ed.company);
    set_string(&c->title, &ed.title);
    set_string(&c->nickname, &ed.nickname);
    set_string(&c->notes, &ed.notes);
    int b;
    if (birthday_written(&b)) c->birthday = b;
    for (int k = 0; k < KINDS; k++) {
        Fields *f = fields_of(c, k);
        for (int i = 0; i < f->n; i++) free(f->v[i].label), free(f->v[i].value);
        f->n = 0;
        for (int i = 0; i < ed.lines.n; i++) {
            const Line *l = &ed.lines.v[i];
            if (l->kind != k || !l->value.n) continue;
            if (k == K_LINK && !has_scheme(l->value.p) && !was_there(k, l->value.p)) {
                Buf url = {0}; // without the arena of a frame: it is asked for without a window, too
                buf_fmt(&url, "https://%s", l->value.p);
                field_add(f, l->label, url.p);
                buf_free(&url);
            } else field_add(f, l->label, l->value.p);
        }
    }
}
static char *state_text(void) {
    Contact *c = contact_copy(ed.c);
    collect(c);
    Buf b = {0};
    buf_fmt(&b, "%s|%s|%s|%s|%s|%s|%d|%d", c->name ? c->name : "", c->company ? c->company : "", c->title ? c->title : "", c->nickname ? c->nickname : "", c->notes ? c->notes : "",
            ed.birthday.p ? ed.birthday.p : "", c->favorite, ed.photo_changed);
    for (int k = 0; k < KINDS; k++) for (int i = 0; i < fields_of(c, k)->n; i++) buf_fmt(&b, "|%d%s=%s", k, fields_of(c, k)->v[i].label, fields_of(c, k)->v[i].value);
    for (int i = 0; i < ed.groups.n; i++) buf_fmt(&b, "|g%d", ed.groups.v[i]);
    contact_free(c);
    return b.p;
}
bool contact_editor_unsaved(void) {
    if (!ed.open) return false;
    char *now = state_text();
    const bool changed = !str_eq(now, ed.before);
    free(now);
    return changed;
}

// ── The form as it stands (see calendar_editor.c) ───────────────
static const char *const kind_keys[KINDS] = {"emails", "phones", "addresses", "links"};
static const char *const written[] = {"name", "company", "title", "nickname", "birthday", "notes"};
static Buf *written_in(int i) { Buf *const v[] = {&ed.name, &ed.company, &ed.title, &ed.nickname, &ed.birthday, &ed.notes}; return v[i]; }
static char *form_text(void) {
    JW w = {0};
    jw_obj(&w);
    for (int i = 0; i < COUNT(written); i++) jw_kstr(&w, written[i], written_in(i)->n ? written_in(i)->p : "");
    for (int k = 0; k < KINDS; k++) {
        jw_key(&w, kind_keys[k]);
        jw_arr(&w);
        for (int i = 0; i < ed.lines.n; i++) if (ed.lines.v[i].kind == k) { jw_obj(&w); jw_kstr(&w, "label", ed.lines.v[i].label); jw_kstr(&w, "value", ed.lines.v[i].value.n ? ed.lines.v[i].value.p : ""); jw_end_obj(&w); }
        jw_end_arr(&w);
    }
    jw_key(&w, "groups");
    jw_arr(&w);
    for (int i = 0; i < ed.groups.n; i++) { const Contact *g = contact_get(ed.groups.v[i]); if (g && g->jid) jw_str(&w, g->jid); }
    jw_end_arr(&w);
    jw_kbool(&w, "more", ed.more); jw_kbool(&w, "favorite", ed.c->favorite); jw_kbool(&w, "photo", ed.photo_changed);
    jw_end_obj(&w);
    return w.b.p;
}
static bool same_json(const Json *a, const Json *b) {
    if (!a || !b) return a == b;
    Buf x = {0}, y = {0};
    json_write(a, &x), json_write(b, &y);
    bool same = str_eq(x.p, y.p);
    buf_free(&x), buf_free(&y);
    return same;
}
static void line_out(int i) { free(ed.lines.v[i].label), buf_free(&ed.lines.v[i].value); vec_del(&ed.lines, i); }
static bool same_line(const Json *a, const Json *b) { return str_eq(json_str(a, "label"), json_str(b, "label")) && str_eq(json_str(a, "value"), json_str(b, "value")); }
static int line_at(int kind, const Json *j) { // where it stands in the form; -1: nowhere
    for (int i = 0; i < ed.lines.n; i++) if (ed.lines.v[i].kind == kind && str_eq(ed.lines.v[i].label, json_str(j, "label")) && str_eq(ed.lines.v[i].value.n ? ed.lines.v[i].value.p : "", json_str(j, "value"))) return i;
    return -1;
}
// The lines of one kind, one by one: what was changed, added or taken away here is done to those that stand there now, and the others stay
static void lines_lay(int kind, const Json *now, const Json *was) {
    if (!was) {
        for (int i = ed.lines.n; i-- > 0;) if (ed.lines.v[i].kind == kind) line_out(i);
        for (const Json *j = now->child; j; j = j->next) add_line(kind, json_str(j, "label"), json_str(j, "value"));
        return;
    }
    const int n = now->len, m = was->len;
    int *pair = xmalloc((size_t)(n + m + 1) * sizeof *pair), *back = pair + n; // of each line the one that it was, and the other way round
    for (int i = 0; i < n + m; i++) pair[i] = -1;
    for (int pass = 0; pass < 4; pass++) { // the same; the same words; the same label; and what is left, in its order
        int i = 0;
        for (const Json *j = now->child; j; j = j->next, i++) {
            int k = 0;
            for (const Json *w = was->child; w && pair[i] < 0; w = w->next, k++) {
                const bool words = str_eq(json_str(j, "value"), json_str(w, "value")), label = str_eq(json_str(j, "label"), json_str(w, "label"));
                if (back[k] < 0 && (pass == 0 ? words && label : pass == 1 ? words : pass == 2 ? label : n == m)) pair[i] = k, back[k] = i;
            }
        }
    }
    for (int k = 0; k < m; k++) { const int at = back[k] < 0 ? line_at(kind, json_at(was, k)) : -1; if (at >= 0) line_out(at); }
    int i = 0;
    for (const Json *j = now->child; j; j = j->next, i++) {
        const Json *w = pair[i] < 0 ? NULL : json_at(was, pair[i]);
        if (w && same_line(w, j)) continue;
        const int at = w ? line_at(kind, w) : -1;
        const char *value = json_str(j, "value");
        if (at >= 0) { free(ed.lines.v[at].label), ed.lines.v[at].label = xstrdup(json_str(j, "label")); cal_set_text(&ed.lines.v[at].value, value); }
        else if (line_at(kind, j) < 0) add_line(kind, json_str(j, "label"), value);
    }
    free(pair);
}
static bool names(const Json *list, const char *jid) { for (const Json *j = list && list->type == J_ARR ? list->child : NULL; j; j = j->next) if (j->type == J_STR && str_eq(j->str, jid)) return true; return false; }
static void form_lay(const Json *now, const Json *was) { // was NULL: all of it
    #define MINE(key) (json_get(now, key) && (!was || !same_json(json_get(now, key), json_get(was, key))))
    for (int i = 0; i < COUNT(written); i++) if (MINE(written[i])) cal_set_text(written_in(i), json_str(now, written[i]));
    int b;
    ed.birthday_bad = !birthday_written(&b);
    for (int k = 0; k < KINDS; k++) {
        if (!MINE(kind_keys[k])) continue;
        lines_lay(k, json_get(now, kind_keys[k]), was ? json_get(was, kind_keys[k]) : NULL);
    }
    if (!was) ed.groups.n = 0;
    for (int i = 0; i < contact_count() && json_get(now, "groups"); i++) { // as with the lines: only those into which or out of which it was taken here
        const Contact *g = contact_at(i);
        if (!g->is_group || g->account != ed.c->account) continue;
        const bool in = names(json_get(now, "groups"), g->jid);
        int at = 0;
        while (at < ed.groups.n && ed.groups.v[at] != g->id) at++;
        if (in == (was ? names(json_get(was, "groups"), g->jid) : false) || in == (at < ed.groups.n)) continue;
        if (in) vec_push(&ed.groups, g->id); else vec_del(&ed.groups, at);
    }
    if (MINE("favorite")) ed.c->favorite = json_bool(now, "favorite", false);
    ed.more |= json_bool(now, "more", false);
    #undef MINE
}
static bool same_raw(const Contact *a, const Contact *b) { // as far as the form shows it
    #define SAME(f) str_eq(a->f ? a->f : "", b->f ? b->f : "")
    bool same = SAME(name) && SAME(company) && SAME(title) && SAME(nickname) && SAME(notes) && a->birthday == b->birthday && a->favorite == b->favorite;
    #undef SAME
    for (int k = 0; same && k < KINDS; k++) {
        const Fields *x = fields_of((Contact *)a, k), *y = fields_of((Contact *)b, k);
        same = x->n == y->n;
        for (int i = 0; same && i < x->n; i++) same = str_eq(x->v[i].value, y->v[i].value) && str_eq(x->v[i].label, y->v[i].label);
    }
    return same;
}
char *contact_form_text(void) {
    if (!contact_editor_unsaved()) return NULL;
    const Account *a = account_get(ed.c->account);
    const Image *im = ed.photo_changed ? ed.c->photo : NULL;
    if (im && !ed.photo_text) { // as it is, 320 x 384: nothing has to be decoded when it comes back
        Buf b = {0};
        base64_encode(im->px, (size_t)im->w * (size_t)im->h * 4, false, &b);
        ed.photo_text = b.p;
    }
    char *now = form_text();
    JW w = {0};
    jw_obj(&w);
    jw_kint(&w, "account", ed.c->account); jw_kstr(&w, "email", a ? a->email : "");
    jw_kbool(&w, "new", !ed.raw);
    if (ed.raw) jw_kstr(&w, "jid", ed.raw->jid ? ed.raw->jid : ""), jw_kstr(&w, "name", ed.raw->name ? ed.raw->name : "");
    if (im) { jw_key(&w, "photo"); jw_obj(&w); jw_kint(&w, "w", im->w); jw_kint(&w, "h", im->h); jw_kbool(&w, "opaque", im->opaque); jw_kstr(&w, "px", ed.photo_text); jw_end_obj(&w); }
    if (ed.first) jw_key(&w, "was"), jw_raw(&w, ed.first);
    jw_key(&w, "now"); jw_raw(&w, now);
    jw_end_obj(&w);
    free(now);
    return w.b.p;
}
static bool nowhere(void) { // said before anybody writes something that would be lost
    if (contacts_kept()) return false;
    if (app.ui) ui_toast(app.ui, tr("Your mail server keeps no contacts."), NULL, NULL, NULL);
    return true;
}
void contact_editor_open(int contact, const char *email, const char *name) {
    if (contact && !ed.open && contacts_only_read(&contact, 1)) return;
    if (!contact && nowhere()) return;
    clear();
    const Contact *old = contact_get(contact);
    opened++;
    ed.c = contact_copy(old);
    const Image *was = ed.c->photo;
    if (was) ed.c->photo = ed.own_photo = photo_cut(was, .5f, .5f, 1, was->w, was->h);
    if (!old) ed.c->id = 0, ed.c->account = contacts_account();
    const char *shown = old ? old->name : name && !str_ieq(name, email) ? name : "";
    cal_set_text(&ed.name, shown);
    cal_set_text(&ed.company, ed.c->company);
    cal_set_text(&ed.title, ed.c->title);
    cal_set_text(&ed.nickname, ed.c->nickname);
    cal_set_text(&ed.notes, ed.c->notes);
    char t[64];
    birthday_text(ed.c->birthday, t, sizeof t);
    cal_set_text(&ed.birthday, t);
    ed.birthday_bad = false;
    ed.more = (ed.c->title && *ed.c->title) || (ed.c->nickname && *ed.c->nickname);
    for (int k = 0; k < KINDS; k++) for (int i = 0; i < fields_of(ed.c, k)->n; i++) add_line(k, fields_of(ed.c, k)->v[i].label, fields_of(ed.c, k)->v[i].value);
    if (email && *email) {
        bool have = false;
        for (int i = 0; i < ed.lines.n; i++) have |= str_ieq(ed.lines.v[i].value.p, email);
        if (!have) add_line(K_EMAIL, "home", email);
    }
    bool any_mail = false, any_phone = false;
    for (int i = 0; i < ed.lines.n; i++) any_mail |= ed.lines.v[i].kind == K_EMAIL, any_phone |= ed.lines.v[i].kind == K_PHONE;
    if (!any_mail) add_line(K_EMAIL, "home", "");
    if (!old && !any_phone) add_line(K_PHONE, "mobile", "");
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->is_group && contact && contact_in_group(contact, contact_at(i)->id)) vec_push(&ed.groups, contact_at(i)->id), vec_push(&ed.were, contact_at(i)->id);
    ed.raw = old ? contact_copy(contact_get(contact)) : NULL;
    ed.before = state_text();
    ed.first = form_text();
    ed.open = true;
    ed.started = ed.shut = false;
    ed.focus = 0;
    if (app.ui) ui_repaint(app.ui);
}
static void save(void) {
    collect(ed.c);
    const Contact *old = contact_get(ed.c->id);
    if (old && !ed.photo_changed) ed.c->photo = old->photo; // not a new picture of the same face for the server
    act_group_begin();
    int id = contact_save(ed.c);
    for (int i = 0; i < contact_count(); i++) {
        const Contact *g = contact_at(i);
        if (!g->is_group) continue;
        int gid = g->id;
        bool want = false, was = false;
        for (int k = 0; k < ed.groups.n; k++) want |= ed.groups.v[k] == gid;
        for (int k = 0; k < ed.were.n && ed.c->id; k++) was |= ed.were.v[k] == gid;
        if (want != was) contact_set_group(id, gid, want); // into another one it may have been put elsewhere, while the form was open (860)
    }
    bool fresh = !ed.c->id;
    const Contact *now = contact_get(id);
    const char *name = now && now->name && *now->name ? now->name : now && now->emails.n ? now->emails.v[0].value : tr("Contact");
    char what[256];
    snprintf(what, sizeof what, fresh ? tr("Added %s") : tr("Changed %s"), name);
    act_group_end(what);
    form_closed(FORM_CONTACT, true);
    clear();
    ed.open = false;
    if (app.view == VIEW_CONTACTS) contacts_show(id);
    else ui_toast(app.ui, tr(fresh ? "Added to contacts" : "Saved the contact"), NULL, NULL, NULL);
}
static void got_photo(Image *im, void *user) {
    (void)user;
    if (!ed.open) { image_free(im); return; }
    photo_free(ed.own_photo);
    free(ed.photo_text);
    ed.photo_text = NULL;
    ed.own_photo = im;
    ed.c->photo = im;
    ed.photo_changed = ed.photo_came = true;
}

// The contact has changed while the form is open, here or on another device: what was written stays, the rest follows
static void follow(void) {
    const Contact *c = contact_get(ed.c->id);
    if (!c || !ed.raw || same_raw(c, ed.raw) || photo_pending()) return;
    char *text = form_text();
    Arena a = {0};
    const Json *now = json_parse(&a, text, strlen(text)), *was = ed.first ? json_parse(&a, ed.first, strlen(ed.first)) : NULL;
    const bool mine = contact_editor_unsaved(), started = ed.started, shut = ed.shut, photo = ed.photo_changed;
    Image *own = photo ? ed.own_photo : NULL;
    const bool shown = own && ed.c->photo == own;
    if (own) ed.own_photo = NULL, ed.c->photo = NULL;
    contact_editor_open(ed.c->id, NULL, NULL);
    form_lay(now, was);
    if (photo) {
        photo_free(ed.own_photo);
        ed.own_photo = own;
        ed.c->photo = shown ? own : NULL;
        ed.photo_changed = true;
    }
    ed.started = started, ed.shut = shut;
    if (mine && contact_editor_unsaved()) ui_toast(app.ui, tr("This contact was changed meanwhile. What you wrote stays."), NULL, NULL, NULL);
    free(text);
    arena_free(&a);
}
static const Contact *kept_one(const Json *o, int account) {
    const char *jid = json_str(o, "jid"), *name = json_str(o, "name");
    for (int i = 0; jid && i < contact_count(); i++) if (contact_at(i)->account == account && str_eq(contact_at(i)->jid, jid)) return contact_at(i);
    const Contact *one = NULL;
    for (int i = 0; jid && *jid == '#' && i < contact_count(); i++) // made a moment before, and the server has given it a name since
        if (contact_at(i)->account == account && !contact_at(i)->is_group && name && *name && str_eq(contact_at(i)->name, name)) {
            if (one) return NULL; // two of this name: nobody can say which
            one = contact_at(i);
        }
    return one;
}
static bool is_there(void) { // one that is the same in everything was saved a moment before the end. Rather a form too many than one that is lost
    if (ed.photo_changed || ed.birthday_bad) return false;
    Contact *c = contact_copy(ed.c);
    collect(c);
    bool there = false;
    for (int i = 0; i < contact_count() && !there; i++) {
        const Contact *x = contact_at(i);
        there = !x->is_group && x->account == c->account && same_raw(x, c);
        for (int k = 0; there && k < ed.groups.n; k++) there = contact_in_group(x->id, ed.groups.v[k]);
    }
    contact_free(c);
    return there;
}
bool contact_form_open(void) { return ed.open || gn.open; }
void contact_form_shut(void) { clear(); ed.open = false; }
FormBack contact_form_back(const Json *o, bool late, const char **back) {
    const Json *now = json_get(o, "now"), *photo = json_get(o, "photo");
    if (!now) return FORM_NOTHING;
    const Account *a = account_get((int)json_int(o, "account", 0));
    if (a && !str_eq(a->email, json_str(o, "email"))) a = NULL; // another one has its number by now
    if (a && !a->loaded) return FORM_LATER;
    const bool fresh = json_bool(o, "new", true), settled = !a || late || (a->state == ACC_OK && a->sync >= 1);
    const Contact *c = fresh || !a ? NULL : kept_one(o, a->id);
    if (!fresh && !c && !settled) return FORM_LATER;
    if (c && contact_readonly(c)) c = NULL, a = NULL; // meanwhile: it goes among one's own
    if (!account_count()) return FORM_LATER; // it waits for one, on the disk
    contact_editor_open(c ? c->id : 0, NULL, NULL);
    if (!c && a) ed.c->account = a->id;
    Arena arena = {0};
    const Json *first = json_parse(&arena, ed.first, strlen(ed.first));
    const char *say = c && !same_json(first, json_get(o, "was")) ? tr("The contact you were changing is back, not saved yet. It was changed elsewhere meanwhile.") : c || fresh ? tr("The contact you were writing is back. It is not saved yet.")
                    : tr("The contact you were changing is no longer there. What you wrote is back as a new one, not saved yet.");
    arena_free(&arena);
    form_lay(now, c ? json_get(o, "was") : NULL);
    if (json_bool(now, "photo", false)) {
        const int w = (int)json_int(photo, "w", 0), h = (int)json_int(photo, "h", 0);
        const char *px = json_str(photo, "px");
        Buf b = {0};
        photo_free(ed.own_photo);
        ed.own_photo = NULL, ed.c->photo = NULL;
        if (px && w > 0 && h > 0 && w <= 1024 && h <= 1024 && base64_decode(px, strlen(px), &b) && b.n == (size_t)w * (size_t)h * 4) {
            Image *im = image_new(w, h);
            memcpy(im->px, b.p, b.n);
            im->opaque = json_bool(photo, "opaque", false);
            ed.own_photo = im, ed.c->photo = im;
        }
        buf_free(&b);
        ed.photo_changed = true;
    }
    if (c ? !contact_editor_unsaved() : is_there()) { contact_form_shut(); return FORM_NOTHING; }
    if (!c) free(ed.before), ed.before = xstrdup("");
    *back = say;
    return FORM_OPENED;
}

// ── The dialog ──────────────────────────────────────────────────
enum { ICON_COL = 36, ROW = 36, GAP = 10 };
void phone_icon(UI *ui, float x, float y, Color c) { // the icon set has none
    dl_border(ui->d, rect(x + 3, y, 10, 16), c, 2.5f, 1.3f);
    dl_rect(ui->d, rect(x + 6.5f, y + 12, 3, 1.3f), c, .6f);
}
static void kind_icon(UI *ui, int kind, float x, float y, Color c) {
    if (kind == K_PHONE) phone_icon(ui, x, y, c);
    else dl_icon(ui->d, kinds[kind].icon, x, y, 16, c);
}
static float fields_view(UI *ui, float x, float y, float w) {
    const Theme *t = ui->t;
    float top = y, fx = x + ICON_COL, fw = w - ICON_COL;
    // The stamp as it will look, the names beside it
    Addr who = {ed.name.n ? ed.name.p : (char *)"", ed.lines.n && ed.lines.v[0].value.n ? ed.lines.v[0].value.p : ed.name.n ? ed.name.p : (char *)""};
    char letters[12] = "";
    addr_letters(&who, letters);
    Rect stamp = rect(x, y, 90, 108);
    char seed[128];
    int sn = 0;
    for (const char *p = *who.email ? who.email : "new"; *p && sn < 127; p++) seed[sn++] = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p; // as stamp_view does
    seed[sn] = 0;
    dl_stamp(ui->d, stamp, seed, letters, 0, 0, ed.c->photo, t->dark);
    Id pid = ID("ce-photo");
    Hit ph = ui_hit(ui, pid, stamp);
    bool reading = photo_reading(ui);
    if (reading) {
        dl_rect(ui->d, inset(stamp, 5, 5), with_alpha(0xff000000, .45f), 2);
        ui_spinner(ui, stamp.x + 45, stamp.y + 54, 12, 0xffffffff);
        ui_access(ui, ID("ce-reading"), stamp, "status", tr("Opening the file"), NULL);
        if (ph.hover) ui_cursor(ui, CUR_POINTER);
    } else if (ph.hover) dl_rect(ui->d, inset(stamp, 5, 5), with_alpha(0xff000000, .45f), 2), dl_icon(ui->d, IC_IMAGE, stamp.x + 33, stamp.y + 42, 24, 0xffffffff), ui_cursor(ui, CUR_POINTER);
    if (ui_focus_visible(ui, pid)) ui_focus_ring(ui, stamp, 4);
    ui_tooltip(ui, pid, stamp, tr("Choose a photo"));
    ui_access(ui, pid, stamp, "button", tr("Choose a photo"), NULL);
    if (ph.clicked) photo_choose(got_photo, NULL);
    size_t dn;
    ui_drop_for(ui, 6ull << 60 | opened);
    if (ui_drag_over(ui, stamp, "text/uri-list")) ui_frame(ui, stamp, 3, 2);
    const char *dropped = ui_drop(ui, stamp, "text/uri-list", &dn);
    ui_drop_for(ui, 0);
    if (dropped) photo_drop(dropped, dn, got_photo, NULL);
    float nx = x + 90 + 20, nw = w - 110;
    Id nid = ID("ce-name");
    if (!ed.started) ui_focus(ui, nid), ed.started = true;
    ui_field(ui, nid, rect(nx, y, nw, 42), &ed.name, (FieldOpt){.placeholder = tr("Name"), .type = T_READ});
    ui_access(ui, nid, rect(nx, y, nw, 42), "text", tr("Name"), ed.name.p);
    ui_field(ui, ID("ce-company"), rect(nx, y + 52, nw, ROW), &ed.company, (FieldOpt){.placeholder = tr("Company")});
    ui_access(ui, ID("ce-company"), rect(nx, y + 52, nw, ROW), "text", tr("Company"), ed.company.p);
    if (ed.c->photo) {
        const Rect off = rect(x - 6, y + 112, 104, 28);
        if (ui_button(ui, ID("ce-nophoto"), off, IC_NONE, tr("Remove|photo"), BTN_QUIET | BTN_SMALL)) ed.c->photo = NULL, ed.photo_changed = true;
        ui_access(ui, ID("ce-nophoto"), off, "button", tr("Remove photo"), NULL); // whose word is too long to be shown there
    }
    y += 98;
    if (ed.more) {
        const float half = (nw - 10) / 2, hint = MAX(text_width_l(ui->d, ui_type(ui, T_BODY), tr("Job"), -1), text_width_l(ui->d, ui_type(ui, T_BODY), tr("Nickname"), -1)) + 28;
        const bool apart = half < hint; // under each other where the hints would be cut
        Rect job = rect(nx, y, apart ? nw : half, ROW), nick = apart ? rect(nx, y + ROW + GAP, nw, ROW) : rect(nx + half + 10, y, half, ROW);
        ui_field(ui, ID("ce-title"), job, &ed.title, (FieldOpt){.placeholder = tr("Job")});
        ui_field(ui, ID("ce-nick"), nick, &ed.nickname, (FieldOpt){.placeholder = tr("Nickname")});
        ui_access(ui, ID("ce-title"), job, "text", tr("Job"), ed.title.p);
        ui_access(ui, ID("ce-nick"), nick, "text", tr("Nickname"), ed.nickname.p);
        if (apart) y += ROW + GAP;
        y += ROW + GAP;
    }
    const float more_w = ui_button_width(ui, IC_PLUS, tr("Job and nickname"), BTN_QUIET | BTN_SMALL);
    const bool more = !ed.more, beside = more_w <= nw + 10; // else it goes under the stamp, over the whole width
    if (more && beside && ui_button(ui, ID("ce-more"), rect(nx - 10, y - 4, more_w, 28), IC_PLUS, tr("Job and nickname"), BTN_QUIET | BTN_SMALL)) ed.more = true;
    y = MAX(y + 6, top + (ed.c->photo ? 150 : 124));
    if (more && !beside) {
        if (ui_button(ui, ID("ce-more"), rect(x - 10, y - 4, MIN(more_w, w + 20), 28), IC_PLUS, tr("Job and nickname"), BTN_QUIET | BTN_SMALL)) ed.more = true;
        y += 34;
    }

    // Everything there can be several of
    int gone = -1;
    float lw = 104; // the label is whole, and where that leaves too little for the value, that goes below it: a narrow window, large text
    for (int i = 0; i < ed.lines.n; i++) lw = MAX(lw, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY_MED), contact_label(ed.lines.v[i].label, "Label"), -1)) + 36);
    lw = MIN(lw, fw - 36);
    const bool under = fw - lw - 6 - 36 < ui_line(ui, 150);
    for (int i = 0; i < ed.lines.n; i++) {
        Line *l = &ed.lines.v[i];
        if (i == 0 || ed.lines.v[i - 1].kind != l->kind) kind_icon(ui, l->kind, x, y + 10, t->text3);
        const char *label = contact_label(l->label, "Label");
        Rect lb = rect(fx, y, lw, ROW);
        if (ui_button(ui, ID("ce-label%d", l->serial), lb, IC_NONE, label, BTN_QUIET | BTN_LEFT_ALIGN)) ed.label_of = l->serial, ui_menu_open_rect(ui, ID("ce-labels"), lb);
        dl_icon(ui->d, IC_CHEVRON_DOWN, lb.x + lb.w - 20, y + 12, 12, t->text3);
        Id id = ID("ce-value%d", l->serial);
        Rect fr = under ? rect(fx, y + ROW, fw, ROW) : rect(fx + lw + 6, y, fw - lw - 6 - 36, ROW);
        if (ed.focus == l->serial) ui_focus(ui, id), ed.focus = 0;
        ui_field(ui, id, fr, &l->value, (FieldOpt){.placeholder = tr(kinds[l->kind].hint)});
        ui_access(ui, id, fr, "text", tr(kinds[l->kind].add), l->value.p);
        if (l->kind == K_EMAIL && l->value.n && !addr_valid(l->value.p) && !ui_has_focus(ui, id)) dl_icon(ui->d, IC_WARNING, fr.x + fr.w - 26, y + 10, 16, t->warn), ui_tooltip(ui, ID("ce-warn%d", l->serial), fr, tr("This is not a complete address"));
        if (ui_icon_button(ui, ID("ce-out%d", l->serial), rect(fx + fw - 30, y + 3, 30, 30), IC_CLOSE, tr("Remove"), BTN_SMALL)) gone = i;
        y += (under ? 2 * ROW : ROW) + (i + 1 < ed.lines.n && ed.lines.v[i + 1].kind == l->kind ? 6 : GAP + 2);
    }
    if (gone >= 0) free(ed.lines.v[gone].label), buf_free(&ed.lines.v[gone].value), vec_del(&ed.lines, gone);
    if (ui_menu_is_open(ui, ID("ce-labels"))) {
        for (int i = 0; i < ed.lines.n; i++) {
            Line *l = &ed.lines.v[i];
            if (l->serial != ed.label_of) continue;
            MenuItem m[4];
            int n = 0;
            for (int k = 0; k < 4 && kinds[l->kind].labels[k]; k++) m[n++] = (MenuItem){.label = contact_label(kinds[l->kind].labels[k], ""), .id = k + 1, .checked = str_ieq(l->label, kinds[l->kind].labels[k])};
            int got = ui_menu(ui, ID("ce-labels"), m, n, false);
            if (got) free(l->label), l->label = xstrdup(kinds[l->kind].labels[got - 1]), ed.focus = l->serial;
        }
    }
    Rect add = rect(fx - 6, y - 2, ui_button_width(ui, IC_PLUS, tr("Add a field"), BTN_QUIET | BTN_SMALL), 30);
    if (ui_button(ui, ID("ce-add"), add, IC_PLUS, tr("Add a field"), BTN_QUIET | BTN_SMALL)) ui_menu_open_rect(ui, ID("ce-kinds"), add);
    MenuItem m[KINDS];
    for (int i = 0; i < KINDS; i++) m[i] = (MenuItem){.label = tr(kinds[i].add), .icon = kinds[i].icon, .id = i + 1};
    int got = ui_menu(ui, ID("ce-kinds"), m, KINDS, false);
    if (got) add_line(got - 1, kinds[got - 1].labels[0], ""), ed.focus = ed.serial;
    y += 30 + GAP;

    // Birthday, in words
    dl_icon(ui->d, IC_CALENDAR, x, y + 10, 16, t->text3);
    Id bid = ID("ce-birthday");
    int f = ui_field(ui, bid, rect(fx, y, fw, ROW), &ed.birthday, (FieldOpt){.placeholder = tr("Birthday, 24 May 1990 for example")});
    ui_access(ui, bid, rect(fx, y, fw, ROW), "text", tr("Birthday"), ed.birthday.p);
    if (f & FIELD_CHANGED) ed.birthday_bad = false;
    if (f & (FIELD_BLUR | FIELD_ENTER)) {
        int b;
        char text[64];
        ed.birthday_bad = !birthday_written(&b);
        if (!ed.birthday_bad) birthday_text(b, text, sizeof text), cal_set_text(&ed.birthday, text);
    }
    if (ed.birthday_bad) y += ROW + 2, ui_text(ui, rect(fx, y, fw, 20), T_SMALL, t->danger, -1, tr("Write a day and a month, the year if you know it")), y += 20 + GAP;
    else y += ROW + GAP;

    // Groups, as things to switch on
    int groups = 0;
    float gx = fx;
    for (int i = 0; i < contact_count(); i++) {
        const Contact *g = contact_at(i);
        if (!g->is_group || g->account != ed.c->account) continue; // a group holds contacts of its own account
        if (!groups++) dl_icon(ui->d, IC_PEOPLE, x, y + 8, 16, t->text3);
        int at = -1;
        for (int k = 0; k < ed.groups.n; k++) if (ed.groups.v[k] == g->id) at = k;
        float bw = ui_button_width(ui, at >= 0 ? IC_CHECK : IC_NONE, g->name, BTN_SMALL);
        if (gx > fx && gx + bw > fx + fw) gx = fx, y += 36;
        if (ui_button(ui, ID("ce-group%d", g->id), rect(gx, y + 1, bw, 30), at >= 0 ? IC_CHECK : IC_NONE, g->name, BTN_SMALL | (at >= 0 ? BTN_ON : BTN_PLAIN))) {
            if (at >= 0) vec_del(&ed.groups, at);
            else vec_push(&ed.groups, g->id);
        }
        gx += bw + 6;
    }
    if (groups) y += 30 + GAP + 4;
    dl_icon(ui->d, IC_FILE_TEXT, x, y + 10, 16, t->text3);
    ed.notes_done = ui_field(ui, ID("ce-notes"), rect(fx, y, fw, 84), &ed.notes, (FieldOpt){.placeholder = tr("Notes"), .multiline = true}) & FIELD_ENTER;
    ui_access(ui, ID("ce-notes"), rect(fx, y, fw, 84), "text", tr("Notes"), ed.notes.p);
    y += 84 + GAP;
    return y - top;
}
void view_contact_editor(void) {
    UI *ui = app.ui;
    if (!ui) return;
    contacts_dialogs();
    if (!ed.open) return;
    if (ed.c->id && !contact_get(ed.c->id)) { // deleted meanwhile, here or on another device
        char *now = state_text();
        bool same = str_eq(now, ed.before);
        free(now);
        ui_toast(ui, same ? tr("This contact was deleted") : tr("This contact was deleted. Add it again to keep what you wrote."), NULL, NULL, NULL);
        ed.gone = ed.c->id;
        ed.c->id = 0;
        if (same) { form_closed(FORM_CONTACT, false); clear(); ed.open = false; return; }
        contact_free(ed.raw), ed.raw = NULL;
    }
    follow();
    form_look(FORM_CONTACT);
    if (ed.gone && contact_get(ed.gone)) ed.c->id = ed.gone, ed.gone = 0; // and taken back
    const Theme *t = ui->t;
    static float content = 480;
    // Where the two answers do not stand side by side the first says it shorter; what is said about the photo gets a line of its own
    const float foot_w = MIN(560, ui->w - 32) - 48 - (ed.c->id ? 44 : 0), no_w = ui_button_width(ui, IC_NONE, tr("Cancel"), BTN_PLAIN);
    const char *label = tr(ed.c->id ? "Save" : "Add contact"), *why = tr("The photo is still being read.");
    if (!ed.c->id && ui_button_width(ui, IC_NONE, label, BTN_PRIMARY) + 8 + no_w > foot_w) label = tr("Add");
    const bool waits = ed.waits && !photo_open(), above = waits && foot_w - ui_button_width(ui, IC_NONE, label, BTN_PRIMARY) - 8 - no_w - 12 < text_width_l(ui->d, ui_type(ui, T_SMALL), why, -1);
    float foot_h = 64 + (above ? ui_line(ui, 24) : 0), h = MIN(24 + content + foot_h, MIN(ui->h - 48, 760));
    Rect body;
    bool keep = true;
    int end = 0;
    if (ui_modal_begin(ui, ID("contact-editor"), &keep, 560, h, &body)) {
        ui_access(ui, ID("contact-editor"), body, "dialog", ed.c->id && ed.name.n ? ed.name.p : tr("New contact"), NULL);
        const bool asleep = form_asleep(ui, FORM_CONTACT, body);
        ed.started |= asleep; // no field gets the keyboard
        if (ui_key(ui, KEY_ESC, 0)) keep = false; // before the fields take it
        Rect foot = cut_bottom(&body, foot_h);
        Scroll s = ui_scroll_begin(ui, ID("ce-scroll"), body, content + 24);
        float used = fields_view(ui, body.x + 24, body.y + 24 - *s.offset, body.w - 48);
        if (fabsf(used - content) > .5f) content = used, ui_repaint(ui);
        ui_scroll_end(ui, &s);
        dl_rect(ui->d, rect(foot.x + 1, foot.y, foot.w - 2, 1), t->line, 0);
        Rect wr = rect(foot.x + 24, foot.y + 6, foot.w - 48, ui_line(ui, 24));
        foot = rect(foot.x + 24, foot.y + foot_h - 50, foot.w - 48, 36);
        bool any = ed.name.n || ed.company.n;
        for (int i = 0; i < ed.lines.n; i++) any |= ed.lines.v[i].value.n > 0;
        if (ui_button(ui, ID("ce-save"), cut_left(&foot, ui_button_width(ui, IC_NONE, label, BTN_PRIMARY)), IC_NONE, label, BTN_PRIMARY | (any && !ed.birthday_bad && !ed.waits ? 0 : BTN_DISABLED))) end = 1;
        cut_left(&foot, 8);
        if (ui_button(ui, ID("ce-cancel"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Cancel"), BTN_PLAIN)), IC_NONE, tr("Cancel"), BTN_PLAIN)) end = 2;
        if (waits) {
            if (!above) wr = rect(foot.x + 12, foot.y, foot.w - 12 - (ed.c->id ? 44 : 0), 36);
            ui_text(ui, wr, T_SMALL, t->text2, -1, why);
            ui_access(ui, ID("ce-waits"), wr, "status", why, NULL);
        }
        if (ed.c->id && ui_icon_button(ui, ID("ce-delete"), rect(foot.x + foot.w - 36, foot.y, 36, 36), IC_TRASH, tr("Delete"), 0)) end = 3;
        if ((ui_key(ui, KEY_ENTER, MOD_CTRL) || ed.notes_done) && any && !ed.birthday_bad) end = 1;
        if (asleep) end = 0, keep = true;
        if (end == 1 && photo_pending()) end = 0, ed.waits = true, ed.photo_came = false;
        photo_view();
        if (ed.waits && !photo_pending()) { // it is in the stamp, or it could not be read or was not wanted after all: then the editor stays
            ed.waits = false;
            if (ed.photo_came && any && !ed.birthday_bad) follow(), end = 1; // what has come while the photo was looked at (868)
            ui_repaint(ui);
        }
        ui_modal_end(ui);
    }
    if (!keep && !ed.shut) {
        char *now = state_text();
        if (str_eq(now, ed.before)) end = 2;
        else ed.shut = true, ui_repaint(ui);
        free(now);
    } else if (ed.shut && ui_confirm_ex(ui, ID("ce-shut"), &ed.shut, tr("Leave without saving?"), tr("What you changed in this contact will be lost."), tr("Leave"), tr("Keep editing"), true) == 1) end = 2;
    if (end == 1) save();
    else if (end) {
        int id = ed.c->id;
        form_closed(FORM_CONTACT, false);
        clear();
        ed.open = false;
        if (end == 3) contacts_delete(&id, 1);
    }
}

// ── Groups ──────────────────────────────────────────────────────
bool contact_in_group(int contact, int group) {
    const Contact *g = contact_get(group);
    for (int i = 0; g && i < g->members.n; i++) if (g->members.v[i] == contact) return true;
    return false;
}
bool contact_fits_group(int contact, int group) {
    const Contact *c = contact_get(contact), *g = contact_get(group);
    return c && g && c->account == g->account && !contact_readonly(g);
}
void contact_set_group(int contact, int group, bool in) {
    if (contact_in_group(contact, group) == in || !contact_get(group) || contact_readonly(contact_get(group)) || (in && !contact_fits_group(contact, group))) return;
    Contact *g = contact_copy(contact_get(group));
    if (in) vec_push(&g->members, contact);
    else for (int i = 0; i < g->members.n; i++) if (g->members.v[i] == contact) { vec_del(&g->members, i); break; }
    contact_save(g);
    contact_free(g);
}
void contacts_group_menu(UI *ui, Id owner, int contact) {
    if (!ui_menu_is_open(ui, owner)) return;
    MenuItem *m = arena_alloc(&ui->frame, (size_t)(contact_count() + 2) * sizeof *m);
    int n = 0;
    for (int i = 0; i < contact_count(); i++) {
        const Contact *g = contact_at(i);
        if (g->is_group && contact_fits_group(contact, g->id)) m[n++] = (MenuItem){.label = g->name, .id = g->id + 1, .checked = contact_in_group(contact, g->id)};
    }
    if (n) m[n++] = (MenuItem){0};
    m[n++] = (MenuItem){.label = tr("New group"), .icon = IC_PLUS, .id = 1};
    int got = ui_menu(ui, owner, m, n, false);
    if (got == 1) contacts_ask_name_with(contact);
    else if (got) contact_set_group(contact, got - 1, !contact_in_group(contact, got - 1));
}
void contacts_ask_name(int group) {
    if (!group && nowhere()) return;
    const Contact *g = contact_get(group);
    gn.open = true;
    gn.started = false;
    gn.group = group;
    gn.with = 0;
    cal_set_text(&gn.name, g ? g->name : "");
}
void contacts_ask_name_with(int contact) {
    if (contacts_only_read(&contact, 1)) return; // a group lies beside its people
    contacts_ask_name(0);
    gn.with = contact;
}

// ── Deleting, merging ───────────────────────────────────────────
// Everything between act_group_begin and this is taken back by one undo
static void finished(const char *what) {
    act_group_end(what);
    toast_undo();
}
bool contacts_only_read(const int *ids, int n) {
    for (int i = 0; i < n; i++) {
        const Contact *c = contact_get(ids[i]);
        if (!contact_readonly(c)) continue;
        ui_toast(app.ui, arena_printf(&app.ui->frame, tr("%s lets you only read these contacts."), sharer_name(account_get(c->account))), NULL, NULL, NULL);
        return true;
    }
    return false;
}
static void many_gone(Action *a, int n, bool stopped) {
    if (stopped) { if (app.ui) ui_toast(app.ui, tr("Stopped. Nothing was changed."), NULL, NULL, NULL); return; }
    char what[256];
    snprintf(what, sizeof what, tr("Deleted %d contacts"), n);
    act_group_begin();
    act_adopt(a);
    finished(what);
}
void contacts_delete(const int *ids, int n) {
    if (n < 1 || contacts_only_read(ids, n)) return;
    int *copy = arena_alloc(&app.ui->frame, (size_t)n * sizeof *copy); // ids may be the list we are about to change
    memcpy(copy, ids, (size_t)n * sizeof *copy);
    const Contact *c = contact_get(copy[0]);
    if (!c) return;
    char what[256];
    if (n == 1) snprintf(what, sizeof what, tr("Deleted %.160s"), c->name && *c->name ? c->name : tr("Contact"));
    else snprintf(what, sizeof what, tr("Deleted %d contacts"), n);
    int photos = 0;
    for (int i = 0; i < n; i++) { const Contact *x = contact_get(copy[i]); photos += x && x->photo; }
    if (contacts_many(n, photos)) { contacts_gone_long(copy, n, many_gone); long_shown(); return; } // a little at a time
    act_group_begin();
    if (n > 1) contacts_gone(copy, n); else contact_delete(copy[0]);
    finished(what);
}
void contacts_merge(const int *ids, int n) {
    if (n < 2 || contacts_only_read(ids, n)) return;
    const Contact **c = arena_alloc(&app.ui->frame, (size_t)n * sizeof *c);
    int k = 0, *gone = arena_alloc(&app.ui->frame, (size_t)n * sizeof *gone);
    for (int i = 0; i < n; i++) if (contact_get(ids[i])) gone[k] = ids[i], c[k++] = contact_get(ids[i]);
    if (k < 2) return;
    // A photo that is still on its way would go with its contact. Who says it twice has it merged without: it may be one that cannot be read
    static int told;
    bool photo = false;
    int late = 0;
    for (int i = 0; i < k && !photo; i++) if (c[i]->photo || (!i && c[i]->photo_there)) photo = true; else if (c[i]->photo_there) late = c[i]->id;
    if (!photo && late && told != late) {
        told = late;
        ui_toast(app.ui, tr("A photo is still loading. Try again in a moment."), NULL, NULL, NULL);
        return;
    }
    Contact *m = contacts_merged(c, k);
    act_group_begin();
    // Groups of the others take the one that stays, unless they are of another account
    const char *lost = NULL;
    for (int i = 0; i < contact_count(); i++) {
        const Contact *g = contact_at(i);
        if (!g->is_group) continue;
        int gid = g->id;
        bool in = false;
        for (int j = 1; j < k; j++) in |= contact_in_group(gone[j], gid);
        if (in && !contact_fits_group(gone[0], gid)) lost = arena_printf(&app.ui->frame, "%s", g->name ? g->name : "");
        else if (in) contact_set_group(gone[0], gid, true);
    }
    int id = contact_merge(m, gone + 1, k - 1);
    contact_free(m);
    finished(arena_printf(&app.ui->frame, tr("Merged %d contacts into one"), k));
    if (lost) ui_toast(app.ui, arena_printf(&app.ui->frame, tr("Not added to “%s”. A group holds only contacts of its own account."), lost), NULL, NULL, NULL);
    if (app.view == VIEW_CONTACTS) contacts_show(id);
}

// ── Twins ───────────────────────────────────────────────────────
static Contact *twin_copy(const Contact *c) { // what it is known by
    Contact *n = xcalloc(1, sizeof *n);
    n->id = c->id, n->birthday = c->birthday, n->name = xstrdup(c->name), n->company = xstrdup(c->company);
    for (int i = 0; i < c->emails.n; i++) field_add(&n->emails, "", c->emails.v[i].value);
    for (int i = 0; i < c->phones.n; i++) field_add(&n->phones, "", c->phones.v[i].value);
    return n;
}
typedef struct { Contact **c; Twins *sets; int n, found; u64 stamp; Arena a; } TwinJob; // c: copies, as the contacts may change meanwhile
static struct { bool open, looking, known; u64 stamp; Twins *sets; int n; Arena a; Vec(u64) apart; } tw; // sets: what was found last, of the contacts at that stamp. apart: pairs that are not the same person
static void twin_job_free(TwinJob *j) {
    for (int i = 0; i < j->n; i++) contact_free(j->c[i]);
    free(j->c);
    arena_free(&j->a);
    free(j);
}
static void twins_done(void *user) {
    TwinJob *j = user;
    arena_free(&tw.a);
    tw.a = j->a, tw.sets = j->sets, tw.n = j->found, tw.stamp = j->stamp;
    tw.looking = false, tw.known = true;
    j->a = (Arena){0};
    twin_job_free(j);
    if (app.ui) ui_repaint(app.ui);
}
static void *twins_run(void *user) {
    TwinJob *j = user;
    j->sets = arena_alloc(&j->a, (size_t)(j->n / 2 + 1) * sizeof *j->sets);
    j->found = contacts_twins((const Contact *const *)j->c, j->n, j->sets, j->n / 2, &j->a);
    loop_post(twins_done, j);
    return NULL;
}
static void twins_look(void) { // beside the window: with tens of thousands it takes its time
    const u64 stamp = contacts_stamp();
    if (tw.looking || (tw.known && tw.stamp == stamp)) return;
    TwinJob *j = xcalloc(1, sizeof *j);
    j->stamp = stamp;
    j->c = xmalloc((size_t)(contact_count() + 1) * sizeof *j->c);
    for (int i = 0; i < contact_count(); i++) if (!contact_at(i)->is_group && !contact_readonly(contact_at(i))) j->c[j->n++] = twin_copy(contact_at(i));
    pthread_t t;
    tw.looking = true;
    if (pthread_create(&t, NULL, twins_run, j)) twins_run(j); else pthread_detach(t);
}
void contacts_twins_open(void) { tw.open = true; }
static u64 pair_key(const Twins *t) {
    u64 h = 7;
    for (int i = 0; i < t->n; i++) h = hash_bytes(&t->v[i], sizeof(int), h);
    return h;
}
static void twins_view(UI *ui) {
    if (!tw.open) return;
    const Theme *t = ui->t;
    int n = 0, merge = -1;
    twins_look();
    int *show = arena_alloc(&ui->frame, (size_t)(tw.n + 1) * sizeof *show);
    for (int i = 0; i < tw.n; i++) {
        bool apart = false;
        for (int k = 0; k < tw.apart.n; k++) apart |= tw.apart.v[k] == pair_key(&tw.sets[i]);
        if (!apart) show[n++] = i;
    }
    Rect body;
    int stamps = 1;
    for (int i = 0; i < n; i++) stamps = MAX(stamps, MIN(tw.sets[show[i]].n, 3));
    const float bw = ui_button_width(ui, IC_NONE, tr("Merge"), BTN_PLAIN);
    const bool below = MIN(ui->w - 32, 560) - 48 - (float)stamps * 52 - 8 - bw - 50 < 160 * ui->text_scale; // else nobody could read who is merged
    const float line = 20 * MAX(ui->text_scale, 1), row = below ? 88 + 2 * line : MAX(84, 44 + 2 * line);
    if (!ui_modal_begin(ui, ID("twins"), &tw.open, 560, CLAMP(24 + 44 + (n ? (float)n * row : 24) + 24, 116, MIN(ui->h - 48, 640)), &body)) return;
    Rect in = inset(body, 24, 20);
    heading_text(ui, cut_top(&in, 28), tr("Duplicates"));
    cut_top(&in, 12);
    if (!n) {
        Rect nr = cut_top(&in, 24);
        const char *none = !tw.known || tw.stamp != contacts_stamp() ? tr("Looking for duplicates") : tr("No duplicates. Everyone is here only once.");
        ui_text(ui, nr, T_BODY, t->text2, -1, none);
        ui_access(ui, ID("twins-none"), nr, "label", none, NULL);
    }
    Scroll s = ui_scroll_begin(ui, ID("twins-list"), in, (float)n * row);
    for (int i = 0; i < n; i++) {
        const Twins *p = &tw.sets[show[i]];
        float y = in.y - *s.offset + (float)i * row;
        if (y > in.y + in.h || y + row < in.y) continue; // there may be thousands
        if (i) dl_rect(ui->d, rect(in.x, y, in.w, 1), t->line, 0);
        float x = in.x;
        for (int k = 0; k < p->n && k < 3; k++) {
            const Contact *c = contact_get(p->v[k]);
            if (!c) continue;
            Addr a = {c->name, c->emails.n ? c->emails.v[0].value : c->name};
            contact_stamp(rect(x, y + 14, 45, 54), &a, c);
            x += 52;
        }
        x += 8;
        const Contact *a = contact_get(p->v[0]), *b = p->n > 1 ? contact_get(p->v[1]) : NULL;
        const char *name = a && a->name ? a->name : "", *other = b && b->emails.n ? b->emails.v[0].value : b && b->phones.n ? b->phones.v[0].value : "";
        const float tw_ = in.x + in.w - x - (below ? 0 : bw + 8) - 42;
        ui_text(ui, rect(x, y + 22, tw_, line), T_BODY_MED, t->text, -1, name);
        const char *also = NULL; // every other name: one has to see who becomes one
        for (int k = 1; k < p->n; k++) {
            const Contact *c = contact_get(p->v[k]);
            bool said = !c || !c->name || !*c->name;
            for (int j = 0; j < k && !said; j++) { const Contact *o = contact_get(p->v[j]); said = o && str_eq(o->name, c->name); }
            if (!said) also = also ? arena_printf(&ui->frame, "%s, %s", also, c->name) : c->name;
        }
        if (also) also = arena_printf(&ui->frame, tr("also as %s"), also);
        else if (p->n > 2) also = arena_printf(&ui->frame, tr("%d entries"), p->n);
        else also = arena_printf(&ui->frame, tr("also as %s"), other);
        ui_text(ui, rect(x, y + 22 + line, tw_, line - 2), T_SMALL, t->text2, -1, also);
        ui_access(ui, ID("twin-name%d", i), rect(x, y + 22, tw_, 2 * line - 2), "label", name, also);
        if (ui_button(ui, ID("twin-merge%d", i), below ? rect(x, y + 36 + 2 * line, bw, 34) : rect(in.x + in.w - bw - 40, y + 25, bw, 34), IC_NONE, tr("Merge"), BTN_PLAIN)) merge = show[i];
        if (ui_icon_button(ui, ID("twin-apart%d", i), rect(in.x + in.w - 34, y + 26, 32, 32), IC_CLOSE, tr("These are different people"), 0)) vec_push(&tw.apart, pair_key(p));
    }
    ui_scroll_end(ui, &s);
    ui_modal_end(ui);
    if (merge >= 0) contacts_merge(tw.sets[merge].v, tw.sets[merge].n);
}
void contacts_dialogs(void) {
    UI *ui = app.ui;
    twins_view(ui);
    if (!gn.open) return;
    Rect body;
    bool done = false, close = false;
    if (ui_modal_begin(ui, ID("group-name"), &gn.open, 380, 168, &body)) {
        if (ui_key(ui, KEY_ESC, 0)) close = true;
        Rect in = inset(body, 24, 20);
        heading_text(ui, cut_top(&in, 28), tr(gn.group ? "Rename the group" : "New group"));
        cut_top(&in, 10);
        Id id = ID("group-name-text");
        if (!gn.started) ui_focus(ui, id), gn.started = true;
        Rect r = cut_top(&in, 36);
        if (ui_field(ui, id, r, &gn.name, (FieldOpt){.placeholder = tr("Family, football, book club"), .select_all_on_focus = true}) & FIELD_ENTER) done = true;
        ui_access(ui, id, r, "text", tr("Name of the group"), gn.name.p);
        cut_top(&in, 16);
        Rect f = cut_top(&in, 36);
        const char *label = tr(gn.group ? "Rename" : "Create");
        if (ui_button(ui, ID("group-ok"), cut_left(&f, ui_button_width(ui, IC_NONE, label, BTN_PRIMARY)), IC_NONE, label, BTN_PRIMARY | (gn.name.n ? 0 : BTN_DISABLED))) done = true;
        cut_left(&f, 8);
        if (ui_button(ui, ID("group-no"), cut_left(&f, ui_button_width(ui, IC_NONE, tr("Cancel"), BTN_PLAIN)), IC_NONE, tr("Cancel"), BTN_PLAIN)) close = true;
        ui_modal_end(ui);
    }
    if (done && gn.name.n) {
        Contact *g = contact_copy(contact_get(gn.group));
        g->is_group = true;
        const Contact *first = contact_get(gn.with);
        if (!g->id) g->account = first ? first->account : contacts_account();
        free(g->name);
        g->name = xstrdup(gn.name.p);
        if (gn.with) vec_push(&g->members, gn.with);
        contact_save(g);
        contact_free(g);
        close = true;
    }
    if (close) gn.open = false;
}
