// vCard 2.1, 3.0 (RFC 2426) and 4.0 (RFC 6350), both ways, with what Apple,
// Google and Outlook make of them.
#include "base/json.h"
#include "pim/ics_line.h"
#include "pim/mime_code.h"
#include <time.h>

enum { MAX_CARDS = VCARD_MOST, MAX_FIELDS = 200, PHOTO_SIDE = 640, MAX_EXTRAS = 200, MAX_WORDS = 4000 };

// ── Reading ─────────────────────────────────────────────────────
typedef struct { char *group; int list, at; } InGroup;       // list: 0 emails, 1 phones, 2 addresses, 3 links
typedef struct { char *group, *label; } GroupLabel;
typedef struct { char *uid; Vec(char *) members, categories; } Uids; // of each card read, to join groups at the end
typedef struct { char *group, *title, *value; } Extra;       // what has no field here
typedef struct { char *at, *service, *user; } Named_;
typedef struct Whole Whole;
typedef struct {
    Contact *c;
    Whole *whole;             // of a card that says more than there are fields for: all of it
    char *family_first, *formatted, *role, *uid;
    int pref_email;           // of the one that stands first: 1 to 100, the smallest is the one he likes best; 0: none
    bool logo;                // the photo is only that
    int omit_year;
    Vec(InGroup) grouped;
    Vec(GroupLabel) labels;
    Vec(char *) members, categories;
    Vec(Extra) extras;
    Vec(Named_) users;        // of a card without more: what he is called where a link of his leads
    char *label;              // of 2.1: the address as it is printed
} Card;
static _Thread_local const char *file_charset; // of the file being read, for lines that do not name one
static _Thread_local VcardSet taken;
VcardSet *vcard_set(void) { return &taken; }

static void take(char **to, char *s) { // keeps the first that says something
    size_t n = strlen(s), a = 0;
    while (n && (u8)s[n - 1] <= 32) s[--n] = 0;
    while ((u8)s[a] && (u8)s[a] <= 32) a++;
    if (a) memmove(s, s + a, n - a + 1);
    if (*to || !*s) free(s);
    else *to = s;
}
static bool quoted(const CardLine *l) { const char *enc = ics_line_param(l, "ENCODING"); return enc && (str_ieq(enc, "QUOTED-PRINTABLE") || str_ieq(enc, "Q")); }
static void raw_value(const CardLine *l, Buf *raw) {
    if (quoted(l)) mime_qp_loose(l->value, strlen(l->value), raw);
    else buf_str(raw, l->value);
    if (!raw->p) buf_add(raw, "", 0);
}
// The value as UTF-8, without its transfer encoding, still with its backslashes
static char *value_of(const CardLine *l) {
    const char *cs = ics_line_param(l, "CHARSET");
    Buf raw = {0}, b = {0};
    raw_value(l, &raw);
    charset_to_utf8(cs ? cs : str_eq(charset_likely(raw.p, raw.n), "utf-8") ? "utf-8" : file_charset ? file_charset : "us-ascii", raw.p, raw.n, &b);
    size_t k = 0;
    for (size_t i = 0; i < b.n; i++) if (b.p[i] && b.p[i] != '\r') b.p[k++] = b.p[i];
    b.p[k] = 0;
    buf_free(&raw);
    return b.p;
}
static char *text_of(const CardLine *l) { char *v = value_of(l), *t = ics_line_text(v); free(v); return t; }

static const struct { const char *type, *label; } kinds[] = { // the more telling ones first
    {"CELL", "mobile"}, {"MOBILE", "mobile"}, {"IPHONE", "mobile"}, {"FAX", "fax"}, {"HOMEFAX", "homefax"}, {"WORKFAX", "workfax"}, {"PAGER", "pager"},
    {"HOME", "home"}, {"DOM", "home"}, {"WORK", "work"}, {"SCHOOL", "school"}, {"MAIN", "main"}, {"OTHER", "other"}};
static char *label_of(const CardLine *l) {
    if (ics_line_has_type(l, "FAX") && !ics_line_has_type(l, "CELL")) { // of the fax it matters whose it is
        if (ics_line_has_type(l, "WORK")) return xstrdup("workfax");
        if (ics_line_has_type(l, "HOME")) return xstrdup("homefax");
    }
    for (int i = 0; i < COUNT(kinds); i++) if (ics_line_has_type(l, kinds[i].type)) return xstrdup(kinds[i].label);
    // A type of somebody's own: TYPE=boat
    static const char *const technical[] = {"PREF", "INTERNET", "VOICE", "X400", "INTL", "POSTAL", "PARCEL", "MSG", "TEXT", "TEXTPHONE", "VIDEO", "BBS", "MODEM", "CAR", "ISDN", "PCS", "UNKNOWN"};
    for (int i = 0; i < l->params.n; i++) {
        if (!str_eq(l->params.v[i].name, "TYPE")) continue;
        for (const char *s = l->params.v[i].value; *s;) {
            size_t n = strcspn(s, ",");
            char t[64];
            snprintf(t, sizeof t, "%.*s", (int)MIN(n, 63), s);
            bool known = !*t;
            for (int k = 0; k < COUNT(technical); k++) known |= str_ieq(t, technical[k]);
            if (!known) return xstrdup(str_istarts(t, "X-") ? t + 2 : t);
            s += n + (s[n] == ',');
        }
    }
    return xstrdup("");
}
static char *chat_of(const CardLine *l) { // X-SKYPE: "Skype". NULL: no such line
    static const char *const chats[] = {"X-JABBER", "X-SKYPE", "X-SKYPE-USERNAME", "X-ICQ", "X-AIM", "X-MSN", "X-TWITTER", "X-GTALK", "X-GOOGLE-TALK", "X-YAHOO", "X-QQ", "X-SIP", "X-MATRIX", "X-MASTODON", "X-TELEGRAM", "X-SIGNAL",
        "X-WHATSAPP", "X-FACEBOOK", "X-INSTAGRAM", "X-LINKEDIN"};
    int i = 0;
    while (i < COUNT(chats) && !str_eq(chats[i], l->name)) i++;
    if (i == COUNT(chats)) return NULL;
    char *label = xstrndup(l->name + 2, strcspn(l->name + 2, "-"));
    for (char *s = label + 1; *s; s++) *s = (char)(*s + 32);
    return label;
}
static char *plain_label(char *s) { // _$!<Mobile>!$_ is how Apple writes its own words
    size_t n = strlen(s);
    if (str_starts(s, "_$!<") && str_ends(s, ">!$_") && n >= 8) { memmove(s, s + 4, n - 8); s[n - 8] = 0; }
    static const char *const ours[] = {"home", "work", "mobile", "other", "main", "fax", "school", "pager", "workfax", "homefax"};
    for (int i = 0; i < COUNT(ours); i++) if (str_ieq(s, ours[i])) snprintf(s, strlen(s) + 1, "%s", ours[i]);
    if (str_ieq(s, "HomePage")) snprintf(s, strlen(s) + 1, "home");
    return s;
}
static void add_field(Card *c, const CardLine *l, int list, char *label, char *value) {
    Contact *k = c->c;
    void *lists[] = {&k->emails, &k->phones, &k->addresses, &k->links};
    typeof(k->emails) *to = lists[list]; // all four are the same kind of array
    size_t n = strlen(value);
    while (n && (u8)value[n - 1] <= 32) value[--n] = 0;
    bool twice = !n || to->n >= MAX_FIELDS;
    for (int i = 0; i < to->n; i++) twice |= str_eq(to->v[i].value, value) && !l->group && str_eq(to->v[i].label, label); // a number may be at work and a fax
    if (twice) { free(label); free(value); return; }
    const char *said = ics_line_param(l, "PREF");
    const int pref = ics_line_has_type(l, "PREF") ? 1 : said ? CLAMP(atoi(said), 1, 100) : 0; // the second one of 4.0 says PREF=2 (965)
    bool first = list == 0 && pref && (!c->pref_email || pref < c->pref_email);
    vec_push(to, ((Field){label, value}));
    int at = to->n - 1;
    if (first && at) { // the preferred address comes first
        Field f = to->v[at];
        memmove(to->v + 1, to->v, (size_t)at * sizeof f);
        to->v[0] = f;
        for (int i = 0; i < c->grouped.n; i++) if (c->grouped.v[i].list == list) c->grouped.v[i].at++;
        at = 0;
    }
    if (first) c->pref_email = pref;
    if (l->group) vec_push(&c->grouped, ((InGroup){xstrdup(l->group), list, at}));
}
static char *address_text(const char *v) { // box; more; street; town; region; code; country
    char *p[7] = {0};
    for (int i = 0; i < 7; i++) {
        p[i] = ics_line_piece(&v, ';');
        for (char *s = p[i]; s && *s; s++) if (*s == '\n' && i != 2 && i != 1) *s = ' ';
    }
    Buf b = {0};
    buf_add(&b, "", 0);
    const int order[] = {2, 1, 0};
    for (int i = 0; i < 3; i++) { const char *s = p[order[i]]; if (s && *s) { if (b.n) buf_ch(&b, '\n'); buf_str(&b, s); } }
    const char *town = p[3] ? p[3] : "", *region = p[4] ? p[4] : "", *code = p[5] ? p[5] : "", *country = p[6] ? p[6] : "";
    if (*town || *region || *code) {
        if (b.n) buf_ch(&b, '\n');
        buf_str(&b, town);
        if (*region) buf_fmt(&b, "%s%s", *town ? ", " : "", region);
        if (*code) buf_fmt(&b, "%s%s", *town || *region ? " " : "", code);
    }
    if (*country) { if (b.n) buf_ch(&b, '\n'); buf_str(&b, country); }
    for (int i = 0; i < 7; i++) free(p[i]);
    return b.p;
}
static char *name_text(const char *v) { // family; given; more; before; after
    char *p[5] = {0};
    for (int i = 0; i < 5; i++) p[i] = ics_line_piece(&v, ';');
    Buf b = {0};
    buf_add(&b, "", 0);
    const int order[] = {3, 1, 2, 0, 4};
    for (int i = 0; i < 5; i++) { const char *s = p[order[i]]; if (s && *s) { if (b.n) buf_ch(&b, ' '); buf_str(&b, s); } }
    for (int i = 0; i < 5; i++) free(p[i]);
    return b.p;
}
static int birthday_of(const char *s, int omit) { // 19960415, 1996-04-15T…, --0415, --04-15
    int y = 0, m = 0, d = 0;
    while (*s == ' ') s++;
    if (str_starts(s, "--")) { if (sscanf(s, "--%2d-%2d", &m, &d) != 2 && sscanf(s, "--%2d%2d", &m, &d) != 2) return 0; }
    else if (sscanf(s, "%4d-%2d-%2d", &y, &m, &d) != 3 && sscanf(s, "%4d%2d%2d", &y, &m, &d) != 3) return 0;
    if (m < 1 || m > 12 || d < 1 || d > 31 || y < 0) return 0;
    return (y == omit || y < 1700 ? 0 : y * 10000) + m * 100 + d;
}
// Of all cards together: a picture of a few bytes can say that it is huge, and a file can hold many of them.
// Real photos, thousands of them, stay far below what their size allows
typedef struct { double spent; size_t bytes; } PhotoTime;
static double cpu_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
// One frame, no larger than a stamp needs it: its short side covers 320 x 384
static Image *photo_small(Image *im) {
    if (!im) return NULL;
    double k = MIN(MAX(320. / im->w, 384. / im->h), 1024. / MAX(im->w, im->h));
    im->frames = 1;
    if (k >= 1) return im;
    Image *small = image_scale(im, MAX(1, (int)(im->w * k + .5)), MAX(1, (int)(im->h * k + .5)));
    image_free(im);
    return small;
}
static void extra(Card *d, const CardLine *l, const char *title, char *value) { // takes value
    size_t n = strlen(value);
    while (n && (u8)value[n - 1] <= 32) value[--n] = 0;
    if (d->whole || !n || n > MAX_WORDS || d->extras.n >= MAX_EXTRAS) { free(value); return; }
    for (int i = 0; i < d->extras.n; i++) if (str_eq(d->extras.v[i].value, value) && str_eq(d->extras.v[i].title, title)) { free(value); return; }
    vec_push(&d->extras, ((Extra){l->group ? xstrdup(l->group) : NULL, xstrdup(title), value}));
}
static char *title_of(const char *name) { // X-PHONETIC-FIRST-NAME: "Phonetic first name"
    char *t = xstrdup(str_starts(name, "X-") ? name + 2 : name);
    for (char *c = t; *c; c++) *c = *c == '-' || *c == '_' ? ' ' : c > t && *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
    return t;
}
static char *pieces_text(const CardLine *l) { // "41.7;44.8", "F;": what is said, with commas
    char *v = value_of(l), *part;
    const char *s = v;
    Buf b = {0};
    buf_add(&b, "", 0);
    while ((part = ics_line_piece(&s, ';'))) { if (*part) { if (b.n) buf_str(&b, ", "); buf_str(&b, part); } free(part); }
    free(v);
    return b.p;
}
static bool in_list(const char *n, const char *const *list, int k) { for (int i = 0; i < k; i++) if (list[i][strlen(list[i]) - 1] == '*' ? !strncmp(n, list[i], strlen(list[i]) - 1) : str_eq(n, list[i])) return true; return false; }
// What nobody here has a field for: it goes to the notes under its name. What only programs write to each other does not
static void other_line(Card *d, const CardLine *l) {
    static const char *const technical[] = {"VERSION", "PRODID", "REV", "BEGIN", "END", "PROFILE", "SOURCE", "NAME", "MAILER", "CLASS", "CLIENTPIDMAP", "XML", "SORT-STRING", "AGENT", "CREATED", "LANGUAGE", "X-AB*", "X-APPLE*", "X-ADDRESSBOOKSERVER*", "X-IMAGE*",
        "X-SHARED*", "X-MS-OL*", "X-MS-CARDPICTURE", "X-MS-TEXT", "X-EVOLUTION*", "X-MOZILLA*", "X-KADDRESSBOOK*", "X-WAB*", "X-ACCOUNT*", "X-FAVORITE", "X-STARRED", "X-CLASS", "X-REDUCTION", "X-NO", "X-GROUP*", "X-FILE-AS", "X-PHOTO*", "X-UID", "X-LUID", "JSPROP"};
    if (!*l->name || (in_list(l->name, technical, COUNT(technical)) && !str_eq(l->name, "X-ABDATE") && !str_eq(l->name, "X-ABRELATEDNAMES"))) return;
    const char *enc = ics_line_param(l, "ENCODING");
    if ((enc && (str_ieq(enc, "b") || str_ieq(enc, "BASE64"))) || str_istarts(l->value, "data:")) { // a key, a sound: no words. That there was one is said
        char *title = title_of(l->name);
        extra(d, l, title, xstrdup("left out"));
        free(title);
        return;
    }
    if (str_eq(l->name, "X-ANDROID-CUSTOM")) { // vnd.android.cursor.item/contact_event;2015-06-07;1;;;
        const char *kind = strchr(l->value, '/'), *semi = strchr(l->value, ';');
        char *v = value_of(l), *t = NULL;
        const char *s = semi ? strchr(v, ';') : NULL;
        if (kind && semi && kind < semi && s) { s++; t = ics_line_piece(&s, ';'); }
        char *title = kind && semi && kind < semi ? xstrndup(kind + 1, (size_t)(semi - kind - 1)) : NULL;
        if (title && t) { char *nice = title_of(title); if (*nice >= 'a' && *nice <= 'z') *nice = (char)(*nice - 32); extra(d, l, nice, t); free(nice); } else free(t);
        free(title); free(v);
        return;
    }
    char *title = str_eq(l->name, "X-ABDATE") ? xstrdup("Date") : str_eq(l->name, "X-ABRELATEDNAMES") ? xstrdup("Related") : title_of(l->name), *type = str_eq(l->name, "RELATED") ? label_of(l) : NULL;
    if (type && *type) { if (*type >= 'a' && *type <= 'z') *type = (char)(*type - 32); free(title); title = xstrdup(type); }
    extra(d, l, title, pieces_text(l));
    free(title); free(type);
}

// ── The whole card ──────────────────────────────────────────────
// A server keeps more of somebody than is shown here (JSContact, RFC 9553). What vCard has a line for is written as that line (RFC 9555), with the name of its entry, PROP-ID. Such lines are read
// again as soon as they are written, and where that gives something else than what stood there, the rest follows to the letter: JSPROP;JSPTR="the way to it":JSON. So nothing has to be listed here to
// come back; what is listed is what other programs can read. A card with PROP-ID or JSPROP in it is read so, whoever wrote it; any other as above
enum { WHOLE_LINES = 10000, WHOLE_JSON = 4 << 20, WHOLE_DEEP = 16, WHOLE_NEST = 64 }; // of one card: lines; bytes of JSPROP; steps of a way; how deep what stands there may be. json_parse goes to 256, and the card comes back within an answer
typedef struct { const char *name, *top, *kind, *prop, *type; } Way;
static const Way ways[] = { // of one list those with a kind first
    {"EMAIL", "emails", NULL, "address", "EmailAddress"}, {"TEL", "phones", NULL, "number", "Phone"}, {"ADR", "addresses", NULL, NULL, "Address"}, {"ORG", "organizations", NULL, NULL, "Organization"},
    {"CONTACT-URI", "links", "contact", "uri", "Link"}, {"URL", "links", NULL, "uri", "Link"}, {"SOCIALPROFILE", "onlineServices", NULL, "uri", "OnlineService"}, {"NICKNAME", "nicknames", NULL, "name", "Nickname"},
    {"ROLE", "titles", "role", "name", "Title"}, {"TITLE", "titles", NULL, "name", "Title"}, {"NOTE", "notes", NULL, "note", "Note"},
    {"BDAY", "anniversaries", "birth", NULL, "Anniversary"}, {"DEATHDATE", "anniversaries", "death", NULL, "Anniversary"}, {"ANNIVERSARY", "anniversaries", "wedding", NULL, "Anniversary"},
    {"EXPERTISE", "personalInfo", "expertise", "value", "PersonalInfo"}, {"HOBBY", "personalInfo", "hobby", "value", "PersonalInfo"}, {"INTEREST", "personalInfo", "interest", "value", "PersonalInfo"},
    {"ORG-DIRECTORY", "directories", "directory", "uri", "Directory"}, {"SOURCE", "directories", "entry", "uri", "Directory"}, {"KEY", "cryptoKeys", NULL, "uri", "CryptoKey"},
    {"CALURI", "calendars", "calendar", "uri", "Calendar"}, {"FBURL", "calendars", "freeBusy", "uri", "Calendar"}, {"CALADRURI", "schedulingAddresses", NULL, "uri", "SchedulingAddress"},
    {"LANG", "preferredLanguages", NULL, "language", "LanguagePref"}, {"PRONOUNS", "speakToAs/pronouns", NULL, "pronouns", "Pronouns"},
    {"PHOTO", "media", "photo", "uri", "Media"}, {"LOGO", "media", "logo", "uri", "Media"}, {"SOUND", "media", "sound", "uri", "Media"}};
static const Way *way_of(const char *name) { for (int i = 0; i < COUNT(ways); i++) if (str_eq(ways[i].name, name)) return &ways[i]; return NULL; }
static const struct { const char *type, *in, *flag; } flags[] = {{"HOME", "contexts", "private"}, {"WORK", "contexts", "work"}, {"BILLING", "contexts", "billing"}, {"DELIVERY", "contexts", "delivery"},
    {"CELL", "features", "mobile"}, {"VOICE", "features", "voice"}, {"TEXT", "features", "text"}, {"FAX", "features", "fax"}, {"PAGER", "features", "pager"}, {"VIDEO", "features", "video"}, {"TEXTPHONE", "features", "textphone"}, {"MAIN-NUMBER", "features", "main-number"}};
static bool flag_fits(int i, const Way *w) { return *flags[i].in == 'c' || str_eq(w->top, "phones"); }
static const char *const levels[][2] = {{"low", "beginner"}, {"medium", "average"}, {"high", "expert"}}; // of what somebody knows: each has its own words
static const char *const name_parts[] = {"surname", "given", "given2", "title", "credential"}, *const address_parts[] = {"postOfficeBox", "apartment", "name", "locality", "region", "postcode", "country"};
static const struct { const char *param, *prop; } beside[] = {{"MEDIATYPE", "mediaType"}, {"SERVICE-TYPE", "service"}, {"USERNAME", "user"}}, address_beside[] = {{"LABEL", "full"}, {"CC", "countryCode"}, {"GEO", "coordinates"}, {"TZ", "timeZone"}};
static const struct { const char *name, *prop; } single[] = {{"KIND", "kind"}, {"X-ADDRESSBOOKSERVER-KIND", "kind"}, {"LANGUAGE", "language"}, {"PRODID", "prodId"}, {"UID", "uid"}};
// Of the server it lies on, or said otherwise here
static bool theirs(const char *key) { static const char *const list[] = {"@type", "version", "uid", "id", "blobId", "addressBookIds", "myRights", "updated", "members"}; return in_list(key, list, COUNT(list)); }

struct Whole { Arena a; Json *card; Vec(InGroup) labels; Vec(Json *) named; Vec(Json *) rest; int lines; size_t json; }; // named: beside labels, where list is 1: this is a label, and 0: this entry has one
static Json *put_in(Arena *a, Json *o, const char *key, Json v) { // in the place of the one of this name, or as the last one. key NULL: in a list
    Json **at = &o->child;
    while (*at && !(key && str_eq((*at)->key, key))) at = &(*at)->next;
    Json *x = *at;
    if (!x) x = *at = arena_alloc(a, sizeof *x), o->len++, v.next = NULL; else v.next = x->next;
    *x = v;
    x->key = key ? arena_strndup(a, key, strlen(key)) : NULL;
    return x;
}
static void text_in(Arena *a, Json *o, const char *key, const char *s) { if (s) put_in(a, o, key, (Json){.type = J_STR, .str = arena_strndup(a, s, strlen(s)), .len = (int)strlen(s)}); }
static void number_in(Arena *a, Json *o, const char *key, int n) { put_in(a, o, key, (Json){.type = J_NUM, .num = n}); }
static Json *object_in(Arena *a, Json *o, const char *key, JType type) { Json *x = json_get(o, key); return x ? x : put_in(a, o, key, (Json){.type = type}); }
static Whole *whole_new(void) { Whole *d = xcalloc(1, sizeof *d); d->card = arena_alloc(&d->a, sizeof *d->card), d->card->type = J_OBJ; text_in(&d->a, d->card, "@type", "Card"); text_in(&d->a, d->card, "version", "1.0"); return d; }
static void whole_free(Whole *d) {
    if (!d) return;
    for (int i = 0; i < d->labels.n; i++) free(d->labels.v[i].group);
    vec_free(&d->labels), vec_free(&d->named), vec_free(&d->rest);
    arena_free(&d->a);
    free(d);
}
static const char *next_of(const char *at, const LineReader *r, const char *what) { // the first one from here on; the end: there is none
    if (at && at >= r->p) return at;
    at = r->p < r->end ? memmem(r->p, (size_t)(r->end - r->p), what, strlen(what)) : NULL;
    return at ? at : r->end;
}
static void way_set(Whole *d, const char *way, const Json *v) { // what the way leads through is made where it is not there
    Json *o = d->card;
    way += *way == '/';
    for (int deep = 0; deep < WHOLE_DEEP; deep++) {
        size_t n = strcspn(way, "/"), k = 0;
        char *key = arena_strndup(&d->a, way, n);
        for (size_t i = 0; i < n; i++) key[k++] = way[i] == '~' && i + 1 < n && (way[i + 1] == '0' || way[i + 1] == '1') ? "~/"[way[++i] - '0'] : way[i];
        key[k] = 0;
        if (!deep && (!*key || theirs(arena_strndup(&d->a, key, strcspn(key, "/"))))) return; // a name "addressBookIds/b1" is a way too, for a server
        if (way[n]) { o = object_in(&d->a, o, key, J_OBJ), way += n + 1; if (o->type != J_OBJ) return; continue; }
        if (v->type != J_NULL) {
            const Json *is = deep ? NULL : json_get(o, key);
            if (!is || is->type == v->type) put_in(&d->a, o, key, *v); // no "emails":5 in the place of all of them
            return;
        }
        for (Json **x = &o->child; *x; x = &(*x)->next) if (str_eq((*x)->key, key)) { *x = (*x)->next, o->len--; return; }
        return;
    }
}
static Json *entry_new(Whole *d, const Way *w, const char *id) { // under its own name, or where another one has that, or it has none, under a number
    Json *map = str_eq(w->name, "PRONOUNS") ? object_in(&d->a, object_in(&d->a, d->card, "speakToAs", J_OBJ), "pronouns", J_OBJ) : object_in(&d->a, d->card, w->top, J_OBJ);
    char key[16];
    for (int i = map->len; !id || !*id || json_get(map, id); id = key) snprintf(key, sizeof key, "%d", ++i);
    Json *e = put_in(&d->a, map, id, (Json){.type = J_OBJ});
    text_in(&d->a, e, "@type", w->type);
    if (w->kind) text_in(&d->a, e, "kind", w->kind);
    return e;
}
static bool time_read(const char *s, char out[24]) { // 20221001T120000Z
    int v[6];
    char z = 0;
    if (sscanf(s, "%4d%2d%2dT%2d%2d%2d%c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &z) != 7 || z != 'Z') return false;
    for (int i = 0; i < 6; i++) if (v[i] < 0) return false;
    snprintf(out, 24, "%04d-%02d-%02dT%02d:%02d:%02dZ", v[0], v[1], v[2], v[3], v[4], v[5]);
    return true;
}
static void time_bare(const char *s, Buf *out) { for (; *s; s++) if (*s != '-' && *s != ':') buf_ch(out, *s); }
static void whole_other(Whole *d, const CardLine *l, const char *text) { // "vCardProps": what nobody has another place for
    Arena *a = &d->a;
    Json *v = put_in(a, object_in(a, d->card, "vCardProps", J_ARR), NULL, (Json){.type = J_ARR}), *params;
    const char *type = "unknown";
    char *low = arena_strndup(a, l->name, strlen(l->name));
    #define LOW(s) for (char *c_ = s; *c_; c_++) if (*c_ >= 'A' && *c_ <= 'Z') *c_ = (char)(*c_ + 32)
    LOW(low);
    text_in(a, v, NULL, low);
    params = put_in(a, v, NULL, (Json){.type = J_OBJ});
    for (int i = 0; i < l->params.n; i++) {
        low = arena_strndup(a, l->params.v[i].name, strlen(l->params.v[i].name));
        LOW(low);
        if (str_eq(low, "value")) type = l->params.v[i].value; else text_in(a, params, low, l->params.v[i].value);
    }
    if (l->group) text_in(a, params, "group", l->group);
    low = arena_strndup(a, type, strlen(type));
    LOW(low);
    text_in(a, v, NULL, low), text_in(a, v, NULL, text);
}
static void parts_read(Whole *d, Json *to, const char *v, const char *const *names, int n) {
    Json *list = NULL;
    char *part;
    for (int i = 0; i < n && (part = ics_line_piece(&v, ';')); i++) {
        if (*part) {
            if (!list) list = object_in(&d->a, to, "components", J_ARR);
            Json *x = put_in(&d->a, list, NULL, (Json){.type = J_OBJ});
            text_in(&d->a, x, "kind", names[i]), text_in(&d->a, x, "value", part);
        }
        free(part);
    }
}
static bool entry_line(Whole *d, const Way *w, const CardLine *l, const char *v, const char *t) { // false: it says something else than such a line does
    Arena *a = &d->a;
    const char *id = ics_line_param(l, "PROP-ID"), *pref = ics_line_param(l, "PREF"), *enc = ics_line_param(l, "ENCODING"), *level = ics_line_param(l, "LEVEL"), *index = ics_line_param(l, "INDEX");
    char time[24];
    int day = 0;
    if (!t[strspn(t, w->prop ? "" : " ;")] && !ics_line_param(l, "LABEL")) return true; // an empty one
    if (enc && (str_ieq(enc, "b") || str_ieq(enc, "BASE64"))) return false;
    Buf bare = {0};
    time_bare(t, &bare);
    const bool date = *w->top == 'a' && w->kind, timed = date && time_read(bare.p ? bare.p : "", time);
    buf_free(&bare);
    if (date && !timed) { const char *omit = ics_line_param(l, "X-APPLE-OMIT-YEAR"); day = birthday_of(t, omit ? atoi(omit) : -1); if (!day) return false; }
    Json *e = entry_new(d, w, id);
    if (str_eq(w->top, "addresses")) {
        parts_read(d, e, v, address_parts, COUNT(address_parts));
        const Json *parts = json_get(e, "components"), *one = parts && parts->len == 1 ? parts->child : NULL;
        if (one && str_eq(json_str(one, "kind"), "name") && !ics_line_param(l, "LABEL")) { const char *full = json_str(one, "value"); e->child = NULL, e->len = 0; text_in(a, e, "@type", w->type), text_in(a, e, "full", full); } // the lines as they are: nobody has said which is the town
        for (int i = 0; i < COUNT(address_beside); i++) text_in(a, e, address_beside[i].prop, ics_line_param(l, address_beside[i].param));
    } else if (str_eq(w->top, "organizations")) {
        char *part;
        for (int i = 0; (part = ics_line_piece(&v, ';')); i++, free(part)) if (i) text_in(a, put_in(a, object_in(a, e, "units", J_ARR), NULL, (Json){.type = J_OBJ}), "name", part); else if (*part) text_in(a, e, "name", part);
    } else if (date) {
        Json *on = object_in(a, e, "date", J_OBJ);
        text_in(a, on, "@type", timed ? "Timestamp" : "PartialDate");
        if (timed) text_in(a, on, "utc", time);
        if (day >= 10000) number_in(a, on, "year", day / 10000);
        if (day) number_in(a, on, "month", day / 100 % 100), number_in(a, on, "day", day % 100);
    } else if (!str_eq(w->top, "onlineServices") || !str_ieq(ics_line_param(l, "VALUE"), "text")) text_in(a, e, w->prop, t);
    else if (!ics_line_param(l, "USERNAME")) text_in(a, e, "user", t);
    bool said = false;
    for (int i = 0; i < COUNT(flags); i++) if (flag_fits(i, w) && ics_line_has_type(l, flags[i].type)) put_in(a, object_in(a, e, flags[i].in, J_OBJ), flags[i].flag, (Json){.type = J_BOOL, .b = true}), said |= !str_eq(flags[i].flag, "voice");
    if (!said && (str_eq(w->top, "emails") || str_eq(w->top, "phones") || str_eq(w->top, "addresses") || str_eq(w->name, "URL"))) { char *own = label_of(l); if (*own) text_in(a, e, "label", own); free(own); } // TYPE=boat
    for (int i = 0; i < COUNT(beside); i++) text_in(a, e, beside[i].prop, ics_line_param(l, beside[i].param));
    if (pref || ics_line_has_type(l, "PREF")) number_in(a, e, "pref", pref ? CLAMP(atoi(pref), 1, 100) : 1);
    if (index) number_in(a, e, "listAs", CLAMP(atoi(index), 1, 1 << 20));
    for (int i = 0; i < COUNT(levels) && level && str_eq(w->top, "personalInfo"); i++) if (str_ieq(level, levels[i][*w->kind == 'e'])) text_in(a, e, "level", levels[i][0]);
    if (l->group) vec_push(&d->labels, ((InGroup){.group = xstrdup(l->group)})), vec_push(&d->named, e);
    return true;
}
static bool too_deep(const Json *j, int left) { if (!left) return true; for (const Json *x = j->child; x; x = x->next) if (too_deep(x, left - 1)) return true; return false; }
static void whole_line(Whole *d, const CardLine *l) {
    static const char *const nothing[] = {"BEGIN", "END", "VERSION", "REV", "MEMBER", "X-ADDRESSBOOKSERVER-MEMBER"}; // who is in a group is found out elsewhere
    const char *n = l->name;
    Arena *a = &d->a;
    if (str_eq(n, "REV")) { char *at = text_of(l), when[24]; Buf bare = {0}; time_bare(at, &bare); if (time_read(bare.p ? bare.p : "", when)) text_in(a, d->card, "updated", when); buf_free(&bare); free(at); return; }
    if (!*n || in_list(n, nothing, COUNT(nothing)) || ++d->lines > WHOLE_LINES) return;
    if ((str_eq(n, "PHOTO") || str_eq(n, "LOGO")) && !ics_line_param(l, "PROP-ID")) return; // the one that is shown
    if ((str_eq(n, "N") || str_eq(n, "FN")) && str_ieq(ics_line_param(l, "DERIVED"), "true")) return;
    char *v = value_of(l), *t = ics_line_text(v), time[24];
    char *chat = str_eq(n, "X-SOCIALPROFILE") ? xstrdup(ics_line_param(l, "X-SERVICE-TYPE") ? ics_line_param(l, "X-SERVICE-TYPE") : ics_line_param(l, "TYPE") ? ics_line_param(l, "TYPE") : "") : chat_of(l); // of programs that do not know SOCIALPROFILE
    const Way *w = way_of(str_eq(n, "X-NICKNAME") ? "NICKNAME" : str_eq(n, "IMPP") || (str_eq(n, "URL") && (ics_line_param(l, "SERVICE-TYPE") || ics_line_param(l, "USERNAME"))) ? "SOCIALPROFILE" : n);
    int is = 0;
    while (is < COUNT(single) && !str_eq(single[is].name, n)) is++;
    if (chat) { if (*t) { const bool uri = strchr(t, ':'); Json *e = entry_new(d, way_of(uri ? "SOCIALPROFILE" : "URL"), ics_line_param(l, "PROP-ID")); if (*chat) text_in(a, e, uri ? "service" : "label", chat); if (uri) text_in(a, e, "user", ics_line_param(l, "X-USER")); text_in(a, e, "uri", t); } } // a bare name is shown among the links, as of any other card
    else if (is < COUNT(single)) text_in(a, d->card, single[is].prop, t);
    else if (str_eq(n, "JSPROP")) {
        const char *way = ics_line_param(l, "JSPTR");
        Json *j = way && (d->json += strlen(t)) <= WHOLE_JSON ? json_parse(a, t, strlen(t)) : NULL;
        if (j && !too_deep(j, WHOLE_NEST)) j->key = arena_strndup(a, way, strlen(way)), vec_push(&d->rest, j);
    } else if (str_eq(n, "X-ABLABEL")) { if (l->group) { Json *j = arena_alloc(a, sizeof *j); j->str = arena_strndup(a, t, strlen(t)), vec_push(&d->named, j), vec_push(&d->labels, ((InGroup){.group = xstrdup(l->group), .list = 1})); } }
    else if (str_eq(n, "FN")) { if (!json_str(json_get(d->card, "name"), "full")) text_in(a, object_in(a, d->card, "name", J_OBJ), "full", t); } // the first one; others are in other languages
    else if (str_eq(n, "N")) { if (!json_path(d->card, "name/components")) parts_read(d, object_in(a, d->card, "name", J_OBJ), v, name_parts, COUNT(name_parts)); }
    else if (str_eq(n, "GRAMGENDER")) text_in(a, object_in(a, d->card, "speakToAs", J_OBJ), "grammaticalGender", t);
    else if (str_eq(n, "CREATED")) { if (time_read(t, time)) text_in(a, d->card, "created", time); }
    else if (str_eq(n, "CATEGORIES") || str_eq(n, "X-FAVORITE")) {
        const char *s = str_eq(n, "X-FAVORITE") ? str_ieq(t, "true") ? "favorite" : NULL : v;
        for (char *one; (one = ics_line_piece(&s, ',')); free(one)) if (*one) put_in(a, object_in(a, d->card, "keywords", J_OBJ), one, (Json){.type = J_BOOL, .b = true});
    } else if (str_eq(n, "RELATED")) {
        Json *e = *t ? put_in(a, object_in(a, d->card, "relatedTo", J_OBJ), t, (Json){.type = J_OBJ}) : NULL;
        if (e) text_in(a, e, "@type", "Relation");
        for (int i = 0; i < l->params.n && e; i++) if (str_eq(l->params.v[i].name, "TYPE")) for (char *s = l->params.v[i].value; *s;) {
            const size_t k = strcspn(s, ",");
            char *type = arena_strndup(a, s, k);
            LOW(type);
            if (k) put_in(a, object_in(a, e, "relation", J_OBJ), type, (Json){.type = J_BOOL, .b = true});
            s += k + (s[k] == ',');
        }
    } else if (!w || !entry_line(d, w, l, v, t)) whole_other(d, l, t);
    free(v), free(t), free(chat);
}
static void whole_done(Whole *d) { // all lines are read
    for (int i = 0; i < d->labels.n; i++) for (int k = 0; k < d->labels.n && !d->labels.v[i].list; k++)
        if (d->labels.v[k].list && str_ieq(d->labels.v[i].group, d->labels.v[k].group)) { if (!str_eq(json_str(d->named.v[i], "service"), d->named.v[k]->str)) text_in(&d->a, d->named.v[i], "label", d->named.v[k]->str); break; }
    for (int i = 0; i < d->rest.n; i++) way_set(d, d->rest.v[i]->key, d->rest.v[i]);
}
static char *whole_text(Whole *d) { Buf b = {0}; whole_done(d); json_write(d->card, &b); return b.p; }

// A program that knows nothing of RFC 9555 says with a link what he is called there. There is no field for that here, but the card on the server has one. So that is read as a card of this alone, and
// whoever makes the whole card puts it in the place of those links (cards_read). Nothing else takes it for a card
static char *users_text(const Card *c) { // NULL: none
    Whole *d = whole_new();
    Arena *a = &d->a;
    bool any = false;
    text_in(a, d->card, "@type", VCARD_BESIDE);
    for (int i = 0; i < c->users.n; i++) {
        const Named_ *u = &c->users.v[i];
        const Field *f = NULL;
        for (int k = 0; k < c->c->links.n && !f; k++) if (str_eq(c->c->links.v[k].value, u->at)) f = (const Field *)&c->c->links.v[k];
        if (!f) continue;
        for (int k = 0; k < i && f; k++) if (str_eq(c->users.v[k].at, u->at) && str_eq(c->users.v[k].service, u->service) && str_eq(c->users.v[k].user, u->user)) f = NULL;
        if (!f) continue;
        Json *e = entry_new(d, way_of("SOCIALPROFILE"), NULL);
        text_in(a, e, "service", *u->service ? u->service : NULL), text_in(a, e, "user", u->user), text_in(a, e, "uri", f->value);
        if (*f->label && !str_eq(f->label, u->service)) text_in(a, e, "label", f->label);
        any = true;
    }
    Buf b = {0};
    if (any) json_write(d->card, &b);
    whole_free(d);
    return b.p;
}
static bool keywords_said(const Whole *d) { // as we write them: then the categories are no groups
    for (int i = 0; i < d->rest.n; i++) { const char *k = d->rest.v[i]->key; k += *k == '/'; if (!strncmp(k, "keywords", 8) && (!k[8] || k[8] == '/')) return true; }
    return false;
}
static void read_photo(Contact *c, const CardLine *l, PhotoTime *t) {
    if (c->photo) return;
    const char *v = l->value, *enc = ics_line_param(l, "ENCODING"), *kind = ics_line_param(l, "VALUE");
    if (str_istarts(v, "data:")) { // data:image/jpeg;base64,…
        const char *comma = strchr(v, ',');
        if (!comma || !memmem(v, (size_t)(comma - v), "base64", 6)) return;
        v = comma + 1;
    } else if ((kind && (str_ieq(kind, "uri") || str_ieq(kind, "url"))) || !enc || !(str_ieq(enc, "b") || str_ieq(enc, "BASE64"))) return; // an address: nothing is fetched
    Buf b = {0};
    mime_b64_loose(v, strlen(v), &b);
    t->bytes += b.n;
    if (b.n && t->spent < .4 + (double)t->bytes * 400e-9) {
        double from = cpu_s();
        c->photo = photo_small(image_decode(b.p, b.n));
        t->spent += cpu_s() - from;
    }
    buf_free(&b);
}
static void one_more(Card *d, const CardLine *l, char **to, const char *title, char *s) { // there is room for one; takes s
    if (*to && strcmp(*to, s)) extra(d, l, title, s); else take(to, s);
}
static void card_line(Card *d, const CardLine *l, PhotoTime *photos) {
    Contact *c = d->c;
    const char *n = l->name;
    char *chat;
    if (d->whole) {
        const bool named = ics_line_param(l, "PROP-ID"), photo = str_eq(n, "PHOTO");
        if (photo && named && !c->photo) { read_photo(c, l, photos); if (c->photo) return; } // the first one is shown. We write it before all others
        whole_line(d->whole, l);
        if (str_eq(n, "JSPROP") || (named && (photo || str_eq(n, "LOGO")))) return; // words of its own, and other pictures
    }
    if (str_eq(n, "FN")) take(&d->formatted, text_of(l));
    else if (str_eq(n, "N")) { char *v = value_of(l); take(&d->family_first, name_text(v)); free(v); }
    else if (str_eq(n, "ORG")) {
        char *v = value_of(l), *part;
        const char *s = v;
        Buf b = {0};
        buf_add(&b, "", 0);
        while ((part = ics_line_piece(&s, ';'))) { if (*part) { if (b.n) buf_str(&b, ", "); buf_str(&b, part); } free(part); }
        one_more(d, l, &c->company, "Company", b.p);
        free(v);
    } else if (str_eq(n, "TITLE")) one_more(d, l, &c->title, "Job", text_of(l));
    else if (str_eq(n, "ROLE")) one_more(d, l, &d->role, "Role", text_of(l));
    else if (str_eq(n, "NICKNAME") || str_eq(n, "X-NICKNAME")) one_more(d, l, &c->nickname, "Nickname", text_of(l));
    else if (str_eq(n, "NOTE")) {
        char *t = text_of(l);
        if (!c->notes) take(&c->notes, t);
        else { // one under the other
            if (!strstr(c->notes, t)) { Buf b = {0}; buf_fmt(&b, "%s\n%s", c->notes, t); free(c->notes); c->notes = b.p; }
            free(t);
        }
    }
    else if (str_eq(n, "EMAIL")) {
        char *v = text_of(l);
        if (str_istarts(v, "mailto:")) memmove(v, v + 7, strlen(v) - 6);
        add_field(d, l, 0, label_of(l), v);
    } else if (str_eq(n, "TEL")) {
        char *v = text_of(l);
        if (str_istarts(v, "tel:")) memmove(v, v + 4, strlen(v) - 3);
        add_field(d, l, 1, label_of(l), v);
    } else if (str_eq(n, "ADR")) { char *v = value_of(l); add_field(d, l, 2, label_of(l), address_text(v)); free(v); }
    else if (str_eq(n, "URL")) add_field(d, l, 3, label_of(l), text_of(l));
    else if (str_eq(n, "IMPP") || str_eq(n, "X-SOCIALPROFILE") || str_eq(n, "SOCIALPROFILE")) {
        const char *service = ics_line_param(l, "X-SERVICE-TYPE");
        if (!service) service = ics_line_param(l, "SERVICE-TYPE");
        if (!service && str_eq(n, "X-SOCIALPROFILE")) service = ics_line_param(l, "TYPE");
        const char *user = d->whole ? NULL : ics_line_param(l, "X-USER") ? ics_line_param(l, "X-USER") : ics_line_param(l, "USERNAME");
        char *at = text_of(l);
        for (size_t k = strlen(at); k && (u8)at[k - 1] <= 32;) at[--k] = 0; // as add_field has it
        if (user && *user && strchr(at, ':')) vec_push(&d->users, ((Named_){xstrdup(at), xstrdup(service ? service : ""), xstrdup(user)}));
        else if (user && *user && !str_eq(at, user)) extra(d, l, service && *service ? service : "Profile", xstrdup(user)); // it leads nowhere
        add_field(d, l, 3, service ? xstrdup(service) : label_of(l), at);
    } else if ((chat = chat_of(l))) add_field(d, l, 3, chat, text_of(l));
    else if (str_eq(n, "BDAY")) {
        const char *omit = ics_line_param(l, "X-APPLE-OMIT-YEAR");
        int b = birthday_of(l->value, omit ? atoi(omit) : -1);
        if (b) c->birthday = b; else extra(d, l, "Birthday", text_of(l)); // "circa 1800", or only a month
    } else if (str_eq(n, "PHOTO") || str_eq(n, "LOGO")) {
        const bool logo = *n == 'L';
        if (!logo && d->logo) image_free(c->photo), c->photo = NULL, d->logo = false;
        const bool had = c->photo;
        read_photo(c, l, photos);
        if (logo && !had && c->photo) d->logo = true;
        if (!c->photo && str_istarts(l->value, "http")) extra(d, l, logo ? "Logo" : "Photo", text_of(l)); // nothing is fetched
    } else if (str_eq(n, "LABEL")) { if (!d->label) d->label = text_of(l); }
    else if (str_eq(n, "UID")) take(&d->uid, text_of(l));
    else if (str_eq(n, "KIND") || str_eq(n, "X-ADDRESSBOOKSERVER-KIND")) c->is_group = str_ieq(l->value, "group");
    else if ((str_eq(n, "MEMBER") || str_eq(n, "X-ADDRESSBOOKSERVER-MEMBER"))) vec_push(&d->members, text_of(l));
    else if (str_eq(n, "CATEGORIES")) { // groups; "starred" and "myContacts" are Google's own
        char *v = value_of(l), *one;
        const char *s = v;
        while ((one = ics_line_piece(&s, ','))) {
            char *t = NULL;
            take(&t, one);
            if (str_ieq(t, "starred")) c->favorite = true;
            else if (t && !str_ieq(t, "myContacts") && !str_ieq(t, "my contacts")) { vec_push(&d->categories, t); t = NULL; }
            free(t);
        }
        free(v);
    }
    else if (str_eq(n, "X-FAVORITE") || str_eq(n, "X-STARRED")) c->favorite = str_ieq(l->value, "true") || str_eq(l->value, "1");
    else if (str_eq(n, "X-ABLABEL")) { if (l->group) vec_push(&d->labels, ((GroupLabel){xstrdup(l->group), plain_label(text_of(l))})); }
    else other_line(d, l);
}
static bool card_end(Card *d) { // false if there is nothing in it
    Contact *c = d->c;
    Field *lists[] = {c->emails.v, c->phones.v, c->addresses.v, c->links.v};
    for (int i = 0; i < d->grouped.n; i++)
        for (int k = 0; k < d->labels.n; k++) {
            if (!str_ieq(d->grouped.v[i].group, d->labels.v[k].group) || !*d->labels.v[k].label) continue;
            Field *f = &lists[d->grouped.v[i].list][d->grouped.v[i].at];
            free(f->label);
            f->label = xstrdup(d->labels.v[k].label);
            break;
        }
    // Two lines are the same only when they are called the same too
    for (int k = 0; k < 4; k++) {
        typeof(c->emails) *f = (void *[]){&c->emails, &c->phones, &c->addresses, &c->links}[k];
        for (int i = f->n; i-- > 1;) for (int j = 0; j < i; j++) if (str_eq(f->v[i].value, f->v[j].value) && (str_eq(f->v[i].label, f->v[j].label) || !*f->v[i].label)) { free(f->v[i].label); free(f->v[i].value); vec_del(f, i); break; }
    }
    if (d->label && *d->label && !c->addresses.n) vec_push(&c->addresses, ((Field){xstrdup(""), d->label})), d->label = NULL;
    if (d->formatted && *d->formatted) { // is there a word in the parts of the name that it leaves out?
        const char *s = d->family_first;
        bool more = false;
        while (s && *s) { const size_t k = strcspn(s, " ,\n"); char *w = xstrndup(s, k); more |= *w && !str_ifind(d->formatted, w); free(w); s += k + (s[k] != 0); }
        if (more) extra(d, &(CardLine){0}, "Name", d->family_first), d->family_first = NULL;
        c->name = d->formatted, d->formatted = NULL;
    } else if (d->family_first) c->name = d->family_first, d->family_first = NULL;
    if (!c->title && d->role) c->title = d->role, d->role = NULL;
    else if (d->role && !str_eq(d->role, c->title)) extra(d, &(CardLine){0}, "Role", d->role), d->role = NULL;
    Buf notes = {0};
    if (d->extras.n && c->notes) buf_str(&notes, c->notes);
    for (int i = 0; i < d->extras.n; i++) {
        const Extra *e = &d->extras.v[i];
        const char *title = e->title;
        for (int k = 0; k < d->labels.n && e->group; k++) if (str_ieq(d->labels.v[k].group, e->group) && *d->labels.v[k].label) title = d->labels.v[k].label;
        buf_fmt(&notes, "%s%s: %s", notes.n ? "\n" : "", title, e->value);
    }
    if (d->extras.n) free(c->notes), c->notes = notes.p;
    if (!c->name) c->name = xstrdup(c->company ? c->company : c->nickname ? c->nickname : c->emails.n ? c->emails.v[0].value : c->phones.n ? c->phones.v[0].value : c->links.n ? c->links.v[0].value : "");
    if (!*c->name && c->addresses.n) free(c->name), c->name = xstrndup(c->addresses.v[0].value, strcspn(c->addresses.v[0].value, "\n"));
    return *c->name || c->notes || c->photo || d->whole;
}
void vcard_contact_free(Contact *c) {
    vec_free(&c->members);
    free(c->name); free(c->company); free(c->title); free(c->nickname); free(c->notes);
    Field *lists[] = {c->emails.v, c->phones.v, c->addresses.v, c->links.v};
    int n[] = {c->emails.n, c->phones.n, c->addresses.n, c->links.n};
    for (int k = 0; k < 4; k++) { for (int i = 0; i < n[k]; i++) { free(lists[k][i].label); free(lists[k][i].value); } free(lists[k]); }
    if (c->photo) image_free(c->photo);
    free(c->card);
    free(c);
}
static void card_clear(Card *d) {
    whole_free(d->whole);
    free(d->family_first); free(d->formatted); free(d->role); free(d->uid);
    for (int i = 0; i < d->grouped.n; i++) free(d->grouped.v[i].group);
    for (int i = 0; i < d->labels.n; i++) { free(d->labels.v[i].group); free(d->labels.v[i].label); }
    for (int i = 0; i < d->members.n; i++) free(d->members.v[i]);
    for (int i = 0; i < d->categories.n; i++) free(d->categories.v[i]);
    for (int i = 0; i < d->users.n; i++) { free(d->users.v[i].at); free(d->users.v[i].service); free(d->users.v[i].user); }
    vec_free(&d->users);
    for (int i = 0; i < d->extras.n; i++) { free(d->extras.v[i].group); free(d->extras.v[i].title); free(d->extras.v[i].value); }
    free(d->label);
    vec_free(&d->grouped); vec_free(&d->labels); vec_free(&d->members); vec_free(&d->categories); vec_free(&d->extras);
    *d = (Card){0};
}
static const char *bare_uid(const char *s) { return str_istarts(s, "urn:uuid:") ? s + 9 : str_istarts(s, "mailto:") ? s + 7 : s; }
typedef struct { u64 hash; int at; } Known;
static int by_hash(const void *a, const void *b) { u64 x = ((const Known *)a)->hash, y = ((const Known *)b)->hash; return (x > y) - (x < y); }
static void join_groups(Contact **c, Uids *u, int n) { // members by uid or address
    Vec(Known) known = {0};
    for (int i = 0; i < n; i++) {
        if (u[i].uid) vec_push(&known, ((Known){hash_str(bare_uid(u[i].uid)), i}));
        for (int k = 0; k < c[i]->emails.n; k++) vec_push(&known, ((Known){hash_str(c[i]->emails.v[k].value), i}));
    }
    if (known.n) qsort(known.v, (size_t)known.n, sizeof *known.v, by_hash);
    for (int i = 0; i < n && known.n; i++)
        for (int k = 0; k < u[i].members.n; k++) {
            Known want = {hash_str(bare_uid(u[i].members.v[k])), 0}, *hit = bsearch(&want, known.v, (size_t)known.n, sizeof want, by_hash);
            if (hit && hit->at != i) vec_push(&c[i]->members, -1 - hit->at);
        }
    vec_free(&known);
}
typedef struct { int *at, cap, n; } Named; // places in the list of cards + 1, by the name: a file may have as many categories as cards
static int *named_place(const Named *t, Contact *const *cards, const char *name) {
    u32 h = 2166136261u;
    for (const char *s = name; *s; s++) h = (h ^ (u8)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 16777619u;
    int i = (int)(h & (u32)(t->cap - 1));
    while (t->at[i] && !str_ieq(cards[t->at[i] - 1]->name ? cards[t->at[i] - 1]->name : "", name)) i = (i + 1) & (t->cap - 1);
    return &t->at[i];
}
static void named_add(Named *t, Contact *const *cards, int card) {
    if (2 * (t->n + 1) > t->cap) {
        Named more = {.cap = MAX(64, t->cap * 2)};
        more.at = xcalloc((size_t)more.cap, sizeof *more.at);
        for (int i = 0; i < t->cap; i++) if (t->at[i]) *named_place(&more, cards, cards[t->at[i] - 1]->name ? cards[t->at[i] - 1]->name : "") = t->at[i], more.n++;
        free(t->at), *t = more;
    }
    int *at = named_place(t, cards, cards[card]->name ? cards[card]->name : "");
    if (!*at) *at = card + 1, t->n++; // the first one of this name
}
static void add_categories(void *cards_, void *uids_) { // each is a group, that of the file if it has one of this name
    Vec(Contact *) *cards = cards_;
    Vec(Uids) *uids = uids_;
    const int n = cards->n;
    Named groups = {0};
    for (int i = 0; i < n; i++) if (cards->v[i]->is_group) named_add(&groups, cards->v, i);
    for (int i = 0; i < n; i++) for (int k = 0; k < uids->v[i].categories.n; k++) {
        const char *name = uids->v[i].categories.v[k];
        int *at = groups.cap ? named_place(&groups, cards->v, name) : NULL, g = at ? *at - 1 : -1;
        if (g < 0) {
            Contact *c = xcalloc(1, sizeof *c);
            c->is_group = true, c->name = xstrdup(name);
            vec_push(cards, c);
            vec_push(uids, (Uids){0});
            named_add(&groups, cards->v, g = cards->n - 1);
        }
        Contact *c = cards->v[g];
        bool in = c == cards->v[i];
        for (int j = c->members.n; j-- > 0 && !in;) in = c->members.v[j] == -1 - i;
        if (!in) vec_push(&c->members, -1 - i);
    }
    free(groups.at);
}
// In what the lines are written that are no UTF-8 and do not say it. All of them together tell more than each alone. Whoever asks
// for one himself writes it before the first card (VCARD_AS), and is not asked
static void find_set(const char *text, size_t len) {
    enum { ENOUGH = 1 << 15 };
    taken = (VcardSet){.set = "utf-8", .sure = true};
    file_charset = "utf-8";
    const bool plain = str_eq(charset_likely(text, len), "utf-8");
    if (plain && !strcasestr(text, "quoted-printable")) return;
    LineReader r = {text, text + len};
    CardLine l = {0};
    Buf one = {0};
    CharsetWords words = {0};
    bool begun = false;
    while (words.all.n < ENOUGH && ics_line_next(&r, &l)) {
        begun |= str_eq(l.name, "BEGIN");
        if (!begun && str_eq(l.name, VCARD_AS)) { snprintf(taken.set, sizeof taken.set, "%.15s", l.value); break; }
        if (ics_line_param(&l, "CHARSET") || (plain && !quoted(&l))) continue;
        one.n = 0;
        raw_value(&l, &one);
        charset_words_add(&words, one.p, one.n);
    }
    if (words.all.n) snprintf(taken.set, sizeof taken.set, "%s", charset_of_words(&words, 0, &taken.sure));
    file_charset = taken.set;
    ics_line_free(&l);
    buf_free(&one), vec_free(&words.seen);
}
int vcard_parse(const char *p, size_t n, Contact ***out) {
    // Every line may have its own character set, so the bytes stay as they are
    bool wide = n >= 2 && (((u8)p[0] == 0xFF && (u8)p[1] == 0xFE) || ((u8)p[0] == 0xFE && (u8)p[1] == 0xFF) || memchr(p, 0, MIN(n, 100)));
    char *text = wide ? ics_file_text(p, n) : xstrndup(p, n);
    size_t len = wide ? strlen(text) : 0;
    if (!wide) { for (size_t i = 0; i < n; i++) if (text[i]) text[len++] = text[i]; text[len] = 0; }
    find_set(text, len);
    LineReader r = {text, text + len};
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) r.p += 3;
    CardLine l = {0};
    Vec(Contact *) cards = {0};
    Vec(Uids) uids = {0};
    Card d = {0};
    PhotoTime photos = {0};
    int inner = 0; // a card within a card: the agent, whom nobody wants
    const char *over = NULL, *named = NULL, *rest = NULL;
    for (bool more = true; more;) {
        more = ics_line_next(&r, &l);
        bool begin = more && str_eq(l.name, "BEGIN") && str_ieq(l.value, "VCARD"), end = !more || (str_eq(l.name, "END") && str_ieq(l.value, "VCARD"));
        if (begin && d.c && str_eq(l.name, "BEGIN")) { inner++; continue; }
        if (end && more && inner) { inner--; continue; }
        if (begin && cards.n >= MAX_CARDS) taken.cut = true;
        else if (begin) { // does it come from a card that says more? Each place is looked for once, however many cards there are
            d.c = xcalloc(1, sizeof *d.c);
            over = next_of(over, &r, "END:VCARD"), named = next_of(named, &r, ";PROP-ID="), rest = next_of(rest, &r, ";JSPTR=");
            if (MIN(named, rest) < over) d.whole = whole_new();
        }
        else if (end && d.c) {
            if (card_end(&d)) {
                if (d.whole && keywords_said(d.whole)) { for (int i = 0; i < d.categories.n; i++) free(d.categories.v[i]); d.categories.n = 0; }
                d.c->card = d.whole ? whole_text(d.whole) : users_text(&d);
                vec_push(&cards, d.c);
                Uids u = {.uid = d.uid};
                d.uid = NULL;
                for (int i = 0; i < d.members.n; i++) vec_push(&u.members, d.members.v[i]);
                d.members.n = 0;
                for (int i = 0; i < d.categories.n; i++) vec_push(&u.categories, d.categories.v[i]);
                d.categories.n = 0;
                vec_push(&uids, u);
            } else vcard_contact_free(d.c);
            card_clear(&d);
        } else if (d.c && !inner && more) card_line(&d, &l, &photos);
    }
    ics_line_free(&l);
    join_groups(cards.v, uids.v, cards.n);
    add_categories(&cards, &uids);
    for (int i = 0; i < uids.n; i++) {
        free(uids.v[i].uid);
        for (int k = 0; k < uids.v[i].members.n; k++) free(uids.v[i].members.v[k]);
        for (int k = 0; k < uids.v[i].categories.n; k++) free(uids.v[i].categories.v[k]);
        vec_free(&uids.v[i].members); vec_free(&uids.v[i].categories);
    }
    vec_free(&uids);
    file_charset = NULL;
    free(text);
    *out = cards.v;
    return cards.n;
}

// ── Writing ─────────────────────────────────────────────────────
typedef struct { Buf *out; int version, groups; PhotoFn photo; } Writer;
static bool ascii(const char *s) { for (; *s; s++) if ((u8)*s >= 127 || (u8)*s < 32) return false; return true; }
static void put(Writer *w, const char *name, const char *escaped) { // name with its parameters
    Buf b = {0};
    if (w->version == 21) {
        if (ascii(escaped)) buf_fmt(&b, "%s:%s\r\n", name, escaped);
        else { // =XX, broken with = at the line end
            buf_fmt(&b, "%s;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:", name);
            size_t col = b.n;
            for (const u8 *s = (const u8 *)escaped; *s; s++) {
                if (col > 70) { buf_str(&b, "=\r\n"); col = 0; }
                if (*s > 32 && *s < 127 && *s != '=') { buf_ch(&b, (char)*s); col++; }
                else { buf_fmt(&b, "=%02X", *s); col += 3; }
            }
            buf_str(&b, "\r\n");
        }
        buf_add(w->out, b.p, b.n);
    } else {
        buf_fmt(&b, "%s:%s", name, escaped);
        ics_line_write(b.p, b.n, w->out);
    }
    buf_free(&b);
}
static void add_escaped(Writer *w, const char *s, Buf *b) {
    if (w->version != 21) { ics_line_escape(s, b); return; }
    for (; s && *s; s++) { // 2.1 knows only the semicolon; its line ends go into =0D=0A
        if (*s == ';') buf_str(b, "\\;");
        else if (*s == '\n') buf_str(b, "\r\n");
        else if ((u8)*s >= 32) buf_ch(b, *s);
    }
}
static void put_text(Writer *w, const char *name, const char *before, const char *s, const char *after) {
    if (!s || !*s) return;
    Buf b = {0};
    buf_str(&b, before);
    add_escaped(w, s, &b);
    buf_str(&b, after);
    put(w, name, b.p);
    buf_free(&b);
}
static void put_fields(Writer *w, const Field *f, int n, const char *name, const char *before, const char *after) {
    static const struct { const char *label, *type; } types[] = {{"home", "HOME"}, {"work", "WORK"}, {"mobile", "CELL"}, {"cell", "CELL"}, {"fax", "FAX"}, {"workfax", "WORK,FAX"}, {"homefax", "HOME,FAX"}, {"pager", "PAGER"}, {"school", "SCHOOL"}, {"main", "MAIN"}, {"other", "OTHER"}};
    for (int i = 0; i < n; i++) {
        const char *type = NULL, *label = f[i].label ? f[i].label : "";
        for (int k = 0; k < COUNT(types); k++) if (str_ieq(label, types[k].label)) type = types[k].type;
        Buf b = {0};
        bool own = *label && !type;
        if (own) buf_fmt(&b, "item%d.", ++w->groups);
        buf_str(&b, name);
        if (str_eq(name, "EMAIL") && w->version < 40) buf_str(&b, w->version == 21 ? ";INTERNET" : ";TYPE=INTERNET");
        if (type) { buf_fmt(&b, w->version == 21 ? ";%s" : ";TYPE=%s", type); for (char *c = b.p; w->version == 21 && *c; c++) if (*c == ',') *c = ';'; }
        put_text(w, b.p, before, f[i].value, after);
        if (own) {
            char t[32];
            snprintf(t, sizeof t, "item%d.X-ABLabel", w->groups);
            put_text(w, t, "", label, "");
        }
        buf_free(&b);
    }
}
static void put_photo(Writer *w, const Image *im) {
    if (!im || im->w <= 0 || im->h <= 0) return;
    Buf file = {0}, b = {0};
    const bool own = w->photo && w->photo(im, &file) && file.n > 8 && file.n <= 1 << 20, jpeg = own && !memcmp(file.p, "\xFF\xD8\xFF", 3);
    const bool given = jpeg || (own && !memcmp(file.p, "\x89PNG", 4));
    const char *type = jpeg ? "JPEG" : "PNG";
    Image *small = NULL;
    if (!given) buf_free(&file);
    if (!given && (im->w > PHOTO_SIDE || im->h > PHOTO_SIDE)) {
        double k = (double)PHOTO_SIDE / MAX(im->w, im->h);
        small = image_scale(im, MAX(1, (int)(im->w * k)), MAX(1, (int)(im->h * k)));
        if (small) im = small;
    }
    if (!given) png_encode(im->px, im->w, im->h, im->w, &file);
    if (w->version == 21) { // lines of its own, closed by an empty one
        buf_fmt(w->out, "PHOTO;ENCODING=BASE64;%s:\r\n", type);
        mime_b64_lines(file.p, file.n, "\r\n", &b);
        for (const char *s = b.p; s && *s;) { size_t n = strcspn(s, "\n") + 1; buf_ch(w->out, ' '); buf_add(w->out, s, n); s += n; }
        buf_str(w->out, "\r\n");
    } else {
        mime_b64_lines(file.p, file.n, "", &b);
        if (file.n) put(w, w->version == 40 ? "PHOTO" : jpeg ? "PHOTO;ENCODING=b;TYPE=JPEG" : "PHOTO;ENCODING=b;TYPE=PNG", "");
        if (file.n) { // the value after the name, folded in one go
            w->out->n -= 2; // over the line end just written
            Buf v = {0};
            if (w->version == 40) buf_str(&v, jpeg ? "data:image/jpeg;base64," : "data:image/png;base64,");
            buf_add(&v, b.p, b.n);
            for (size_t i = 0; i < v.n; i += 74) { buf_str(w->out, "\r\n "); buf_add(w->out, v.p + i, MIN(v.n - i, 74)); }
            buf_str(w->out, "\r\n");
            buf_free(&v);
        }
    }
    buf_free(&file);
    buf_free(&b);
    image_free(small);
}
static void uid_of(const Contact *c, char out[64]) { // the same each time for the same contact
    u64 a = hash_str(c->jid && *c->jid ? c->jid : c->name), b = hash_bytes(&c->account, sizeof c->account, hash_str(c->emails.n ? c->emails.v[0].value : "") ^ (u64)c->id * 31);
    if (c->jid && *c->jid) b = hash_bytes(c->jid, strlen(c->jid), 77 + (u64)c->account);
    snprintf(out, 64, "urn:uuid:%08x-%04x-8%03x-8%03x-%012llx", (u32)(a >> 32), (u32)(a >> 16) & 0xFFFF, (u32)a & 0xFFF, (u32)(b >> 48) & 0xFFF, (unsigned long long)(b & 0xFFFFFFFFFFFF));
}
static void put_name(Writer *w, const char *as, const char *name) { // the last word is taken for the family name
    size_t n = strlen(name);
    while (n && name[n - 1] == ' ') n--;
    const char *sp = memrchr(name, ' ', n);
    char *family = sp ? xstrndup(sp + 1, (size_t)(name + n - sp - 1)) : xstrdup(""), *given = xstrndup(name, sp ? (size_t)(sp - name) : n);
    Buf b = {0};
    add_escaped(w, family, &b);
    buf_ch(&b, ';');
    add_escaped(w, given, &b);
    buf_str(&b, ";;;");
    put(w, as, b.p);
    buf_free(&b);
    free(family);
    free(given);
}

// ── Writing the whole card ──────────────────────────────────────
static bool clean(const char *s) { // it goes into a parameter and comes out the same; that word there would be taken for the encoding of the line
    for (const char *c = s; c && *c; c++) if (((u8)*c < 32 && *c != '\n') || *c == 127) return false;
    return s && !strcasestr(s, "QUOTED-PRINTABLE");
}
static void add_param(Buf *b, const char *name, const char *v) { if (v && *v && clean(v)) buf_fmt(b, ";%s=", name), ics_line_param_value(v, b); }
static bool clean_keys(const Json *o) { for (const Json *x = o->child; x; x = x->next) if (!clean(x->key)) return false; return true; }
static bool same_json(const Json *a, const Json *b) { // with or without the names of the types
    if (!a || !b || a->type != b->type) return false;
    if (a->type == J_STR) return str_eq(a->str, b->str);
    if (a->type == J_NUM) return a->num == b->num;
    if (a->type == J_BOOL) return a->b == b->b;
    const Json *x = a->child, *y = b->child;
    if (a->type == J_ARR) { while (x && y && same_json(x, y)) x = x->next, y = y->next; return !x && !y; }
    for (; x; x = x->next) if (!same_json(x, json_get(b, x->key)) && !(str_eq(x->key, "@type") && !json_get(b, x->key))) return false;
    for (; y; y = y->next) if (!json_get(a, y->key) && !str_eq(y->key, "@type")) return false;
    return true;
}
static void put_json(Writer *w, const Buf *way, const Json *j) {
    Buf b = {0}, name = {0};
    buf_str(&name, "JSPROP;JSPTR="), ics_line_param_value(way->p, &name);
    json_write(j, &b);
    if (b.n <= WHOLE_JSON) put_text(w, name.p, "", b.p, "");
    buf_free(&b), buf_free(&name);
}
static void put_rest(Writer *w, const Json *got, const Json *want, Buf *way) { // whatever want says and got does not
    const size_t n = way->n;
    #define STEP(key_) do { if (n) buf_ch(way, '/'); for (const char *s_ = key_; *s_; s_++) if (*s_ == '~') buf_str(way, "~0"); else if (*s_ == '/') buf_str(way, "~1"); else buf_ch(way, *s_); } while (0)
    for (const Json *x = want->child; x; x = x->next) {
        const Json *g = json_get(got, x->key);
        if ((!n && theirs(x->key)) || !clean(x->key) || (!g && (x->type == J_NULL || str_eq(x->key, "@type")))) continue;
        if (same_json(g, x)) continue;
        STEP(x->key);
        if (g && g->type == J_OBJ && x->type == J_OBJ && x->child && clean_keys(x)) put_rest(w, g, x, way); else put_json(w, way, x);
        way->p[way->n = n] = 0;
    }
    for (const Json *g = got->child; g; g = g->next) if (!json_get(want, g->key) && !str_eq(g->key, "@type") && (n || !theirs(g->key))) { STEP(g->key); put_json(w, way, &(Json){0}); way->p[way->n = n] = 0; }
    #undef STEP
}
static void put_parts(Writer *w, const Json *list, const char *const *names, int n, Buf *out) { // what has no place of its own stands in the third: of a name one given name more, of an address the street. The family's second name and a "junior" have theirs
    for (int i = 0; i < n; i++) {
        bool any = false;
        if (i) buf_ch(out, ';');
        for (const Json *c = list->child; c; c = c->next) {
            const char *kind = json_str(c, "kind"), *v = json_str(c, "value");
            int at = 0;
            if (!v || !*v || str_eq(kind, "separator")) continue;
            if (n == COUNT(name_parts)) kind = str_eq(kind, "surname2") ? "surname" : str_eq(kind, "generation") ? "credential" : kind;
            while (at < n && !str_eq(names[at], kind)) at++;
            if ((at < n ? at : 2) != i) continue;
            if (any) buf_ch(out, ' ');
            add_escaped(w, v, out), any = true;
        }
    }
}
static bool put_time(const char *s, bool wide, Buf *out) { // false: it is none
    char time[24];
    Buf b = {0};
    time_bare(s, &b);
    const bool is = time_read(b.p ? b.p : "", time);
    buf_free(&b);
    if (is && wide) buf_str(out, time); else if (is) time_bare(time, out);
    return is;
}
static bool put_date(Writer *w, const Json *on, Buf *more, Buf *out) {
    const char *utc = json_str(on, "utc");
    const i64 y = json_int(on, "year", 0), m = json_int(on, "month", 0), d = json_int(on, "day", 0);
    if (utc) put_time(utc, w->version != 40, out);
    else if (m < 1 || m > 12 || d < 1 || d > 31 || y < 0 || y > 9999) return false; // only a year, or a month: no line that everybody reads says that
    else if (w->version == 40 && !y) buf_fmt(out, "--%02d%02d", (int)m, (int)d);
    else buf_fmt(out, w->version == 40 ? "%04d%02d%02d" : "%04d-%02d-%02d", y ? (int)y : 1604, (int)m, (int)d);
    if (!utc && !y && w->version != 40) buf_str(more, ";X-APPLE-OMIT-YEAR=1604");
    return out->n;
}
static void put_entry(Writer *w, const Way *way, const Json *e) {
    const bool v3 = w->version != 40, service = str_eq(way->top, "onlineServices");
    const char *name = way->name, *s = way->prop ? json_str(e, way->prop) : NULL, *label = json_str(e, "label"), *level = json_str(e, "level");
    const i64 pref = json_int(e, "pref", 0), index = json_int(e, "listAs", 0);
    Buf v = {0}, more = {0}, b = {0}, types = {0};
    if (e->type != J_OBJ || !*e->key || !clean(e->key)) return;
    if (str_eq(way->top, "organizations")) {
        add_escaped(w, json_str(e, "name"), &v);
        const Json *units = json_get(e, "units");
        for (const Json *u = units && units->type == J_ARR ? units->child : NULL; u; u = u->next) buf_ch(&v, ';'), add_escaped(w, json_str(u, "name"), &v);
    } else if (str_eq(way->top, "addresses")) {
        const Json *parts = json_get(e, "components");
        const bool known = parts && parts->type == J_ARR && parts->child;
        if (known) put_parts(w, parts, address_parts, COUNT(address_parts), &v);
        else if (json_str(e, "full")) buf_str(&v, ";;"), add_escaped(w, json_str(e, "full"), &v), buf_str(&v, ";;;;"); // the lines as they are
        for (int i = !known; i < COUNT(address_beside); i++) add_param(&more, address_beside[i].param, json_str(e, address_beside[i].prop));
    } else if (*way->top == 'a') put_date(w, json_get(e, "date"), &more, &v);
    else {
        const bool web = str_istarts(s, "http:") || str_istarts(s, "https:"), file = str_eq(name, "KEY") || str_eq(way->top, "media");
        if (service && !s) s = json_str(e, "user"), buf_str(&more, ";VALUE=text");
        else if (service && v3) { // what programs that know 3.0 make a link of
            if (!label) label = json_str(e, "service");
            if (!web) name = "IMPP"; else if (json_str(e, "service")) name = "URL";
        }
        if (str_eq(way->top, "phones") && str_istarts(s, "tel:")) { if (v3) s += 4; else buf_str(&more, ";VALUE=uri"); }
        if (file && v3) buf_str(&more, ";VALUE=uri");
        bool plain = s && str_eq(way->prop, "uri") && (!v3 || str_istarts(s, "data:")); // 4.0 masks nothing in an address; readers of 3.0 end one at its comma
        for (const char *c = s; plain && *c; c++) plain = (u8)*c >= 32 && *c != 127 && *c != '\\';
        if (plain) buf_str(&v, s); else add_escaped(w, s, &v);
    }
    if (v.n && v.p[strspn(v.p, way->prop ? "" : ";")]) {
        if (label && *label) buf_fmt(&b, "item%d.", ++w->groups);
        buf_str(&b, name), add_param(&b, "PROP-ID", e->key);
        if (v3 && str_eq(name, "EMAIL")) buf_str(&types, "INTERNET");
        for (int i = 0; i < COUNT(flags); i++) if (flag_fits(i, way) && json_bool(json_get(e, flags[i].in), flags[i].flag, false)) buf_fmt(&types, "%s%s", types.n ? "," : "", flags[i].type);
        if (v3 && pref == 1) buf_str(&types, types.n ? ",PREF" : "PREF");
        if (types.n) buf_fmt(&b, ";TYPE=%s", types.p);
        if (pref >= 1 && pref <= 100) buf_fmt(&b, ";PREF=%d", (int)pref);
        for (int i = 0; i < COUNT(beside); i++) add_param(&b, beside[i].param, json_str(e, beside[i].prop));
        for (int i = 0; i < COUNT(levels) && str_eq(way->top, "personalInfo"); i++) if (str_eq(level, levels[i][0])) add_param(&b, "LEVEL", levels[i][*way->kind == 'e']);
        if (index > 0 && index <= 1 << 20) buf_fmt(&b, ";INDEX=%d", (int)index);
        if (more.n) buf_str(&b, more.p);
        put(w, b.p, v.p);
        if (label && *label) { char t[32]; snprintf(t, sizeof t, "item%d.X-ABLabel", w->groups); put_text(w, t, "", label, ""); }
    }
    buf_free(&v), buf_free(&more), buf_free(&b), buf_free(&types);
}
static void put_entries(Writer *w, const char *top, const Json *map) {
    for (const Json *e = map && map->type == J_OBJ ? map->child : NULL; e; e = e->next) {
        const char *kind = json_str(e, "kind");
        for (int i = 0; i < COUNT(ways); i++) if (str_eq(ways[i].top, top) && (!ways[i].kind || str_eq(ways[i].kind, kind))) { put_entry(w, &ways[i], e); break; }
    }
}
static void put_others(Writer *w, const Json *list) { // "vCardProps": lines of other programs, [name, parameters, type, value]
    static const char *const known[] = {"BEGIN", "END", "VERSION", "REV", "MEMBER", "FN", "N", "IMPP", "JSPROP", "GRAMGENDER", "CREATED", "CATEGORIES", "RELATED", "X-ABLABEL", "X-FAVORITE", "X-ADDRESSBOOKSERVER*"};
    for (const Json *p = list->type == J_ARR ? list->child : NULL; p; p = p->next) {
        const Json *of[4] = {json_at(p, 0), json_at(p, 1), json_at(p, 2), json_at(p, 3)};
        bool fits = p->len == 4 && p->type == J_ARR && of[0]->type == J_STR && of[1]->type == J_OBJ && of[2]->type == J_STR && of[3]->type == J_STR && *of[0]->str;
        Buf b = {0};
        if (fits) buf_str(&b, of[0]->str);
        #define TOKEN(s) (!(s)[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-")])
        for (char *c = b.p; fits && *c; c++) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
        fits = fits && TOKEN(b.p) && TOKEN(of[2]->str) && !in_list(b.p, known, COUNT(known)) && !way_of(b.p);
        for (int i = 0; i < COUNT(single) && fits; i++) fits = !str_eq(single[i].name, b.p);
        for (const Json *x = fits ? of[1]->child : NULL; x && fits; x = x->next) if ((fits = x->type == J_STR && *x->key && TOKEN(x->key) && !str_ieq(x->key, "group"))) add_param(&b, x->key, x->str);
        #undef TOKEN
        if (fits && !str_eq(of[2]->str, "unknown")) add_param(&b, "VALUE", of[2]->str);
        if (fits) put_text(w, b.p, "", of[3]->str, "");
        buf_free(&b);
    }
}
static void put_whole(Writer *w, const Json *card, const char *shown) { // shown: what he is called where the card does not say it
    Buf *out = w->out, lines = {0}, way = {0};
    const Json *name = json_get(card, "name"), *parts = json_get(name, "components");
    const char *full = json_str(name, "full");
    w->out = &lines;
    if (full && *full) put_text(w, "FN", "", full, ""); else put_text(w, "FN;DERIVED=TRUE", "", shown, "");
    if (parts && parts->type == J_ARR && parts->child) { Buf b = {0}; put_parts(w, parts, name_parts, COUNT(name_parts), &b); put(w, "N", b.p); buf_free(&b); }
    else put_name(w, "N;DERIVED=TRUE", full && *full ? full : shown);
    for (const Json *x = card->child; x; x = x->next) {
        const char *k = x->key;
        put_entries(w, k, x);
        if (str_eq(k, "speakToAs")) put_text(w, "GRAMGENDER", "", json_str(x, "grammaticalGender"), ""), put_entries(w, "speakToAs/pronouns", json_get(x, "pronouns"));
        else if (str_eq(k, "vCardProps")) put_others(w, x);
        else if (x->type == J_STR && str_eq(k, "kind")) put_text(w, w->version != 40 && str_eq(x->str, "group") ? "X-ADDRESSBOOKSERVER-KIND" : "KIND", "", x->str, "");
        else if (x->type == J_STR && str_eq(k, "language")) put_text(w, "LANGUAGE", "", x->str, "");
        else if (x->type == J_STR && str_eq(k, "prodId")) put_text(w, "PRODID", "", x->str, "");
        else if (x->type == J_STR && *x->str && (str_eq(k, "created") || str_eq(k, "updated"))) { Buf b = {0}; if (put_time(x->str, false, &b)) put(w, *k == 'c' ? "CREATED" : "REV", b.p); buf_free(&b); }
        else if (x->type == J_OBJ && str_eq(k, "keywords")) {
            Buf b = {0};
            for (const Json *e = x->child; e; e = e->next) if (str_eq(e->key, "favorite")) put(w, "X-FAVORITE", json_bool(x, "favorite", false) ? "true" : "false"); else if (*e->key) { if (b.n) buf_ch(&b, ','); add_escaped(w, e->key, &b); }
            if (b.n) { // and that they are words of his card, for another program writes its groups so
                put(w, "CATEGORIES", b.p);
                b.n = 0, json_write(x, &b);
                put_text(w, "JSPROP;JSPTR=keywords", "", b.p, "");
            }
            buf_free(&b);
        } else if (x->type == J_OBJ && str_eq(k, "relatedTo")) for (const Json *e = x->child; e; e = e->next) {
            Buf b = {0};
            buf_str(&b, "RELATED");
            bool any = false;
            const Json *is = json_get(e, "relation");
            for (const Json *r = is && is->type == J_OBJ ? is->child : NULL; r; r = r->next) if (*r->key && !r->key[strspn(r->key, "abcdefghijklmnopqrstuvwxyz-")]) buf_fmt(&b, "%s%s", any ? "," : ";TYPE=", r->key), any = true;
            buf_str(&b, strchr(e->key, ':') && !strchr(e->key, ' ') ? ";VALUE=uri" : ";VALUE=text");
            put_text(w, b.p, "", e->key, "");
            buf_free(&b);
        }
    }
    Whole *d = whole_new();
    LineReader r = {lines.p, lines.p + lines.n};
    CardLine l = {0};
    while (ics_line_next(&r, &l)) whole_line(d, &l);
    ics_line_free(&l);
    whole_done(d);
    buf_str(&way, "");
    put_rest(w, d->card, card, &way);
    whole_free(d);
    bool more = parts; // a card with none of both words in it would be read as that of any program: its keywords would become groups, and its lines a note
    for (const Json *x = card->child; x; x = x->next) more |= !theirs(x->key) && !str_eq(x->key, "name") && !str_eq(x->key, "kind");
    if (more && !strstr(lines.p, ";PROP-ID=") && !strstr(lines.p, ";JSPTR=")) buf_str(&lines, "JSPROP;JSPTR=version:\"1.0\"\r\n");
    w->out = out;
    buf_add(out, lines.p, lines.n);
    buf_free(&lines), buf_free(&way);
}
static Json *card_read(Arena *a, const Contact *k, int version) { // NULL: there are only the fields. Without what its server alone can use: a picture that is not in it cannot be had by anybody else
    Json *j = k->card && version != 21 ? json_parse(a, k->card, strlen(k->card)) : NULL, *media = json_get(j, "media");
    for (Json **f = media && media->type == J_OBJ ? &media->child : NULL; f && *f;) {
        bool there = false;
        for (Json **x = (*f)->type == J_OBJ ? &(*f)->child : NULL; x && *x;) if (str_eq((*x)->key, "blobId")) *x = (*x)->next, there = true; else x = &(*x)->next;
        if (!there || json_str(*f, "uri")) f = &(*f)->next; else if (!(*f = (*f)->next) && f == &media->child) media->type = J_NULL;
    }
    return j && j->type == J_OBJ && !str_eq(json_str(j, "@type"), VCARD_BESIDE) ? j : NULL;
}
void vcard_write_with(const Contact *const *c, int n, int version, PhotoFn photo, Buf *out) {
    Writer w = {.out = out, .photo = photo, .version = version == 21 || version == 40 ? version : 30};
    if (!out->p) buf_add(out, "", 0);
    Vec(Known) ids = {0}, uids = {0}; // for the members of groups
    Vec(char *) uid = {0};
    Arena arena = {0};
    bool groups = false;
    for (int i = 0; i < n; i++) vec_push(&ids, ((Known){(u64)c[i]->id, i})), groups |= c[i]->is_group;
    for (int i = 0; i < n && groups; i++) {
        char own[64];
        arena_reset(&arena);
        const char *s = json_str(card_read(&arena, c[i], w.version), "uid");
        if (!s || !*s) uid_of(c[i], own), s = own;
        vec_push(&uid, xstrdup(s)), vec_push(&uids, ((Known){hash_str(bare_uid(s)), i}));
    }
    if (ids.n) qsort(ids.v, (size_t)ids.n, sizeof *ids.v, by_hash);
    if (uids.n) qsort(uids.v, (size_t)uids.n, sizeof *uids.v, by_hash);
    for (int i = 0; i < n; i++) {
        const Contact *k = c[i];
        const char *name = k->name && *k->name ? k->name : k->company && *k->company ? k->company : k->emails.n ? k->emails.v[0].value : "Unknown", *member = w.version == 40 ? "MEMBER" : "X-ADDRESSBOOKSERVER-MEMBER";
        char made[64];
        arena_reset(&arena);
        const Json *card = card_read(&arena, k, w.version), *in = json_get(card, "members");
        const char *is = json_str(card, "uid");
        if (!is || !*is) uid_of(k, made), is = made;
        w.groups = 0;
        buf_fmt(out, "BEGIN:VCARD\r\nVERSION:%s\r\n", w.version == 21 ? "2.1" : w.version == 40 ? "4.0" : "3.0");
        put_text(&w, "UID", "", w.version == 40 ? is : bare_uid(is), "");
        if (card) put_photo(&w, k->photo), put_whole(&w, card, name);
        else {
            if (k->is_group) put(&w, w.version == 40 ? "KIND" : "X-ADDRESSBOOKSERVER-KIND", "group");
            put_text(&w, "FN", "", name, "");
            put_name(&w, "N", name);
            put_text(&w, "NICKNAME", "", k->nickname, "");
            put_text(&w, "ORG", "", k->company, "");
            put_text(&w, "TITLE", "", k->title, "");
            put_fields(&w, k->emails.v, k->emails.n, "EMAIL", "", "");
            put_fields(&w, k->phones.v, k->phones.n, "TEL", "", "");
            put_fields(&w, k->addresses.v, k->addresses.n, "ADR", ";;", ";;;;"); // the lines as they are: which is the town is not known
            put_fields(&w, k->links.v, k->links.n, "URL", "", "");
            int b = k->birthday, y = b / 10000, m = b / 100 % 100, d = b % 100;
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                char t[32];
                if (w.version == 40 && !y) snprintf(t, sizeof t, "--%02d%02d", m, d);
                else snprintf(t, sizeof t, w.version == 40 ? "%04d%02d%02d" : "%04d-%02d-%02d", y ? y : 1604, m, d);
                put(&w, y || w.version == 40 ? "BDAY" : "BDAY;X-APPLE-OMIT-YEAR=1604", t);
            }
            put_text(&w, "NOTE", "", k->notes, "");
            if (k->favorite) put(&w, "X-FAVORITE", "true");
        }
        for (int g = 0; k->is_group && g < k->members.n; g++) {
            Known want = {(u64)k->members.v[g], 0}, *hit = bsearch(&want, ids.v, (size_t)ids.n, sizeof want, by_hash);
            if (hit) put_text(&w, member, "", uid.v[hit->at], "");
        }
        for (const Json *x = k->is_group && in && in->type == J_OBJ ? in->child : NULL; x; x = x->next) { // and who is not among these
            Known want = {hash_str(bare_uid(x->key)), 0};
            if (!bsearch(&want, uids.v, (size_t)uids.n, sizeof want, by_hash)) put_text(&w, member, "", x->key, "");
        }
        if (!card) put_photo(&w, k->photo);
        buf_str(out, "END:VCARD\r\n");
    }
    for (int i = 0; i < uid.n; i++) free(uid.v[i]);
    vec_free(&uid), vec_free(&uids), vec_free(&ids);
    arena_free(&arena);
}
void vcard_write_version(const Contact *const *c, int n, int version, Buf *out) { vcard_write_with(c, n, version, NULL, out); }
void vcard_write(const Contact *const *c, int n, Buf *out) { vcard_write_version(c, n, 30, out); } // the one that everybody reads
