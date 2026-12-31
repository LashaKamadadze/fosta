// The search field: terms become chips, suggestions hang under it, results
// come as you type. app.search always holds the whole query as text.
#include "app/shell.h"
#include "sys/a11y.h"
#include <math.h>
#include <time.h>

enum { KIND_DATE = 6 }; // our own kind of suggestion, beside those of mail_suggest
static struct {
    Vec(char *) chips;   // finished terms: from:ana@x.ge
    Buf rest;            // what is still being typed
    char known[512];     // app.search as we last wrote it: different means somebody else did
    int at;              // chosen suggestion, -1: none
    bool want_focus, list_wanted, focused, shown; // shown: the list was up in the last frame
    float panel;         // the lower edge of the list
    bool all;            // Ctrl+A: the chips are marked together with the text
    float mx, my;
} se = {.at = -1};

// ── Between the text and the chips ──────────────────────────────
static size_t term_length(const char *s) { // of a finished "key:value" at s, or 0
    static const char *const keys[] = {"from:", "to:", "cc:", "subject:", "has:", "is:", "in:", "label:", "before:", "after:", "on:", "larger:", "smaller:", "filename:"};
    size_t i = *s == '-' ? 1 : 0;
    for (int k = 0; k < COUNT(keys); k++) {
        if (!str_istarts(s + i, keys[k])) continue;
        i += strlen(keys[k]);
        if (s[i] == '"') {
            const char *end = strchr(s + i + 1, '"');
            return end && end > s + i + 1 ? (size_t)(end - s) + 1 : 0;
        }
        size_t n = strcspn(s + i, " ");
        return n && s[i + n] == ' ' ? i + n : 0; // still typing until the space
    }
    return 0;
}
static void chips_clear(void) {
    for (int i = 0; i < se.chips.n; i++) free(se.chips.v[i]);
    se.chips.n = 0;
}
// Moves finished terms out of the text; true when there were any
static bool take_terms(bool all) {
    Buf left = {0};
    bool any = false;
    for (const char *s = se.rest.p ? se.rest.p : ""; *s; ) {
        while (*s == ' ' && (!left.n || left.p[left.n - 1] == ' ')) s++;
        char *padded = all && !strchr(s, ' ') ? arena_printf(&app.ui->frame, "%s ", s) : NULL; // the last word counts too
        size_t n = term_length(padded ? padded : s);
        if (n && se.chips.n < 12) {
            vec_push(&se.chips, xstrndup(s, n));
            s += n;
            any = true;
            continue;
        }
        bool quoted = false;
        while (*s && (quoted || *s != ' ')) { quoted ^= *s == '"'; buf_ch(&left, *s++); }
        if (*s == ' ') buf_ch(&left, *s++);
    }
    if (any) {
        se.rest.n = 0;
        buf_add(&se.rest, left.p ? left.p : "", left.n);
        if (!left.n && se.rest.p) se.rest.p[0] = 0;
    }
    buf_free(&left);
    return any;
}
static void read_query(void) { // from app.search
    chips_clear();
    se.rest.n = 0;
    buf_str(&se.rest, app.search);
    if (se.rest.n) buf_ch(&se.rest, ' ');
    take_terms(true);
    while (se.rest.n && se.rest.p[se.rest.n - 1] == ' ') se.rest.p[--se.rest.n] = 0;
    snprintf(se.known, sizeof se.known, "%s", app.search);
}
static void write_query(void) {
    char q[sizeof se.known] = "";
    size_t n = 0;
    for (int i = 0; i < se.chips.n && n < sizeof q - 1; i++) n += (size_t)snprintf(q + n, sizeof q - n, "%s%s", n ? " " : "", se.chips.v[i]);
    const char *rest = se.rest.p ? se.rest.p : "";
    while (*rest == ' ') rest++;
    if (*rest && n < sizeof q - 1) n += (size_t)snprintf(q + n, sizeof q - n, "%s%s", n ? " " : "", rest);
    n = MIN(n, sizeof q - 1);
    while (n && q[n - 1] == ' ') q[--n] = 0;
    snprintf(se.known, sizeof se.known, "%s", q);
    if (strcmp(q, app.search)) do_search(q);
    app.searching = true;
}

void search_open(void) {
    app.searching = true;
    se.want_focus = true;
    ui_repaint(app.ui);
}
// From the field to the results. A letter that lay open before is none of them, and the keys would mean it or the ring:
// it makes room, and comes back when the search is closed
static void to_results(void) {
    list_focus(); // also when it is empty: with no focus anywhere the suggestions, as they close, would give it back to the field
    list_edge(-1);
    if (app.thread && !shell_single() && (!app.cursor || row_thread(app.cursor) != app.thread)) app.thread = 0;
}
void search_close(void) {
    if (app.search[0]) search_remember(app.search);
    app.searching = false;
    chips_clear();
    se.rest.n = 0;
    if (se.rest.p) se.rest.p[0] = 0;
    do_search("");
    se.known[0] = 0;
    app.searching = false;
    search_home = 0;
    search_here = false;
    ui_focus(app.ui, 0);
}

// "from:ana@x.ge" as a chip says it: "From ana"
static bool day_words(const char *v, char *out, int n) { // "2026-11" is "November 2026", "2026-11-03" a day
    int y = 0, mo = 0, d = 0, used = 0;
    if (sscanf(v, "%4d-%2d-%2d%n", &y, &mo, &d, &used) == 3 && !v[used] && mo >= 1 && mo <= 12) snprintf(out, (size_t)n, "%d %s %d", d, tr_month(mo - 1, false), y);
    else if (sscanf(v, "%4d-%2d%n", &y, &mo, &used) == 2 && !v[used] && mo >= 1 && mo <= 12) snprintf(out, (size_t)n, "%s %d", tr_month(mo - 1, false), y);
    else return false;
    return true;
}
static const char *chip_text(const char *term) {
    static const struct { const char *key, *say; } says[] = {
        {"from:", "From %s"}, {"to:", "To %s"}, {"cc:", "Cc %s"}, {"subject:", "Subject has %s"}, {"in:", "In %s"}, {"label:", "Labelled %s"},
        {"before:", "Before %s"}, {"after:", "After %s"}, {"on:", "On %s"}, {"larger:", "Larger than %s"}, {"smaller:", "Smaller than %s"}, {"filename:", "File named %s"},
    };
    UI *ui = app.ui;
    bool not = *term == '-';
    if (not) term++;
    const char *value = strchr(term, ':');
    value = value ? value + 1 : term;
    char v[200];
    snprintf(v, sizeof v, "%s", *value == '"' ? value + 1 : value);
    size_t n = strlen(v);
    if (n && v[n - 1] == '"') v[n - 1] = 0;
    const char *text = NULL;
    if (str_istarts(term, "from:") || str_istarts(term, "to:") || str_istarts(term, "cc:")) {
        const char *name = strchr(v, '@') ? person_name(v, NULL) : v;
        snprintf(v, sizeof v, "%s", arena_printf(&ui->frame, "%s", name));
    }
    if (str_istarts(term, "on:") || str_istarts(term, "before:") || str_istarts(term, "after:")) {
        char day[80];
        if (day_words(v, day, sizeof day)) snprintf(v, sizeof v, "%s", day);
        if (str_istarts(term, "on:") && str_ieq(v, "yesterday")) text = tr("Yesterday");
        else if (str_istarts(term, "on:") && str_ieq(v, "today")) text = tr("Today");
        else if (str_istarts(term, "on:") && !strchr(term + 3, '.') && !(strchr(term, '-') && strchr(strchr(term, '-') + 1, '-'))) text = arena_printf(&ui->frame, tr("From %s"), v);
    }
    if (str_ieq(term, "has:attachment")) text = tr("With attachments");
    else if (str_ieq(term, "is:unread")) text = tr("Unread");
    else if (str_ieq(term, "is:starred")) text = tr("Starred");
    else if (str_ieq(term, "is:read")) text = tr("Read");
    for (int i = 0; !text && i < COUNT(says); i++) if (str_istarts(term, says[i].key)) text = arena_printf(&ui->frame, tr(says[i].say), v);
    Suggestion known[8];
    int many = text || !value[0] ? 0 : mail_suggest(term, (int)strlen(term), known, COUNT(known));
    for (int i = 0; i < many && !text; i++) // is:pinned: "Pinned to the top"
        if (!known[i].kind && str_ieq(known[i].text, term) && known[i].detail && *known[i].detail) text = arena_printf(&ui->frame, "%s", known[i].detail);
    if (!text) text = arena_printf(&ui->frame, "%s", term);
    return not ? arena_printf(&ui->frame, tr("Not: %s"), text) : text;
}

// ── Suggestions ─────────────────────────────────────────────────
static void take(const Suggestion *s) {
    char text[400];
    snprintf(text, sizeof text, "%s", s->text);
    if (s->kind == 5) { // a saved search: go there
        int id = s->id;
        for (int i = 0; !id && i < saved_count(); i++) { const char *q; int smart; if (str_eq(saved_at(i, &q, &smart), text)) id = smart; }
        search_close();
        if (id) { go_box(id); return; }
    }
    if (s->kind == KIND_DATE) { // takes the place of all that was typed: "last month" is two words
        buf_free(&se.rest);
        se.rest = (Buf){0};
        buf_fmt(&se.rest, "%s ", text);
        take_terms(false);
        write_query();
        se.list_wanted = false;
        return;
    }
    if (s->kind == 4 || s->kind == 5) {
        do_search(text);
        read_query();
        se.list_wanted = false;
        return;
    }
    // Takes the place of the word being typed
    size_t n = se.rest.n;
    bool quoted = false;
    size_t from = 0; // where it begins
    for (size_t i = 0; i < n; i++) {
        if (se.rest.p[i] == '"') quoted ^= true;
        if (se.rest.p[i] == ' ' && !quoted) from = i + 1;
    }
    while (from < n && (se.rest.p[from] == '-' || se.rest.p[from] == '(')) from++;
    char word[200];
    snprintf(word, sizeof word, "%s", n ? se.rest.p + from : "");
    const char *colon = strchr(word, ':');
    se.rest.n = from;
    if (se.rest.p) se.rest.p[from] = 0;
    if (!strchr(text, ':') && s->kind != 0) { // a bare person, mailbox or label: say what it is
        const char *key = s->kind == 1 ? "from:" : s->kind == 2 ? "in:" : "label:";
        if (colon) buf_add(&se.rest, word, (size_t)(colon - word) + 1);
        else buf_str(&se.rest, key);
        bool spaces = strchr(text, ' ') != NULL;
        buf_fmt(&se.rest, spaces ? "\"%s\"" : "%s", text);
    } else buf_str(&se.rest, text);
    if (se.rest.p[se.rest.n - 1] != ':') buf_ch(&se.rest, ' ');
    take_terms(false);
    write_query();
}
// Months, "last month", "yesterday": offered as dates while somebody types them, in the language of the interface
enum { NEAR_TODAY, NEAR_YESTERDAY, NEAR_LAST_WEEK, NEAR_THIS_MONTH, NEAR_LAST_MONTH, NEAR_LAST_YEAR, NEAR_COUNT };
static struct tm today(void) {
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    return t;
}
static int offer_near(Suggestion *out, int max, int which) {
    static const char *const names[NEAR_COUNT] = {"Today", "Yesterday", "Last week", "This month", "Last month", "Last year"};
    UI *ui = app.ui;
    struct tm t = today();
    const int year = t.tm_year + 1900, month = t.tm_mon; // from 0, so it is also the number of the last one
    const char *text = which == NEAR_TODAY ? "on:today" : which == NEAR_YESTERDAY ? "on:yesterday" : which == NEAR_LAST_WEEK ? "after:7d"
        : which == NEAR_THIS_MONTH ? arena_printf(&ui->frame, "on:%04d-%02d", year, month + 1)
        : which == NEAR_LAST_MONTH ? arena_printf(&ui->frame, "on:%04d-%02d", month ? year : year - 1, month ? month : 12)
        : arena_printf(&ui->frame, "on:%04d", year - 1);
    if (max < 1) return 0;
    *out = (Suggestion){.kind = KIND_DATE, .text = text, .detail = tr(names[which])};
    return 1;
}
static int offer_dates(const char *typed, Suggestion *out, int max) {
    UI *ui = app.ui;
    while (*typed == ' ') typed++;
    if (strlen(typed) < 3 || strchr(typed, ':')) return 0;
    struct tm t = today();
    const int year = t.tm_year + 1900, month = t.tm_mon;
    int n = 0;
    for (int i = 0; i < NEAR_COUNT && n < max; i++)
        if (offer_near(&out[n], 1, i) && str_istarts(out[n].detail, typed)) n++;
    char word[64];
    int y = 0;
    size_t k = strcspn(typed, " ");
    if (k >= sizeof word || k < 3) return n;
    snprintf(word, sizeof word, "%.*s", (int)k, typed);
    if (typed[k]) y = atoi(typed + k);
    for (int m = 0; m < 12 && n < max; m++) {
        if (!str_istarts(tr_month(m, false), word)) continue;
        int in = y >= 1900 && y <= 2100 ? y : m <= month ? year : year - 1; // the last one that has been
        out[n++] = (Suggestion){.kind = KIND_DATE, .text = arena_printf(&ui->frame, "on:%04d-%02d", in, m + 1), .detail = arena_printf(&ui->frame, tr("From %s"), arena_printf(&ui->frame, "%s %d", tr_month(m, false), in))};
    }
    return n;
}
// A whole search in words: "With attachments, from Tomasz"
static const char *query_words(const char *q) {
    UI *ui = app.ui;
    Buf b = {0};
    const bool terms = strchr(q, ':') != NULL;
    bool word_before = false;
    for (const char *p = q; *p;) {
        while (*p == ' ') p++;
        size_t n = 0;
        for (bool quoted = false; p[n] && (quoted || p[n] != ' '); n++) quoted ^= p[n] == '"';
        if (!n) break;
        char *term = arena_strndup(&ui->frame, p, n);
        bool free_word = !strchr(term, ':');
        if (b.n) buf_str(&b, free_word && word_before ? " " : ", ");
        if (terms && free_word && !word_before) buf_str(&b, "“"); // the words themselves, beside what is said about the letter
        const char *say = !free_word && *(strchr(term, ':') + 1) ? chip_text(term) : term;
        if (b.n && say != term) buf_utf8(&b, cp_lower(utf8_next(&say, say + strlen(say)))); // in the middle of the sentence
        buf_str(&b, say);
        p += n;
        const char *next = p;
        while (*next == ' ') next++;
        size_t k = strcspn(next, " ");
        if (terms && free_word && (!k || memchr(next, ':', k))) buf_str(&b, "”");
        word_before = free_word;
    }
    char *out = arena_strndup(&ui->frame, b.p ? b.p : "", b.n);
    buf_free(&b);
    return out;
}
// Everything that is offered under the field. In the empty one first what people say, then the words for those who type them
static int offers(Suggestion *s, int max) {
    const char *text = se.rest.p ? se.rest.p : "";
    if (*text) {
        int n = offer_dates(text, s, 3);
        return n + mail_suggest(text, (int)se.rest.n, s + n, MIN(max, 8) - n);
    }
    static const char *const plain[] = {"is:unread", "has:attachment", "is:starred"};
    Suggestion past[12];
    int n = 0, m = mail_suggest("", 0, past, COUNT(past));
    for (int i = 0; i < m && n < 4; i++) if (past[i].kind == 4 || past[i].kind == 5) s[n++] = past[i];
    for (int i = 0; i < COUNT(plain) && n < max; i++) s[n++] = (Suggestion){.kind = 0, .text = plain[i], .detail = ""};
    n += offer_near(s + n, max - n, NEAR_YESTERDAY), n += offer_near(s + n, max - n, NEAR_LAST_MONTH);
    for (int i = 0; i < m && n < max; i++) if (!past[i].kind && (str_starts(past[i].text, "from:") || str_starts(past[i].text, "in:"))) s[n++] = past[i];
    return n;
}
static Icon offer_icon(const Suggestion *s) {
    static const struct { const char *term; Icon icon; } terms[] = {
        {"is:unread", IC_UNREAD}, {"is:starred", IC_STAR}, {"has:attachment", IC_ATTACH}, {"filename:", IC_ATTACH}, {"from:", IC_PERSON}, {"to:", IC_PERSON}, {"cc:", IC_PERSON},
        {"in:", IC_FOLDER}, {"label:", IC_LABEL}, {"on:", IC_CALENDAR}, {"before:", IC_CALENDAR}, {"after:", IC_CALENDAR},
    };
    static const Icon kinds[] = {IC_FILTER, IC_PERSON, IC_FOLDER, IC_LABEL, IC_CLOCK, IC_SEARCH, IC_CALENDAR};
    if (s->kind) return kinds[CLAMP(s->kind, 0, KIND_DATE)];
    for (int i = 0; i < COUNT(terms); i++) if (str_istarts(s->text, terms[i].term)) return terms[i].icon;
    return strchr(s->text, ':') ? IC_FILTER : IC_SEARCH; // a word is looked for, it is no filter
}
static void suggestions(Id owner, Rect field) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Id id = ID("suggestions");
    Suggestion s[10];
    int n = se.focused && se.list_wanted ? offers(s, COUNT(s)) : 0;
    if (se.focused) ui_access_active(ui, owner, 0);
    if (!n) { ui_popup_close(ui, id); se.shown = false; return; }
    if (!se.shown) se.at = -1, se.shown = true;
    ui_popup_open(ui, id, field); // every time: it hangs under all of the field, not under the part one types in, which chips push along
    const float line = 34;
    int go = -1;
    if (se.at >= n) se.at = n - 1;
    Rect body;
    if (!ui_popup_begin(ui, id, MAX(field.w, 280), (float)n * line + 16, &body)) return;
    se.panel = field.y + field.h + 6 + (float)n * line + 16 + 8;
    bool moved = ui->mx != se.mx || ui->my != se.my;
    se.mx = ui->mx, se.my = ui->my;
    for (int i = 0; i < n; i++) {
        Rect r = rect(body.x + 8, body.y + 8 + (float)i * line, body.w - 16, line);
        Id rid = ID("suggestion %d", i);
        Hit h = ui_hit(ui, rid, r);
        if (h.hover && moved) se.at = i;
        if (h.clicked) go = i;
        if (se.at == i) dl_rect(ui->d, r, t->hover, 6);
        dl_icon(ui->d, offer_icon(&s[i]), r.x + 10, r.y + 8, 18, t->text2);
        const char *label = s[i].text, *detail = s[i].detail ? s[i].detail : "";
        if ((s[i].kind == 1 || s[i].kind == 5) && *detail) { // the name of a person or a saved search comes first
            const char *address = strchr(label, ':');
            label = detail, detail = s[i].kind == 1 && address ? address + 1 : s[i].text;
        } else if (s[i].kind == KIND_DATE) label = detail, detail = "";
        else if (s[i].kind == 4) label = query_words(label), detail = ""; // the clock says that it is an earlier one
        else if ((s[i].kind == 2 || s[i].kind == 3) && strchr(label, ':')) label = chip_text(label);
        else if (!s[i].kind && *label && label[strlen(label) - 1] != ':' && strchr(label, ':')) label = chip_text(label), detail = s[i].text;
        else if (!s[i].kind && *detail && *label && label[strlen(label) - 1] == ':') label = detail, detail = s[i].text;
        ui_access(ui, rid, r, "menuitem", label, detail);
        if (se.at == i) ui_access_active(ui, owner, rid); // the field has the keyboard, but this is what Enter takes
        float right = r.x + r.w - 10;
        if (*detail) {
            float w = MIN(text_width_l(ui->d, ui_type(ui, T_SMALL), detail, -1), r.w * .45f);
            ui_text(ui, rect(right - w - 1, r.y, w + 1, line), T_SMALL, t->text2, 1, detail);
            right -= w + 12;
        }
        ui_text(ui, rect(r.x + 38, r.y, right - r.x - 38, line), T_BODY, t->text, -1, label);
    }
    ui_popup_end(ui);
    if (go >= 0) {
        take(&s[go]);
        se.want_focus = s[go].kind < 4;
    }
}

// Ctrl+A marks all of the search; the next key takes all of it away or lets go of it. The text itself is the field's
static void whole_search(void) {
    UI *ui = app.ui;
    int n;
    const Event *e = ui_events(ui, &n);
    if (!se.focused || !se.chips.n) se.all = false;
    for (int i = 0; i < n && se.focused && se.chips.n; i++) {
        bool plain = !(e[i].mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)), away = false;
        if (e[i].type == EV_BUTTON && e[i].down) se.all = false;
        else if (e[i].type == EV_TEXT) away = se.all && e[i].text && (u8)e[i].text[0] >= ' ';
        else if (e[i].type == EV_KEY && e[i].down) {
            if (e[i].key == 'a' && e[i].mods == MOD_CTRL) se.all = true;
            else if (e[i].key == KEY_BACKSPACE || e[i].key == KEY_DELETE || (e[i].key == 'v' && e[i].mods == MOD_CTRL)) away = se.all;
            else if (!plain || e[i].key < ' ' || e[i].key >= KEY_LEFT) se.all = false; // moves on: a letter is followed by its text
        }
        if (!away) continue;
        se.all = false;
        chips_clear();
        if (e[i].type == EV_KEY && plain) { // no text need be there for the field to say that it changed
            ui_key(ui, e[i].key, 0);
            se.rest.n = 0;
            if (se.rest.p) se.rest.p[0] = 0;
            write_query();
            se.list_wanted = true;
        }
        return;
    }
}

// ── The field ───────────────────────────────────────────────────
void view_search(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Id id = ID("search field");
    if (strcmp(app.search, se.known)) read_query();
    if (se.shown && !ui_popup_is_open(ui, ID("suggestions"))) { // closed by Esc, or by a click elsewhere: on to the results
        se.shown = se.list_wanted = false;
        if (ui_has_focus(ui, id)) ui_focus(ui, 0);
    }
    if (se.want_focus) ui_focus(ui, id), se.list_wanted = true, se.at = -1;
    se.want_focus = false;
    se.focused = ui_has_focus(ui, id);
    whole_search();
    dl_rect(ui->d, r, t->hover, 6);
    if (se.focused) ui_frame(ui, r, 6, 1.5f);
    else dl_border(ui->d, r, t->line, 6, 1);
    dl_icon(ui->d, IC_SEARCH, r.x + 10, r.y + 9, 18, t->text2);
    Rect close = rect(r.x + r.w - 34, r.y + 2, 32, 32);
    float x = r.x + 36, room = close.x - x - 110; // the chips leave space to type
    int first = se.chips.n;
    for (float w = 0; first > 0; first--) {
        w += text_width_l(ui->d, ui_type(ui, T_SMALL), chip_text(se.chips.v[first - 1]), -1) + 44;
        if (w > room && first < se.chips.n) break;
    }
    if (first > 0) {
        const char *more = arena_printf(&ui->frame, "+%d", first);
        ui_text(ui, rect(x, r.y, 24, r.h), T_SMALL, t->text2, -1, more);
        x += 24;
    }
    int drop = -1, reopen = -1;
    ui_push_clip(ui, rect(x, r.y, close.x - x - 60, r.h), 0);
    for (int i = first; i < se.chips.n; i++) {
        Hit h = {0};
        bool gone = false;
        float w = ui_chip(ui, ID("term %d", i), x, r.y + 5, IC_NONE, chip_text(se.chips.v[i]), 0, true, &h, &gone);
        if (se.all) dl_rect(ui->d, rect(x - 1, r.y + 4, w + 2, r.h - 8), t->find, 6);
        x += w + 4;
        if (gone) drop = i;
        else if (h.clicked) reopen = i;
    }
    ui_pop_clip(ui);
    x = MIN(x, close.x - 60);
    if (se.focused && !se.rest.n && se.chips.n && ui_key(ui, KEY_BACKSPACE, 0)) reopen = se.chips.n - 1;
    if (drop >= 0 || reopen >= 0) { // a chip that is clicked turns back into text
        int i = MAX(drop, reopen);
        if (reopen >= 0) {
            Buf b = {0};
            buf_str(&b, se.chips.v[i]);
            if (se.rest.n) buf_ch(&b, ' '), buf_add(&b, se.rest.p, se.rest.n);
            buf_free(&se.rest);
            se.rest = b;
            se.list_wanted = true;
        }
        free(se.chips.v[i]);
        vec_del(&se.chips, i);
        write_query();
        se.want_focus = true;
    }
    if (se.focused && ui_popup_is_open(ui, ID("suggestions"))) {
        Suggestion s[10];
        int n = offers(s, COUNT(s));
        while (n && ui_key(ui, KEY_DOWN, 0)) se.at = se.at + 1 >= n ? -1 : se.at + 1;
        while (n && ui_key(ui, KEY_UP, 0)) se.at = se.at < 0 ? n - 1 : se.at - 1;
        if (se.at >= 0 && se.at < n && (ui_key(ui, KEY_ENTER, 0) || ui_key(ui, KEY_TAB, 0))) {
            bool goes_on = s[se.at].kind < 4; // a term, a person, a mailbox or a label: more may follow
            take(&s[se.at]);
            se.at = -1;
            if (!goes_on && app.query.search) to_results();
            else if (!goes_on) ui_focus(ui, 0);
        }
    } else if (se.focused && ui_key(ui, KEY_DOWN, 0)) to_results();
    int f = ui_field(ui, id, rect(x, r.y + 1, close.x - x, r.h - 2), &se.rest, (FieldOpt){.placeholder = se.chips.n ? NULL : tr("Search mail"), .borderless = true});
    ui_access(ui, id, r, "text", tr("Search mail"), se.rest.p ? se.rest.p : "");
    if (f & FIELD_CHANGED) {
        se.list_wanted = true;
        se.at = -1;
        take_terms(false);
        write_query();
    }
    if (f & FIELD_ENTER) {
        take_terms(true);
        write_query();
        if (app.search[0]) search_remember(app.search);
        se.list_wanted = false;
        to_results();
    }
    if (f & FIELD_ESC) {
        if (!app.search[0]) { search_close(); return; }
        se.list_wanted = se.focused = false;
        ui_focus(ui, 0);
    }
    if (ui_icon_button(ui, ID("search close"), close, IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close the search")), BTN_QUIET | BTN_SMALL)) { search_close(); return; }
    suggestions(id, r);
}

float search_panel(void) { return se.shown && se.rest.n ? se.panel : 0; }
static bool instead(Suggestion *s) { // the whole search is a time, or the beginning of somebody's name
    const char *text = app.search;
    if (se.chips.n || !text[0]) return false;
    if (offer_dates(text, s, 1)) return true;
    Suggestion all[8];
    int n = mail_suggest(text, (int)strlen(text), all, COUNT(all));
    for (int i = 0; i < n; i++) if (all[i].kind == 1) { *s = all[i]; return true; }
    return false;
}
bool search_instead(const char **button) {
    Suggestion s;
    if (!instead(&s)) return false;
    const char *what = s.kind == KIND_DATE ? s.detail : arena_printf(&app.ui->frame, tr("From %s"), s.detail && *s.detail ? s.detail : s.text);
    *button = arena_printf(&app.ui->frame, tr("Show letters: %s"), what);
    return true;
}
void search_take_instead(void) {
    Suggestion s;
    if (!instead(&s)) return;
    char text[400];
    if (s.kind == KIND_DATE || strchr(s.text, ':')) snprintf(text, sizeof text, "%s", s.text);
    else snprintf(text, sizeof text, strchr(s.text, ' ') ? "from:\"%s\"" : "from:%s", s.text);
    do_search(text);
    read_query();
    to_results();
}

float search_strip(Rect r, int found, bool searching) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    r.h = 36;
    float x = r.x + 20;
    int home = search_home;
    const char *names[] = {tr("All mail"), home ? box_title(home) : ""};
    for (int i = 0; i < (home && home != SMART_ALL_MAIL ? 2 : 1); i++) {
        bool on = search_here == (i == 1);
        float w = MIN(text_width_l(ui->d, ui_type(ui, T_BODY_MED), names[i], -1), 120);
        Rect tab = rect(x - 8, r.y, w + 16, r.h);
        Id id = ID("scope %d", i);
        Hit h = ui_hit(ui, id, tab);
        ui_focusable(ui, id, tab);
        ui_access(ui, id, tab, "tab", names[i], on ? "selected" : NULL);
        ui_text(ui, rect(x, r.y, w + 2, r.h - 4), on ? T_BODY_MED : T_BODY, on || h.hover ? t->text : t->text2, -1, names[i]);
        if (on) dl_rect(ui->d, rect(x, r.y + r.h - 2, w, 2), t->accent_line, 1);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(tab, 0, 4), 6);
        if (h.clicked && !on) search_here = i == 1, do_search(arena_printf(&ui->frame, "%s", app.search));
        x += w + 20;
    }
    bool kept = false;
    for (int i = 0; i < saved_count(); i++) { const char *q; int id; saved_at(i, &q, &id); kept |= str_eq(q, app.search); }
    float right = r.x + r.w - 12;
    if (!kept && found) {
        right -= 32;
        if (ui_icon_button(ui, ID("save search"), rect(right, r.y, 32, 32), IC_PLUS, tr("Keep this search in the sidebar"), 0)) {
            int smart = search_save(se.chips.n ? chip_text(se.chips.v[0]) : app.search, app.search);
            if (smart) {
                if (app.sidebar_shown && shell_lead() == 0) sidebar_name_saved(smart);
                else ui_toast(ui, tr("Kept in the sidebar, under Searches"), NULL, NULL, NULL);
            }
        }
    }
    const char *count = found == 1 ? tr("1 found") : arena_printf(&ui->frame, tr("%d found"), found);
    const char *shown = text_width_l(ui->d, ui_type(ui, T_SMALL), count, -1) < right - x - 6 ? count : arena_printf(&ui->frame, "%d", found); // the number alone where the word has no room
    if (found) ui_text(ui, rect(x, r.y, right - x - 6, r.h - 4), T_SMALL, t->text2, 1, shown);
    // Said aloud once it rests
    static u64 heard, last;
    static double since;
    u64 now = hash_str(app.search) * 31 + (u64)found;
    if (now != last || searching) last = now, since = ui->now;
    if (ui_access_wanted(ui) && now != heard) {
        if (ui->now - since < .7) ui_repaint_in(ui, .75);
        else heard = now, a11y_say(found ? count : tr("Nothing found"), false);
    }
    dl_rect(ui->d, rect(r.x, r.y + r.h - 1, r.w, 1), t->line, 0);
    return r.h;
}
float search_part(Rect r, SearchPart part) {
    UI *ui = app.ui;
    const char *say = part == PART_HERE ? tr("Only letters on this computer were searched.")
                    : part == PART_FAILED ? tr("The server could not search, so only letters on this computer were searched.")
                    : part == PART_SOME ? tr("Not every account could be searched. Of the others, only letters on this computer were.")
                    : part == PART_MOST ? tr("More than 1000 found, the newest are shown.")
                    : part == PART_LOOKED ? tr("More than 1000 letters could fit. The newest of them were looked through.")
                    : part == PART_UNSEEN ? tr("Some letters could not be loaded to look through them. They are not shown.") : NULL;
    if (!say) return 0;
    const float lh = roundf(17 * ui->text_scale), w = MAX(r.w - 32, 40);
    const Rect at = rect(r.x + 20, r.y + 8, w, dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, w, 0), lh, 0, 0, say, -1));
    dl_paragraph(ui->d, ui_type(ui, T_SMALL), at, lh, 0, ui->t->text2, say, -1);
    ui_access(ui, ID("search part"), at, "paragraph", say, NULL);
    static u64 heard;
    const u64 now = hash_str(app.search) * 31 + part;
    if (ui_access_wanted(ui) && now != heard) heard = now, a11y_say(say, false);
    return at.h + 14;
}
