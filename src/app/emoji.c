// Emoji: the table made searchable, the ones used lately, and the picker.
#include "app/emoji.h"
#include "app/app.h"

extern const char emoji_table[]; // emoji_table.c
extern const char emoji_ka[];    // emoji_ka.c: the same lines in Georgian, name and words

// ── The table ───────────────────────────────────────────────────
typedef struct { const char *name; int name_n, first, n; } Group;
static Emoji *all;
typedef struct { const char *name, *words; u16 name_n, words_n; } Georgian;
static Georgian *ka;
static int count;
static Group groups[16];
static int n_groups;

static void load(void) {
    if (all) return;
    int lines = 0;
    for (const char *p = emoji_table; *p; p++) lines += *p == '\n';
    all = xcalloc((size_t)lines + 1, sizeof *all);
    for (const char *p = emoji_table; *p;) {
        const char *end = strchr(p, '\n');
        if (*p == '=') {
            if (n_groups < COUNT(groups)) groups[n_groups++] = (Group){p + 1, (int)(end - p - 1), count, 0};
        } else {
            const char *t1 = memchr(p, '\t', (size_t)(end - p)), *t2 = t1 ? memchr(t1 + 1, '\t', (size_t)(end - t1 - 1)) : NULL;
            if (t2) {
                all[count++] = (Emoji){.s = p, .n = (u8)(t1 - p), .tone = (u8)(t1[1] - '0'), .name = t1 + 2, .name_n = (u8)(t2 - t1 - 2),
                                       .words = t2 + 1, .words_n = (u16)(end - t2 - 1), .group = (u8)(n_groups - 1)};
                groups[n_groups - 1].n++;
            }
        }
        p = end + 1;
    }
    ka = xcalloc((size_t)count + 1, sizeof *ka);
    int i = 0;
    for (const char *p = emoji_ka; *p && i < count; i++) {
        const char *end = strchr(p, '\n'), *tab = memchr(p, '\t', (size_t)(end - p));
        if (tab) ka[i] = (Georgian){p, tab + 1, (u16)(tab - p), (u16)(end - tab - 1)};
        p = end + 1;
    }
}
const char *emoji_name(int i, int *n) {
    load();
    bool georgian = lang_is_ka() && ka[i].name_n;
    *n = georgian ? ka[i].name_n : all[i].name_n;
    return georgian ? ka[i].name : all[i].name;
}
int emoji_count(void) { load(); return count; }
const Emoji *emoji_at(int i) { load(); return i >= 0 && i < count ? &all[i] : NULL; }
const char *emoji_group(int g, int *first, int *n) {
    load();
    static const char *const names[] = {"Smileys", "People", "Nature", "Food", "Travel", "Activities", "Objects", "Symbols", "Flags"};
    if (g < 0 || g >= n_groups) return "";
    *first = groups[g].first, *n = groups[g].n;
    return g < COUNT(names) ? names[g] : "";
}

// Puts the tone after the first character, or after every person
void emoji_with_tone(const Emoji *e, int tone, char out[64]) {
    int n = 0;
    const char *s = e->s, *end = s + e->n;
    bool first = true;
    while (s < end && n < 52) {
        const char *from = s;
        u32 cp = utf8_next(&s, end);
        if (tone > 0 && tone <= 5 && e->tone == 1 && !first && cp == 0xFE0F && from == e->s + utf8_after(e->s, e->n, 0)) { first = false; continue; }
        memcpy(out + n, from, (size_t)(s - from));
        n += (int)(s - from);
        if (tone > 0 && tone <= 5 && ((e->tone == 1 && first) || (e->tone == 2 && (cp == 0x1F468 || cp == 0x1F469 || cp == 0x1F9D1))))
            n += utf8_put(out + n, 0x1F3FA + (u32)tone);
        first = false;
    }
    out[n] = 0;
}

// ── Search ──────────────────────────────────────────────────────
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '_' ? ' ' : c; }
// How well a word matches: 3 the whole word, 2 its beginning, 1 inside, 0 not
static int match_words(const char *hay, int hn, const char *w, int wn, bool *at_start) {
    int best = 0;
    for (int i = 0; i + wn <= hn; i++) {
        int k = 0;
        while (k < wn && low(hay[i + k]) == low(w[k])) k++;
        if (k < wn) continue;
        bool begins = i == 0 || low(hay[i - 1]) == ' ' || hay[i - 1] == '-', ends = i + wn == hn || low(hay[i + wn]) == ' ' || hay[i + wn] == ':';
        int s = begins && ends ? 3 : begins ? 2 : wn >= ((u8)*w >= 0xE0 ? 9 : 3) ? 1 : 0; // three letters, also of three bytes each
        if (s > best) best = s, *at_start = i == 0;
    }
    return best;
}
static int recent_rank(int i);
int emoji_search(const char *words, int *out, int max) {
    load();
    int n = 0, *score = xmalloc((size_t)MAX(max, 1) * sizeof *score);
    for (int i = 0; i < count; i++) {
        int total = 0, terms = 0;
        for (const char *p = words; *p;) {
            while (*p == ' ' || *p == '_' || *p == ':') p++;
            const char *w = p;
            while (*p && *p != ' ' && *p != '_' && *p != ':') p++;
            if (p == w) break;
            terms++;
            bool s1 = false, s2 = false;
            int a = match_words(all[i].name, all[i].name_n, w, (int)(p - w), &s1), b = match_words(all[i].words, all[i].words_n, w, (int)(p - w), &s2);
            // The first extra word is the short name people type
            int in_name = a ? a * 20 + (s1 ? 12 : 0) + (all[i].name_n == p - w ? 25 : 0) : 0, in_words = b ? b * 18 + (s2 ? 22 : 0) : 0;
            int s = MAX(in_name, in_words) + MIN(in_name, in_words) / 4;
            if ((u8)*w >= 0xE0) { // Georgian, whatever the program speaks.
                s1 = s2 = false;
                a = ka[i].name_n ? match_words(ka[i].name, ka[i].name_n, w, (int)(p - w), &s1) : 0, b = ka[i].words_n ? match_words(ka[i].words, ka[i].words_n, w, (int)(p - w), &s2) : 0;
                in_name = a ? a * 20 + (s1 ? 12 : 0) + (ka[i].name_n == p - w ? 25 : 0) : 0, in_words = b ? b * 18 + (s2 ? 22 : 0) : 0;
                s = MAX(s, MAX(in_name, in_words) + MIN(in_name, in_words) / 4);
            }
            if (!s) { total = 0; break; }
            total += s;
        }
        if (!total || !terms) continue;
        total = total * 16 - all[i].name_n / 3 - (all[i].group == 8 ? 60 : 0) + (all[i].group == 0 ? 120 : 0) + (recent_rank(i) >= 0 ? 90 : 0);
        int at = n;
        while (at > 0 && score[at - 1] < total) at--;
        if (at >= max) continue;
        if (n < max) n++;
        memmove(out + at + 1, out + at, (size_t)(n - at - 1) * sizeof *out);
        memmove(score + at + 1, score + at, (size_t)(n - at - 1) * sizeof *score);
        out[at] = i, score[at] = total;
    }
    free(score);
    return n;
}
int emoji_exact(const char *w) {
    load();
    int wn = (int)strlen(w);
    if (!wn) return -1;
    for (int i = 0; i < count; i++) {
        int k = 0;
        while (k < wn && k < all[i].name_n && low(all[i].name[k]) == low(w[k])) k++;
        if (k == wn && k == all[i].name_n) return i;
        if (ka[i].name_n == wn && !memcmp(ka[i].name, w, (size_t)wn)) return i;
    }
    bool known = false;
    for (int i = 0; i < count && !known; i++) { // the short names come first among the words, one or two of them: "+1 thumbsup"
        const char *p = all[i].words, *end = p + all[i].words_n;
        for (int word = 0; word < 2 && p < end && !known; word++) {
            int n = 0, k = 0;
            while (p + n < end && p[n] != ' ') n++;
            while (k < wn && k < n && low(p[k]) == low(w[k])) k++;
            known = k == wn && k == n;
            p += n + (p + n < end);
        }
    }
    int first; // several have it: the one that the list under the caret shows first
    return known && emoji_search(w, &first, 1) ? first : -1;
}

// What can be typed for it between two colons, and means this one and no other; "" if there is nothing
const char *emoji_short(int e) {
    static char out[64];
    static int of = -1;
    if (e == of) return out; // the picker asks for every frame, and it takes a search
    of = e;
    const char *p = all[e].words, *end = p + all[e].words_n;
    for (int word = 0; word < 3; word++) { // one of the first two words, or the English name
        bool name = word == 2;
        int n = name ? all[e].name_n : (int)strcspn(p, " \n");
        if (!name) n = MIN(n, (int)(end - p));
        if (n > 1 && n < 40) {
            snprintf(out, sizeof out, "%.*s", n, name ? all[e].name : p);
            bool plain = true;
            for (char *c = out; *c; c++) { if (*c == ' ') *c = '_'; plain &= (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("_+-", *c); }
            if (plain && emoji_exact(out) == e) return out;
        }
        if (!name) p += n + (p + n < end);
    }
    out[0] = 0;
    return out;
}

// ── Used lately, and the tone, in a small file ──────────────────
enum { RECENT = 24 };
static int recent[RECENT], n_recent, tone_now;
static bool recent_loaded;
static const void *recent_in; // the demo has its own
static const char *recent_path(void) {
    static char p[1100];
    snprintf(p, sizeof p, "%s/emoji", dir_data());
    return p;
}
static void recent_load(void) {
    if (recent_loaded && recent_in == dirs_here()) return;
    recent_loaded = true, recent_in = dirs_here();
    n_recent = tone_now = 0;
    load();
    Buf b = {0};
    if (read_file(recent_path(), &b)) {
        char *save, *line = strtok_r(b.p, "\n", &save);
        if (line) tone_now = CLAMP(atoi(line), 0, 5);
        while ((line = strtok_r(NULL, "\n", &save)) && n_recent < RECENT)
            for (int i = 0; i < count; i++) if ((int)strlen(line) == all[i].n && !memcmp(line, all[i].s, all[i].n)) { recent[n_recent++] = i; break; }
    }
    buf_free(&b);
}
static void recent_save(void) {
    Buf b = {0};
    buf_fmt(&b, "%d\n", tone_now);
    for (int i = 0; i < n_recent; i++) { buf_add(&b, all[recent[i]].s, all[recent[i]].n); buf_ch(&b, '\n'); }
    make_dirs(dir_data());
    write_file(recent_path(), b.p, b.n, 0600);
    buf_free(&b);
}
static int recent_rank(int i) {
    recent_load();
    for (int k = 0; k < n_recent; k++) if (recent[k] == i) return k;
    return -1;
}
void emoji_used(int i) {
    int at = recent_rank(i);
    if (at < 0) at = n_recent < RECENT ? n_recent++ : RECENT - 1;
    memmove(recent + 1, recent, (size_t)at * sizeof *recent);
    recent[0] = i;
    recent_save();
}
int emoji_recent(int *out, int max) {
    recent_load();
    int n = MIN(n_recent, max);
    memcpy(out, recent, (size_t)n * sizeof *out);
    return n;
}
int emoji_tone(void) { recent_load(); return tone_now; }
void emoji_set_tone(int t) { recent_load(); tone_now = CLAMP(t, 0, 5); recent_save(); }

// ── The picker ──────────────────────────────────────────────────
enum { COLS = 8, CELL = 38, PICK_W = COLS * CELL + 24, PICK_H = 372, HEAD = 26 };
static struct { Buf search; int at; int hovered; int tones_for; float want; } pk = {.at = -1, .hovered = -1, .tones_for = -1};

void emoji_open(UI *ui, Id id, Rect anchor) {
    buf_free(&pk.search);
    buf_str(&pk.search, "");
    pk.at = 0, pk.hovered = -1, pk.tones_for = -1;
    ui_popup_open(ui, id, anchor);
    ui_focus(ui, ui_id(ui, "emoji-search"));
}

static void draw_emoji(UI *ui, Rect r, int i, int tone) {
    char s[64];
    emoji_with_tone(&all[i], tone, s);
    TextStyle st = ui_type(ui, T_BODY);
    st.size = 24;
    float w = text_width_l(ui->d, st, s, -1);
    dl_text(ui->d, st, r.x + (r.w - w) / 2, r.y + r.h / 2 + 8.5f, ui->t->text, s, (int)strlen(s));
}

bool emoji_picker(UI *ui, Id id, char out[64], bool *more) {
    Rect b;
    bool chosen = false;
    if (more) *more = false;
    if (!ui_popup_is_open(ui, id)) return false;
    load();
    recent_load();
    const float line = ui_line(ui, 18), foot_h = 8 + 2 * line; // the name, and how it is typed
    if (!ui_popup_begin(ui, id, PICK_W, PICK_H - 44 + foot_h, &b)) return false;
    const Theme *t = ui->t;

    // What is shown, as one list of cells with headings
    static int hits[240];
    int n_hits = 0, lately[COLS * 2], n_lately = 0;
    bool searching = pk.search.n > 0;
    if (searching) n_hits = emoji_search(pk.search.p, hits, COUNT(hits));
    else n_lately = emoji_recent(lately, COUNT(lately));
    int total = searching ? n_hits : n_lately + count;

    // Keys go to the grid first; what is typed goes to the field. At the hand Enter and Tab mean the hand
    bool at_tone = ui_has_focus(ui, ui_id(ui, "emoji-tone"));
    for (int i = 0; i < 6; i++) at_tone |= ui_has_focus(ui, ui_id(ui, "emoji-tone-%d", i));
    int step = 0;
    if (ui_key(ui, KEY_DOWN, 0)) step = COLS;
    else if (ui_key(ui, KEY_UP, 0)) step = -COLS;
    else if (pk.search.n == 0 && ui_key(ui, KEY_RIGHT, 0)) step = 1;
    else if (pk.search.n == 0 && ui_key(ui, KEY_LEFT, 0)) step = -1;
    else if (searching && !at_tone && ui_key(ui, KEY_TAB, 0)) step = 1;
    else if (searching && !at_tone && ui_key(ui, KEY_TAB, MOD_SHIFT)) step = -1;
    if (step && total) pk.at = CLAMP(pk.at + step, 0, total - 1);
    bool enter = !at_tone && ui_key(ui, KEY_ENTER, 0), enter_more = !enter && ui_key(ui, KEY_ENTER, MOD_SHIFT);

    Rect head = {b.x + 12, b.y + 12, b.w - 24 - 36, 32};
    Id field = ui_id(ui, "emoji-search");
    int typed = ui_field(ui, field, head, &pk.search, (FieldOpt){.placeholder = tr("Search emoji"), .icon = IC_SEARCH, .type = T_BODY});
    if (typed & FIELD_CHANGED) {
        pk.at = 0;
        *ui_scroll_offset(ui, ui_id(ui, "emoji-grid")) = 0;
    }

    // The tone: one hand, which opens to six
    static bool tones;
    static const char *const tone_names[] = {"No skin tone", "Light skin", "Medium-light skin", "Medium skin", "Medium-dark skin", "Dark skin"};
    int hand = emoji_exact("wave");
    Rect tr_ = {b.x + b.w - 12 - 32, head.y, 32, 32};
    if (hand >= 0) {
        Id tid = ui_id(ui, "emoji-tone");
        if (ui_hit(ui, tid, tr_).clicked) tones = !tones;
        if (ui_hover(ui, tid, tr_) || tones) dl_rect(ui->d, tr_, t->hover, 6);
        draw_emoji(ui, tr_, hand, tone_now);
        if (ui_focus_visible(ui, tid)) ui_focus_ring(ui, tr_, 6);
        ui_tooltip(ui, tid, tr_, tr("Skin tone"));
        ui_access(ui, tid, tr_, "button", tr("Skin tone"), tr(tone_names[tone_now]));
    }
    Rect grid = {b.x, head.y + 44, b.w, b.h - 56 - foot_h};
    if (tones && hand >= 0) {
        Rect strip = {b.x + 12, head.y + 40, b.w - 24, 40};
        float cw = strip.w / 6;
        for (int i = 0; i < 6; i++) {
            Rect c = {strip.x + cw * (float)i, strip.y, cw, 40};
            Id tid = ui_id(ui, "emoji-tone-%d", i);
            Hit h = ui_hit(ui, tid, c);
            if (h.hover || i == tone_now) dl_rect(ui->d, inset(c, 2, 1), i == tone_now ? t->accent_soft : t->hover, 6);
            draw_emoji(ui, c, hand, i);
            if (ui_focus_visible(ui, tid)) ui_focus_ring(ui, inset(c, 2, 1), 6);
            ui_access(ui, tid, c, "button", tr(tone_names[i]), NULL);
            if (h.clicked) { emoji_set_tone(i); tones = false; ui_focus(ui, field); }
        }
        cut_top(&grid, 40);
    }

    // The grid, only what is in view
    float heights[12] = {0}, y = 0;
    int firsts[12], ns[12], secs = 0;
    const char *titles[12];
    if (searching) titles[secs] = NULL, firsts[secs] = 0, ns[secs++] = n_hits;
    else {
        if (n_lately) titles[secs] = tr("Recent"), firsts[secs] = 0, ns[secs++] = n_lately;
        for (int g = 0; g < n_groups; g++) {
            int f = 0, n = 0;
            titles[secs] = tr(emoji_group(g, &f, &n));
            firsts[secs] = n_lately + f, ns[secs++] = n;
        }
    }
    for (int s = 0; s < secs; s++) y += heights[s] = (titles[s] ? HEAD : 0) + (float)((ns[s] + COLS - 1) / COLS) * CELL + (titles[s] ? 8 : 0);
    Id sid = ui_id(ui, "emoji-grid");
    if (searching && !n_hits) {
        ui_text(ui, (Rect){grid.x + 24, grid.y + 40, grid.w - 48, 20}, T_BODY, t->text2, 0, tr("No emoji by that name"));
        ui_text(ui, (Rect){grid.x + 24, grid.y + 62, grid.w - 48, 20}, T_SMALL, t->text3, 0, tr("Try another word, like “happy”."));
    } else {
        Scroll sc = ui_scroll_begin(ui, sid, grid, y + 8);
        float top = grid.y - *sc.offset;
        y = 0;
        pk.hovered = -1;
        for (int s = 0; s < secs; s++, y += heights[s - 1]) {
            if (top + y + heights[s] < grid.y || top + y > grid.y + grid.h) {
                if (!(step && pk.at >= firsts[s] && pk.at < firsts[s] + ns[s])) continue;
            }
            float cy = y;
            if (titles[s]) {
                ui_text(ui, (Rect){grid.x + 16, top + cy, grid.w - 32, HEAD - 2}, T_TINY, t->text2, -1, titles[s]);
                cy += HEAD;
            }
            for (int k = 0; k < ns[s]; k++) {
                Rect c = {grid.x + 12 + (float)(k % COLS) * CELL, top + cy + (float)(k / COLS) * CELL, CELL, CELL};
                int slot = firsts[s] + k, e = searching ? hits[k] : slot < n_lately ? lately[slot] : slot - n_lately;
                if (step && slot == pk.at) ui_scroll_to(ui, sid, c.y - top - HEAD, CELL + HEAD);
                if (c.y + CELL < grid.y || c.y > grid.y + grid.h) continue;
                Id cid_ = ui_id(ui, "emoji-%d", slot);
                Hit h = ui_hit(ui, cid_, c);
                bool on = slot == pk.at;
                if (h.hover) pk.hovered = e;
                if (h.hover || (on && (searching || pk.at > 0))) dl_rect(ui->d, inset(c, 1, 1), on ? t->accent_soft : t->hover, 6);
                draw_emoji(ui, c, e, tone_now);
                char label[256];
                int said_n;
                const char *said = emoji_name(e, &said_n);
                snprintf(label, sizeof label, "%.*s", said_n, said);
                ui_access(ui, cid_, c, "button", label, NULL);
                if (h.clicked || (on && (enter || enter_more))) {
                    emoji_with_tone(&all[e], tone_now, out);
                    chosen = true;
                    pk.want = 0;
                    if (more) *more = enter_more || (ui->mods & MOD_SHIFT);
                    emoji_used(e);
                }
            }
        }
        ui_scroll_end(ui, &sc);
    }

    // The name of the one that is meant
    Rect foot = {b.x, b.y + b.h - foot_h, b.w, foot_h};
    dl_rect(ui->d, (Rect){foot.x, foot.y, foot.w, 1}, t->line, 0);
    int e = pk.hovered;
    if (e < 0 && pk.at >= 0 && pk.at < total) e = searching ? hits[pk.at] : pk.at < n_lately ? lately[pk.at] : pk.at - n_lately;
    if (e >= 0 && total) {
        draw_emoji(ui, (Rect){foot.x + 12, foot.y + (foot_h - 32) / 2, 32, 32}, e, tone_now);
        int n;
        const char *name = emoji_name(e, &n);
        const char *typed_ = emoji_short(e);
        dl_label(ui->d, ui_type(ui, T_SMALL), (Rect){foot.x + 52, foot.y + (*typed_ ? 5 : 0), foot.w - 64, *typed_ ? line : foot.h}, -1, *typed_ ? t->text : t->text2, name, n);
        if (*typed_) ui_text(ui, (Rect){foot.x + 52, foot.y + 4 + line, foot.w - 64, line - 1}, T_SMALL, t->text2, -1, arena_printf(&ui->frame, ":%s:", typed_));
    }
    ui_popup_end(ui);
    if ((chosen && !(more && *more)) || typed & FIELD_ESC) ui_popup_close(ui, id);
    return chosen;
}
