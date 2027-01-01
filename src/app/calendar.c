// The planner: which period is open, the bar above it, the small month and the
// calendars beside it, and what the keys do. The pages are drawn in
// calendar_grid.c, calendar_month.c and calendar_agenda.c.
#include "app/calendar.h"
#include "app/compose.h" // uri_list_paths
#include "app/shell.h"
#include "pim/pim.h"
#include "sys/a11y.h"
#include "sys/sys.h"
#include <math.h>
#include <time.h>

CalView cal;
Hold hold;
#define TURN_TIME 0.2

// ── Periods ─────────────────────────────────────────────────────
void cal_setup(void) {
    if (cal.ready) return;
    cal.ready = true;
    cal.day = today();
    cal.week_days = 7;
    const char *v = setting_get("calendar.view");
    static const char *const names[] = {"day", "week", "month", "agenda"};
    cal.mode = CAL_WEEK;
    for (int i = 0; i < 4; i++) if (v && str_eq(v, names[i])) cal.mode = (CalMode)i;
    v = setting_get("calendar.hour");
    cal.hour_h = v ? CLAMP((float)atof(v), 32, 128) : 52;
    v = setting_get("calendar.zone2");
    snprintf(cal.zone2, sizeof cal.zone2, "%s", v ? v : "");
    grid_scroll_to(-1);
}
void cal_period(Day d, CalMode mode, Day *first, Day *last) {
    switch (mode) {
    case CAL_DAY: *first = *last = d; return;
    case CAL_WEEK:
        if (cal.week_days == 7) *first = week_first(d, cfg.week_monday);
        else *first = d - ((d % cal.week_days) + cal.week_days) % cal.week_days;
        *last = *first + cal.week_days - 1;
        return;
    case CAL_MONTH: *first = month_first(d); *last = day_add_months(*first, 1) - 1; return;
    case CAL_AGENDA: *first = d; *last = d + 89; return;
    }
}
Day cal_next_period(Day d, CalMode mode, int n) {
    switch (mode) {
    case CAL_DAY: return d + n;
    case CAL_WEEK: return d + n * cal.week_days;
    case CAL_MONTH: return day_add_months(d, n);
    case CAL_AGENDA: return d + n * 7;
    }
    return d;
}
void cal_go(Day d, CalMode mode) {
    cal_setup();
    d = CLAMP(d, day_make(1900, 1, 1), day_make(2200, 12, 31));
    Day a, b, c, e;
    cal_period(cal.day, cal.mode, &a, &b);
    cal_period(d, mode, &c, &e);
    if (mode == cal.mode && (a == c || mode == CAL_AGENDA)) { cal.day = d; if (app.ui) ui_repaint(app.ui); return; }
    if (app.ui && !cfg.reduce_motion) {
        cal.turned = app.ui->now;
        cal.from_day = cal.day;
        cal.from_mode = cal.mode;
        cal.turn = mode != cal.mode ? 0 : c > a ? 1 : -1;
        cal.turn_from = (float)cal.turn;
    }
    if (mode != cal.mode) {
        static const char *const names[] = {"day", "week", "month", "agenda"};
        setting_set("calendar.view", names[mode]);
    }
    cal.pan = 0;
    cal.across = false;
    cal.day = d;
    cal.mode = mode;
    if (app.ui) ui_repaint(app.ui);
}
static float page_size; // a page as it was drawn last, in pixels
int cal_pages(float size, Page out[2]) {
    page_size = size;
    out[0] = (Page){cal.day, 0};
    if (cal.turned > 0 && cal.turn && cal.from_mode == cal.mode) {
        float p = ui_ease((float)CLAMP((app.ui->now - cal.turned) / TURN_TIME, 0, 1));
        out[0].shift = cal.turn_from * (1 - p);
        out[1] = (Page){cal.from_day, out[0].shift - (float)cal.turn};
        return 2;
    }
    if (cal.pan != 0 && size > 0) {
        out[0].shift = cal.pan / size;
        int side = cal.pan > 0 ? -1 : 1;
        out[1] = (Page){cal_next_period(cal.day, cal.mode, side), out[0].shift + (float)side};
        return 2;
    }
    return 1;
}
// The fingers let go of a page: on to the next, or back
static void pan_end(bool turns) { // turns: it was the fingers that let go
    float size = MAX(page_size, 1);
    float far = MIN(size * .18f, 96); // as far as in the letters
    int dir = !turns ? 0 : cal.pan < -far ? 1 : cal.pan > far ? -1 : 0;
    float at = cal.pan / size;
    if (dir) {
        cal_go(cal_next_period(cal.day, cal.mode, dir), cal.mode);
        cal.turn_from = (float)dir + at;
    } else if (!cfg.reduce_motion) {
        cal.turned = app.ui->now;
        cal.from_mode = cal.mode;
        cal.turn = at > 0 ? 1 : -1; // the neighbour goes back where it came from
        cal.from_day = cal_next_period(cal.day, cal.mode, -cal.turn);
        cal.turn_from = at;
    }
    cal.pan = 0;
    cal.across = true;
}
// A wheel that goes sideways has no fingers that could be lifted: each step turns a page
static bool wheel_step(UI *ui) {
    int n;
    const Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) if (e[i].type == EV_SCROLL && !e[i].smooth) return true;
    return false;
}
static void turn_view(UI *ui, Rect r) {
    if (cal.turned > 0) {
        if (ui->now - cal.turned >= TURN_TIME) cal.turned = 0;
        ui_repaint(ui);
    }
    if (cal.mode == CAL_AGENDA || hold.kind) return;
    // The wheel is asked for first: of two over the same place the later one gets the sideways movement
    float wx = 0, wy = 0;
    bool wheel = cal.mode == CAL_MONTH && ui_wheel(ui, rect(r.x, r.y, r.w, month_height(r)), &wx, &wy);
    PanEnd end;
    float dx = ui_pan_x(ui, ID("cal-pan"), r, &end); // over 0: towards what lies at the right
    if (dx != 0 && cal.turned == 0) {
        if (wheel_step(ui)) cal_go(cal_next_period(cal.day, cal.mode, dx > 0 ? 1 : -1), cal.mode);
        else cal.pan = CLAMP(cal.pan - dx, -r.w * .9f, r.w * .9f), cal.across = true;
    }
    if (end && cal.pan != 0) pan_end(end == PAN_LIFTED);
    if (wheel) {
        static float sum;
        static double last;
        if (ui->now - last > .4) sum = 0;
        last = ui->now;
        sum += wy;
        if (fabsf(sum) > 40 && cal.turned == 0) {
            cal_go(day_add_months(cal.day, sum > 0 ? 1 : -1), CAL_MONTH);
            sum = 0;
        }
    }
}

// ── Pens ────────────────────────────────────────────────────────
static u32 calendar_color(const CalEvent *e) {
    Calendar *c = cal_get(e->calendar);
    return c && c->color ? c->color : 0;
}
Color cal_tint(u32 color) { return ink_tint(color, app.ui->t->dark); }
Color cal_wash(const CalEvent *e, float strength) { return ink_wash(calendar_color(e), app.ui->t->sheet, app.ui->t->dark, strength); }
Color cal_pen(const CalEvent *e, float strength) {
    // Remembered: the same few colours are asked for in every row
    static struct { u32 key; Color ground, pen; } memo[32];
    const Theme *t = app.ui->t;
    u32 key = calendar_color(e) | 1u << 24;
    Color ground = cal_wash(e, strength);
    u32 h = key * 2654435761u ^ ground * 40503u;
    int slot = (int)(h >> 16 & 31);
    if (memo[slot].key != key || memo[slot].ground != ground) memo[slot].key = key, memo[slot].ground = ground, memo[slot].pen = ink_on(key, ground, t->text, t->dark);
    return memo[slot].pen;
}
EventLook event_look(const Item *it) {
    const CalEvent *e = it->e;
    const int says = event_says(e, it->says);
    if (e->cancelled || says == 2) return LOOK_DECLINED;
    if (says == 3) return LOOK_MAYBE;
    return says == 0 && event_me(e) && event_invited(e) ? LOOK_WAITING : LOOK_NORMAL; // my own meetings carry no answer of mine
}
const char *event_title(const CalEvent *e) { return e->title && *e->title ? e->title : tr("No title"); }
const char *event_place(const CalEvent *e) {
    if (!e->place || !*e->place) return NULL;
    return str_istarts(e->place, "https://") || str_istarts(e->place, "http://") ? tr("Online") : e->place;
}
TextStyle medium(UI *ui, Type t) {
    TextStyle st = ui_type(ui, t);
    st.weight = 500;
    return st;
}
void heading_text(UI *ui, Rect r, const char *s) {
    ui_text(ui, r, T_HEAD, ui->t->text, -1, s);
    ui_access(ui, ID("heading"), r, "heading", s, NULL);
}
void label_struck(UI *ui, TextStyle st, Rect r, Color c, const char *s, bool struck) {
    if (r.w <= 0) return;
    float w = dl_label(ui->d, st, r, -1, c, s, (int)strlen(s));
    if (struck) dl_line(ui->d, r.x, r.y + r.h / 2 + .5f, r.x + MIN(w, r.w), r.y + r.h / 2 + .5f, 1, c);
}

// ── Events, ready to draw ───────────────────────────────────────
static int item_cmp(const void *x, const void *y) { // a whole day begins with the day here, not with that of Greenwich
    const Item *a = x, *b = y;
    if (a->span.first != b->span.first) return a->span.first < b->span.first ? -1 : 1;
    if (a->span.all_day != b->span.all_day) return a->span.all_day ? -1 : 1;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->end != b->end) return a->end > b->end ? -1 : 1; // the longer one first
    return (a->e->id > b->e->id) - (a->e->id < b->e->id);
}
int items_between(Day first, Day last, Item **out) {
    Arena *a = &app.ui->frame;
    const Occurrence *occ;
    int n = cal_range_all(((i64)first - 1) * 86400, ((i64)last + 2) * 86400, &occ), k = 0;
    Item *v = arena_alloc(a, (size_t)(n + 2) * sizeof *v);
    for (int i = 0; i < n; i++) {
        CalEvent *e = event_get(occ[i].event);
        if (!e) continue;
        Span s = span_of(occ[i].start, occ[i].end, e->all_day, NULL);
        if (s.last < first || s.first > last) continue;
        v[k++] = (Item){e, occ[i].start, occ[i].end, s, cal_tint(calendar_color(e)), occ[i].says};
    }
    const CalEvent *p = cal.asked_only ? cal.asked : NULL;
    const Span ps = p ? span_of(p->start, p->end, p->all_day, NULL) : (Span){0};
    if (p && ps.first <= last && ps.last >= first) v[k++] = (Item){(CalEvent *)p, p->start, p->end, ps, cal_tint(calendar_color(p))};
    if (k > 1) qsort(v, (size_t)k, sizeof *v, item_cmp);
    *out = v;
    return k;
}
static struct { Day day; int n, met; } left_out[512]; // by day
int items_left(Day d) { const int i = (int)((u32)d % COUNT(left_out)); return left_out[i].day == d ? left_out[i].n : 0; }
void items_left_say(UI *ui, Id id, Rect r, Day d, int align) {
    if (!items_left(d)) return;
    const char *more = arena_printf(&ui->frame, tr("%d more"), items_left(d));
    ui_text(ui, r, T_SMALL, ui->t->text2, align, more);
    ui_access(ui, id, r, "label", more, NULL);
}
int items_left_met(Day d) { return items_left(d) ? left_out[(u32)d % COUNT(left_out)].met : 0; }
int items_drawn(Day first, Day last, Item **out) {
    enum { MOST = 600 }; // of one day, whatever page it stands on: the arrows go to the same ones that are drawn
    const int all = items_between(first, last, out);
    Item *v = *out;
    int k = 0, of_day = 0;
    for (Day d = first; d <= last && d < first + COUNT(left_out); d++) left_out[(u32)d % COUNT(left_out)] = (typeof(*left_out)){d, 0, 0};
    for (int i = 0; i < all; i++) {
        of_day = i && v[i].span.first == v[i - 1].span.first ? of_day + 1 : 0;
        const Day d = MAX(v[i].span.first, first);
        if (of_day < MOST || v[i].e == cal.asked || cal_is_chosen(&v[i])) v[k++] = v[i];
        else if (d < first + COUNT(left_out)) left_out[(u32)d % COUNT(left_out)].n++, left_out[(u32)d % COUNT(left_out)].met += event_look(&v[i]) != LOOK_DECLINED;
    }
    return k;
}
bool cal_in_strip(const Item *it) { return it->span.all_day || it->end - it->start >= 86400; }
bool cal_can_edit(const CalEvent *e) {
    Calendar *c = cal_get(e->calendar);
    return c && !c->readonly;
}
void cal_choose(const Item *it) {
    cal.event = it ? it->e->id : 0;
    cal.occurrence = it ? it->start : 0;
}
void cal_set_text(Buf *b, const char *s) {
    b->n = 0;
    buf_str(b, s ? s : "");
    if (b->p) b->p[b->n] = 0;
}
void cal_drawn(const Item *it, Rect r) { if (cal_is_chosen(it)) cal.chosen_at = r; }
bool cal_is_chosen(const Item *it) { return cal.event == it->e->id && cal.occurrence == it->start; }

// ── Held by the pointer ─────────────────────────────────────────
static bool given_up; // by Esc, and the button is still down
void hold_cancel(void) {
    hold = (Hold){0};
    given_up = true;
}
static void hold_new_press(UI *ui) {
    int n;
    const Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) if (e[i].type == EV_BUTTON && e[i].button == BTN_LEFT) given_up = false;
}
void hold_begin(HoldKind kind, const Item *it, Span s, Day day, int minute) {
    if (given_up) return;
    hold = (Hold){.kind = kind, .event = it ? it->e->id : 0, .occurrence = it ? it->start : 0, .was = s, .now = s, .grab_day = day, .grab_minute = minute};
    if (it) cal_choose(it);
}
bool hold_released(UI *ui) {
    int n;
    Event *e = hold.kind && !hold.parked ? ui_events(ui, &n) : NULL;
    for (int i = 0; e && i < n; i++) if (e[i].type == EV_BUTTON && e[i].button == BTN_LEFT && !e[i].down) return true;
    return false;
}
bool hold_item(const Item *it) { return hold.kind > HOLD_NEW && hold.event == it->e->id && hold.occurrence == it->start; }
void hold_end(Rect anchor) {
    Hold h = hold;
    hold = (Hold){0};
    if (h.kind == HOLD_NEW) { if (h.moved) cal_quick_open(anchor, &h.now); return; }
    CalEvent *e = event_get(h.event);
    if (!e || !h.moved || !memcmp(&h.was, &h.now, sizeof h.was)) return;
    cal_move(e, h.occurrence, h.now);
    if (cal_asking()) hold = h, hold.parked = true;
}
void item_hit(const Item *it, const Hit *h, Rect r) {
    if (cal.asked_only && it->e == cal.asked) return; // its card stands in the letter
    if (h->clicked) cal_open_card(it, r);
    if (h->double_clicked && cal_can_edit(it->e)) {
        ui_popup_close(app.ui, fixed_id("event-card"));
        CalEvent *copy = event_copy(it->e);
        event_editor_open(copy, it->start, it->end);
        event_free(copy);
    }
    if (h->right_clicked) cal_menu(it);
}

// ── Today, stamped ──────────────────────────────────────────────
void today_ring(UI *ui, float cx, float cy, float radius, bool waves) {
    Color c = ui->t->text;
    dl_arc(ui->d, cx, cy, radius, 1.5f, 0, 1, c);
    if (!waves) return;
    // The wavy bars of a cancelling machine, running off the ring
    for (int k = -1; k <= 1; k++) {
        float y = cy + (float)k * radius * .42f, x0 = cx + sqrtf(MAX(0, radius * radius - (y - cy) * (y - cy))) + 2;
        float len = radius * 1.35f, px = x0, py = y;
        for (int i = 1; i <= 24; i++) {
            float x = x0 + len * (float)i / 24, yy = y + sinf((float)i / 24 * 6.2832f * 1.5f) * radius * .09f;
            dl_line(ui->d, px, py, x, yy, 1.2f, with_alpha(c, .75f));
            px = x, py = yy;
        }
    }
}

void mini_month_focus(UI *ui, Id id, Day d) {
    ui_push_id(ui, id);
    ui_focus(ui, ID("d%d", d));
    ui_pop_id(ui);
}
// ── The small month ─────────────────────────────────────────────
Day mini_month(UI *ui, Id id, float x, float y, Day *shows, Day picked, Day band_first, Day band_last, bool marks) {
    const Theme *t = ui->t;
    int year, month;
    Day out = INT32_MIN, now = today(), first = month_first(*shows), grid = week_first(first, cfg.week_monday);
    float cw = (float)MINI_W / 7, rh = 26;
    day_split(first, &year, &month, NULL);
    ui_push_id(ui, id);
    // Alone it is one stop for Tab, too, and there the arrows go from day to day
    Day at = INT32_MIN;
    for (Day d = grid; d < grid + 42 && !marks; d++) if (ui_has_focus(ui, ID("d%d", d))) at = d;
    if (at != INT32_MIN) {
        const int by = ui_key(ui, KEY_LEFT, 0) ? -1 : ui_key(ui, KEY_RIGHT, 0) ? 1 : ui_key(ui, KEY_UP, 0) ? -7 : ui_key(ui, KEY_DOWN, 0) ? 7 : 0;
        if (by) {
            ui_focus(ui, ID("d%d", at += by));
            if (at < grid || at >= grid + 42) *shows = at, first = month_first(at), grid = week_first(first, cfg.week_monday), day_split(first, &year, &month, NULL);
        }
    } else at = picked >= grid && picked < grid + 42 ? picked : first;
    ui_textf(ui, rect(x + 10, y, MINI_W - 72, 28), T_BODY_MED, t->text, -1, "%s %d", month_name(month), year);
    if (ui_icon_button(ui, ID("prev"), rect(x + MINI_W - 56, y, 28, 28), IC_CHEVRON_LEFT, tr("Previous month"), BTN_SMALL)) *shows = day_add_months(first, -1);
    if (ui_icon_button(ui, ID("next"), rect(x + MINI_W - 28, y, 28, 28), IC_CHEVRON_RIGHT, tr("Next month"), BTN_SMALL)) *shows = day_add_months(first, 1);
    y += 32;
    for (int i = 0; i < 7; i++) {
        const char *w = weekday_short(day_weekday(grid + i)), *p = w;
        utf8_next(&p, w + strlen(w));
        if (lang_is_ka()) utf8_next(&p, w + strlen(w)); // one Georgian letter says too little
        ui_text(ui, rect(x + (float)i * cw, y, cw, 20), T_TINY, t->text3, 0, arena_strndup(&ui->frame, w, (size_t)(p - w)));
    }
    y += 22;
    bool busy[42] = {0};
    if (marks) {
        Item *it;
        int n = items_drawn(grid, grid + 41, &it);
        for (int i = 0; i < n; i++)
            for (Day d = MAX(it[i].span.first, grid); d <= MIN(it[i].span.last, grid + 41); d++) busy[d - grid] |= event_look(&it[i]) != LOOK_DECLINED;
    }
    for (int row = 0; row < 6; row++) {
        Day a = MAX(band_first, grid + row * 7), b = MIN(band_last, grid + row * 7 + 6);
        if (a <= b) {
            float x0 = x + (float)(a - grid - row * 7) * cw, x1 = x + (float)(b - grid - row * 7 + 1) * cw;
            dl_rect(ui->d, rect(x0, y + (float)row * rh, x1 - x0, rh - 2), t->select, 6);
        }
        for (int i = 0; i < 7; i++) {
            Day d = grid + row * 7 + i;
            int dom, m;
            day_split(d, NULL, &m, &dom);
            Rect c = rect(x + (float)i * cw, y + (float)row * rh, cw, rh - 2);
            Hit h = ui_hit(ui, ID("d%d", d), c);
            if (h.clicked) out = d;
            if (d == picked && !(a <= d && d <= b)) dl_rect(ui->d, c, t->select, 6);
            else if (h.hover) dl_rect(ui->d, c, t->hover, 6);
            // One stop for Tab, not 42: beside the planner its arrow keys go from day to day already
            if (d == (marks ? picked : at) && ui_focus_visible(ui, ID("d%d", d))) ui_focus_ring(ui, c, 6);
            Color ink = m != month ? t->text3 : d == now ? t->text : busy[row * 7 + i] || !marks ? t->text : t->text2;
            TextStyle st = d == now || d == picked ? medium(ui, T_SMALL) : ui_type(ui, T_SMALL);
            dl_label(ui->d, st, c, 0, ink, arena_printf(&ui->frame, "%d", dom), dom > 9 ? 2 : 1);
            if (d == now) today_ring(ui, c.x + c.w / 2, c.y + c.h / 2, 11.5f, false);
            else if (busy[row * 7 + i]) dl_circle(ui->d, c.x + c.w / 2, c.y + c.h - 2.5f, 1.25f, m == month ? t->text2 : t->text3);
            char name[96];
            day_text_long(name, sizeof name, d);
            ui_access(ui, ID("d%d", d), c, "button", name, d == picked ? "selected" : NULL);
        }
    }
    ui_pop_id(ui);
    return out;
}

// ── The calendars beside it ─────────────────────────────────────
static struct {
    Day shows, shown_for;       // the small month follows the page
    int menu_cal;               // whose menu is open
    int naming; Buf name; bool naming_started; // calendar being renamed, -1: a new one
    bool ask_delete; int doomed;
    int importing;
} side = {.shown_for = INT32_MIN};

const u32 cal_inks[8] = {0xC8385A, 0x2C5F93, 0x23806B, 0xB9791F, 0x7B4A8E, 0x50677F, 0xA94F35, 0x5E7A32};
static const char *const ink_names[] = {"Carmine", "Prussian blue", "Viridian", "Ochre", "Plum", "Slate", "Brick", "Moss"};

static void calendar_store(int id, const char *name, u32 color, int visible) {
    Calendar *c = id > 0 ? cal_get(id) : NULL;
    Calendar n = c ? *c : (Calendar){.visible = true, .account = account_count() ? account_at(0)->id : 0};
    if (name) n.name = (char *)name;
    if (color) n.color = color | 0xff000000u;
    if (visible >= 0) n.visible = visible;
    n.id = MAX(id, 0);
    cal_save(&n);
}
static void exported(void *user, bool ok, const char *err) {
    (void)user;
    if (!app.ui) return;
    if (ok) ui_toast(app.ui, tr("Calendar exported"), NULL, NULL, NULL);
    else ui_toast(app.ui, err[0] ? err : tr("The file could not be written. Choose another folder."), NULL, NULL, NULL);
}
static void export_to(const char *path, void *user) { if (path) cal_export((int)(intptr_t)user, path, exported, NULL), saving_watch(); }
static void import_read(char **paths, int n, void *user) {
    char err[256] = "";
    int good = 0, fresh = 0, newer = 0, known = 0;
    if (user && !cal_get((int)(intptr_t)user)) { shell_error(tr("The calendar that this file was for is no longer here.")); return; }
    const char *before = act_last();
    act_group_begin();
    Buf bad = {0};
    for (int i = 0; i < n; i++) {
        *err = 0;
        if (cal_import(paths[i], (int)(intptr_t)user ? (int)(intptr_t)user : files_calendar(), err)) good++, cal_brought(&fresh, &newer, &known);
        else file_not_in(&bad, n, paths[i], err[0] ? err : tr("This is not a calendar file. Choose one that ends in .ics."));
    }
    char said[300];
    events_said(fresh, newer, known, said, sizeof said);
    act_group_end(said);
    if (!app.ui) { buf_free(&bad); return; }
    if (good && app.view == VIEW_MAIL && beside_shown()) beside_imported(); // dropped there, and there it is seen
    else if (good) calendar_imported();
    if (act_last() != before) toast_undo(); else if (good) ui_toast(app.ui, said, NULL, NULL, NULL); // all of them were here, and there is nothing to take back
    if (bad.n) { if (good) shell_error(bad.p); else ui_toast(app.ui, bad.p, NULL, NULL, NULL); }
    buf_free(&bad);
}

static void import_from(char **paths, int n, void *user) { if (files_given(n)) files_read(paths, n, import_read, user); }

static const char *cal_named(const Calendar *c) { // for the settings: by a name that is still its own after a restart, and beside the calendars of another account
    static char name[700];
    const Account *a = account_get(c->account);
    snprintf(name, sizeof name, "%.300s %.300s", a ? a->email : "", c->jid ? c->jid : c->name);
    return name;
}
enum { CM_RENAME = 1, CM_SHARE, CM_ONLY, CM_ALL, CM_DEFAULT, CM_IMPORT, CM_EXPORT, CM_DELETE, CM_INK = 100 };
static void calendar_menu(UI *ui) {
    Calendar *c = cal_get(side.menu_cal);
    if (!c) return;
    MenuItem items[24] = {0};
    int n = 0, first_ink;
    bool ro = c->readonly;
    items[n++] = (MenuItem){.label = tr("Rename"), .icon = IC_COMPOSE, .id = CM_RENAME, .disabled = ro};
    int ink_at = n;
    items[n++] = (MenuItem){.label = tr("Colour"), .icon = IC_PALETTE};
    if (may_share(SHARE_CALENDAR, c->id)) items[n++] = (MenuItem){.label = tr("Share"), .icon = IC_PEOPLE, .id = CM_SHARE};
    items[n++] = (MenuItem){.label = tr("Show only this one"), .icon = IC_EYE, .id = CM_ONLY};
    items[n++] = (MenuItem){.label = tr("Show all"), .id = CM_ALL};
    if (c->id != cal_default() && !ro) items[n++] = (MenuItem){.label = tr("New events go here"), .icon = IC_CHECK, .id = CM_DEFAULT};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = tr("Import a file"), .icon = IC_DOWNLOAD, .id = CM_IMPORT, .disabled = ro};
    items[n++] = (MenuItem){.label = tr("Export as a file"), .icon = IC_UPLOAD, .id = CM_EXPORT};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = tr("Delete"), .icon = IC_TRASH, .id = CM_DELETE, .danger = true, .disabled = ro || cal_count() < 2};
    first_ink = n;
    for (int i = 0; i < COUNT(cal_inks); i++)
        items[n + i] = (MenuItem){.label = tr(ink_names[i]), .id = CM_INK + i, .dot = cal_tint(cal_inks[i]), .checked = (c->color & 0xffffff) == cal_inks[i]};
    items[ink_at].submenu = first_ink;
    items[ink_at].submenu_n = COUNT(cal_inks);
    int got = ui_menu(ui, fixed_id("calendar-menu"), items, n, false);
    int id = c->id;
    if (got >= CM_INK) calendar_store(id, NULL, cal_inks[got - CM_INK], -1);
    switch (got) {
    case CM_RENAME: side.naming = id; side.naming_started = false; cal_set_text(&side.name, c->name); break;
    case CM_SHARE: share_open(SHARE_CALENDAR, id); break;
    case CM_ONLY: case CM_ALL: {
        int ids[256], k = 0;
        for (int i = 0; i < cal_count() && k < COUNT(ids); i++) ids[k++] = cal_at(i)->id;
        for (int i = 0; i < k; i++) calendar_store(ids[i], NULL, 0, got == CM_ALL || ids[i] == id);
        break;
    }
    case CM_DEFAULT: setting_set("calendar.default", cal_named(c)); break;
    case CM_IMPORT: portal_open_files(true, import_from, (void *)(intptr_t)id); break;
    case CM_EXPORT: portal_save_file(arena_printf(&ui->frame, "%s.ics", c->name), export_to, (void *)(intptr_t)id); break;
    case CM_DELETE: side.doomed = id; side.ask_delete = true; break;
    }
}
// The calendars have come in whatever order the accounts were loaded in, so they are gone through by account: else the second account would write the next event, and invite, after one start and not after another
const char *cal_nowhere(void) { return calendars_kept() ? tr("Add a calendar first. The ones you have are read-only.") : tr("Your mail server keeps no calendars."); }
int cal_default(void) {
    const char *want = setting_get("calendar.default");
    int first = 0, own = 0, named = 0;
    for (int pass = 0; pass < 2; pass++) // what others share comes after one's own: its guests hear of nothing
        for (int k = 0; k < account_count(); k++) {
            const Account *a = account_at(k);
            for (int i = 0; !a->parent == !pass && i < cal_count(); i++) {
                const Calendar *c = cal_at(i);
                if (c->account != a->id || c->readonly) continue;
                if (want && str_eq(want, cal_named(c))) return c->id;
                if (want && !named && (str_eq(c->jid, want) || str_eq(c->name, want))) named = c->id; // written by an earlier version; two accounts often have calendars of the same id
                if (c->is_default && !own && !pass) own = c->id;
                if (!first) first = c->id;
            }
        }
    return named ? named : own ? own : first;
}

static void name_kept(void) { if (side.name.n) calendar_store(side.naming, side.name.p, side.naming < 0 ? cal_inks[cal_count() % COUNT(cal_inks)] : 0, -1); }
void calendar_names_leave(void) {
    if (side.naming) name_kept();
    side.naming = 0;
}
static float name_field(UI *ui, float x, float y, float w) {
    Id id = ID("calendar-name");
    if (!side.naming_started) { ui_focus(ui, id); side.naming_started = true; }
    int got = ui_field(ui, id, rect(x, y, w, 32), &side.name, (FieldOpt){.placeholder = tr("Name of the calendar"), .select_all_on_focus = true});
    if (got & (FIELD_ENTER | FIELD_BLUR)) name_kept();
    if (got & (FIELD_ENTER | FIELD_BLUR | FIELD_ESC)) side.naming = 0;
    return 36;
}
static void calendar_row(UI *ui, Calendar *c, Rect r) {
    const Theme *t = ui->t;
    Id id = ID("cal-row%d", c->id);
    Hit h = ui_hit(ui, id, r);
    Color ink = cal_tint(c->color);
    if (h.hover) dl_rect(ui->d, r, t->hover, 6);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
    // A swatch of its ink: filled while its events are on the page
    Rect box = rect(r.x + 13, r.y + r.h / 2 - 7, 14, 14);
    if (c->visible) {
        dl_rect(ui->d, box, ink, 4);
        dl_icon(ui->d, IC_CHECK, box.x + 1, box.y + 1, 12, t->desk);
    } else dl_border(ui->d, box, ink, 4, 1.5f);
    float room = r.w - 40 - (h.hover ? 34 : 24) - (c->shared ? 20 : 0);
    ui_text(ui, rect(r.x + 40, r.y, room, r.h), T_BODY, c->visible ? t->text : t->text2, -1, c->name);
    if (text_width_l(ui->d, ui_type(ui, T_BODY), c->name, (int)strlen(c->name)) > room) ui_tooltip(ui, id, r, c->name);
    ui_access(ui, id, r, "checkbox", c->name, c->visible ? "on" : "off");
    if (c->shared) shared_sign(r.x + r.w - 21 - (h.hover ? 18 : 0), r.y + r.h / 2 - 7), ui_access_hint(ui, id, tr("Shared with others"));
    bool open = side.menu_cal == c->id && ui_menu_is_open(ui, fixed_id("calendar-menu"));
    if (h.hover || open) {
        Rect more = rect(r.x + r.w - 30, r.y + 2, 28, r.h - 4);
        if (ui_icon_button(ui, ID("cal-more%d", c->id), more, IC_MORE, tr("Calendar options"), BTN_SMALL)) {
            side.menu_cal = c->id;
            ui_menu_open_rect(ui, fixed_id("calendar-menu"), more);
            return;
        }
    } else if (c->readonly) dl_icon(ui->d, IC_LOCK, r.x + r.w - 20, r.y + r.h / 2 - 6, 12, t->text3);
    if (h.right_clicked) {
        side.menu_cal = c->id;
        ui_menu_open(ui, fixed_id("calendar-menu"), ui->mx, ui->my);
    }
    if (h.clicked) calendar_store(c->id, NULL, 0, !c->visible);
}
static float side_height(void) { return MINI_H + 16 + 28 + (float)(cal_count() + (side.naming < 0) + 1) * 32 + (float)account_count() * 28 + 24; }
void calendar_sidebar(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    cal_setup();
    if (side.shown_for != cal.day) side.shown_for = side.shows = cal.day;
    Scroll s = ui_scroll_begin(ui, ID("cal-side"), r, side_height());
    float x = r.x + 8, w = r.w - 16, y = r.y - *s.offset + 4;
    Day a, b;
    cal_period(cal.day, cal.mode, &a, &b);
    if (cal.mode == CAL_AGENDA || cal.mode == CAL_MONTH) a = b = cal.day;
    Day got = mini_month(ui, ID("cal-mini"), r.x + roundf((r.w - MINI_W) / 2), y, &side.shows, cal.day, a, b, true);
    if (got != INT32_MIN) cal_go(got, cal.mode);
    y += MINI_H + 20;
    int accounts = 0;
    for (int i = 0; i < cal_count(); i++) accounts += i == 0 || cal_at(i)->account != cal_at(i - 1)->account;
    for (int i = 0; i < cal_count(); i++) {
        Calendar *c = cal_at(i);
        if (accounts > 1 && (i == 0 || c->account != cal_at(i - 1)->account)) {
            Account *acc = account_get(c->account);
            const char *who = acc ? acc->name && *acc->name ? acc->name : acc->email : "";
            if (acc && acc->parent) who = arena_printf(&ui->frame, tr("Shared by %s"), sharer_name(acc)); // as in the mail
            ui_text(ui, rect(x + 12, y, w - 24, 28), T_SMALL, t->text2, -1, who);
            ui_access(ui, ID("cal-account%d", c->account), rect(x + 12, y, w - 24, 28), "label", who, NULL);
            y += 28;
        }
        if (side.naming == c->id) y += name_field(ui, x, y, w);
        else calendar_row(ui, c, rect(x, y, w, 32)), y += 32;
    }
    if (side.naming < 0) y += name_field(ui, x, y, w);
    else if (!calendars_kept()) {
        const char *none = tr("Your mail server keeps no calendars.");
        const Rect at = rect(x + 12, y + 6, w - 24, 60);
        dl_paragraph(ui->d, ui_type(ui, T_SMALL), at, roundf(18 * ui->text_scale), 0, ui->t->text2, none, -1);
        ui_access(ui, ID("cal-none"), at, "label", none, NULL);
    }
    else if (ui_button(ui, ID("cal-add"), rect(x, y + 2, w, 32), IC_PLUS, tr("Add calendar"), BTN_QUIET | BTN_LEFT_ALIGN)) {
        side.naming = -1;
        side.naming_started = false;
        cal_set_text(&side.name, "");
    }
    ui_scroll_end(ui, &s);
    calendar_menu(ui);
}

// ── The bar ─────────────────────────────────────────────────────
static void period_title(char *big, int bn, char *small, int sn, bool brief) {
    Day a, b;
    int y0, m0, y1, m1, d0, d1;
    cal_period(cal.day, cal.mode, &a, &b);
    if (cal.mode == CAL_AGENDA) b = a;
    day_split(a, &y0, &m0, &d0);
    day_split(b, &y1, &m1, &d1);
    small[0] = 0;
    if (cal.mode == CAL_DAY) {
        snprintf(big, (size_t)bn, "%d %s", d0, brief ? month_short(m0) : month_name(m0));
        snprintf(small, (size_t)sn, "%d", y0);
    } else if (cal.mode == CAL_WEEK) {
        if (m0 == m1) snprintf(big, (size_t)bn, tr("%d to %d %s"), d0, d1, brief ? month_short(m0) : month_name(m0));
        else snprintf(big, (size_t)bn, tr("%d %s to %d %s"), d0, month_short(m0), d1, month_short(m1));
        snprintf(small, (size_t)sn, "%d", y1);
    } else {
        snprintf(big, (size_t)bn, "%s", brief ? month_short(m0) : month_name(m0));
        snprintf(small, (size_t)sn, "%d", y0);
    }
}
static float week_title_width(UI *ui, TextStyle st) { // the widest that a week may need, so that the bar looks the same in every week
    float w = 0;
    for (int m = 1; m <= 12; m++) {
        char s[96];
        snprintf(s, sizeof s, tr("%d %s to %d %s"), 28, month_short(m), 4, month_short(m % 12 + 1));
        w = MAX(w, text_width_l(ui->d, st, s, (int)strlen(s)));
    }
    return w;
}
static void bar_view(UI *ui, Rect r) {
    const Theme *t = ui->t;
    static const char *const modes[] = {"Day", "Week", "Month", "Agenda"};
    static const char *const keys[] = {"d", "w", "m", "a"};
    float cy = r.y + (BAR_H - 32) / 2;
    Rect c = rect(r.x + 16 + shell_lead(), cy, r.w - 32 - shell_lead(), 32);
    bool roomy = c.w > 700, tight = c.w < 500;

    // From the right: the one action, unless the sidebar shows it, then the ways of looking
    const char *label = tr("New event");
    if (!calendars_kept()) cal.new_at = rect(r.x + 16, r.y, 32, BAR_H);
    else if (app.sidebar_shown && shell_lead() == 0) {
        if (!ui_access_find(ui, label, "button", &cal.new_at)) cal.new_at = rect(r.x + 16, r.y, 32, BAR_H);
    } else if (roomy) {
        Rect b = cut_right(&c, ui_button_width(ui, IC_PLUS, label, BTN_PRIMARY));
        if (ui_button(ui, ID("cal-new"), b, IC_PLUS, label, BTN_PRIMARY)) cal_quick_open(b, NULL);
        ui_tooltip(ui, ID("cal-new"), b, arena_printf(&ui->frame, "%s|c", label));
        cal.new_at = b;
    } else {
        Rect b = cut_right(&c, 36);
        if (ui_button(ui, ID("cal-new"), b, IC_PLUS, NULL, BTN_PRIMARY)) cal_quick_open(b, NULL);
        ui_tooltip(ui, ID("cal-new"), b, arena_printf(&ui->frame, "%s|c", label));
        ui_access(ui, ID("cal-new"), b, "button", label, NULL);
        cal.new_at = b;
    }
    if (!app.sidebar_shown || shell_lead() > 0) cut_right(&c, 12);
    int mode = cal.mode;
    const char *names[4];
    for (int i = 0; i < 4; i++) names[i] = tr(modes[i]);
    float widest = 0; // as wide as the longest of the four needs
    for (int i = 0; i < 4; i++) widest = MAX(widest, text_width_l(ui->d, ui_type(ui, T_BODY_MED), names[i], (int)strlen(names[i])));
    float seg = CLAMP(4 * ceilf(widest + (roomy ? 24 : 18)), roomy ? 268 : 236, 420), today_w = ui_button_width(ui, IC_NONE, tr("Today"), BTN_PLAIN);
    float left = c.w - 12 - 64 - 8 - week_title_width(ui, ui_type(ui, T_TITLE)); // for the views, their gap and Today
    if (left < seg + 8 + 32) tight = true;
    bool icon = left < (tight ? 36 : seg) + 8 + today_w; // Today
    if (!tight) {
        Rect b = cut_right(&c, seg);
        if (ui_segmented(ui, ID("cal-mode"), b, names, 4, &mode)) cal_go(cal.day, (CalMode)mode);
        ui_access(ui, ID("cal-mode"), b, "tablist", tr("Day, week, month or agenda"), names[mode]);
    } else {
        Rect b = cut_right(&c, 36);
        if (ui_icon_button(ui, ID("cal-mode"), rect(b.x + 2, b.y, 32, 32), IC_TABLE, tr("Day, week, month or agenda"), 0)) ui_menu_open_rect(ui, ID("cal-modes"), b);
        MenuItem items[4];
        for (int i = 0; i < 4; i++) items[i] = (MenuItem){.label = names[i], .shortcut = keys[i], .id = i + 1, .checked = i == mode};
        int got = ui_menu(ui, ID("cal-modes"), items, 4, false);
        if (got) cal_go(cal.day, (CalMode)(got - 1));
    }
    cut_right(&c, 8);

    // From the left: where we are, and the way to the pages before and after
    char big[96], small[16];
    period_title(big, sizeof big, small, sizeof small, false);
    TextStyle st = ui_type(ui, T_TITLE);
    float base = r.y + BAR_H / 2 + st.size * .36f, tw = text_width_l(ui->d, st, big, (int)strlen(big)), sw = text_width_l(ui->d, st, small, (int)strlen(small));
    bool jump = !(icon && left < 36 + 8 + 32); // room for Today at all
    float nav = jump ? 64 + 8 + (icon ? 32 : today_w) : 64;
    if (tw > c.w - nav - 12) {
        period_title(big, sizeof big, small, sizeof small, true);
        tw = MIN(text_width_l(ui->d, st, big, (int)strlen(big)), MAX(c.w - nav - 12, 0));
    }
    bool year = tw + sw + 8 + nav + 16 < c.w;
    dl_label(ui->d, st, rect(c.x, r.y, tw + 1, BAR_H), -1, t->text, big, (int)strlen(big));
    TextStyle light = st;
    light.weight = 400;
    if (year) dl_text(ui->d, light, c.x + tw + 7, base, t->text2, small, (int)strlen(small));
    ui_access(ui, ID("cal-title"), rect(c.x, r.y, tw, BAR_H), "heading", arena_printf(&ui->frame, "%s %s", big, small), NULL);
    float x = MIN(c.x + tw + (year ? sw + 7 : 0) + 16, c.x + c.w - nav);
    static const char *const before[] = {"Previous day|left", "Previous week|left", "Previous month|pageup", "Earlier|pageup"};
    static const char *const after[] = {"Next day|right", "Next week|right", "Next month|pagedown", "Later|pagedown"};
    if (ui_icon_button(ui, ID("cal-prev"), rect(x, cy, 32, 32), IC_CHEVRON_LEFT, tr(before[mode]), 0)) cal_go(cal_next_period(cal.day, cal.mode, -1), cal.mode);
    if (ui_icon_button(ui, ID("cal-next"), rect(x + 32, cy, 32, 32), IC_CHEVRON_RIGHT, tr(after[mode]), 0)) cal_go(cal_next_period(cal.day, cal.mode, 1), cal.mode);
    if (jump) {
        Day a, b;
        cal_period(cal.day, cal.mode, &a, &b);
        bool here = today() >= a && today() <= b;
        Rect tb = rect(x + 72, cy, icon ? 32 : today_w, 32);
        if (icon ? ui_icon_button(ui, ID("cal-today"), tb, IC_CALENDAR, arena_printf(&ui->frame, "%s|t", tr("Today")), here ? BTN_QUIET : 0)
                 : ui_button(ui, ID("cal-today"), tb, IC_NONE, tr("Today"), BTN_PLAIN | (here ? BTN_QUIET : 0))) cal_go(today(), cal.mode), grid_scroll_to(-1);
        if (!icon) ui_tooltip(ui, ID("cal-today"), tb, arena_printf(&ui->frame, "%s|t", tr("Go to today")));
    }
}

// ── Keys ────────────────────────────────────────────────────────
static bool find_chosen(Item *out) {
    Item *it;
    Day d = day_of(cal.occurrence, NULL, NULL);
    int n = cal.event ? items_drawn(d - 1, d + 1, &it) : 0;
    for (int i = 0; i < n; i++) if (cal_is_chosen(&it[i])) { *out = it[i]; return true; }
    return false;
}
// Up and down through the events of the page
static bool step_event(int dir) {
    if (cal.mode == CAL_AGENDA) return agenda_step(dir);
    Item *it;
    int all = items_drawn(cal.day, cal.day, &it), n = 0, at = -1;
    for (int i = 0; i < all; i++) if (!cal.asked_only || it[i].e != cal.asked) it[n++] = it[i];
    for (int i = 0; i < n; i++) if (cal_is_chosen(&it[i])) at = i;
    if (!n) return false;
    at = at < 0 ? dir > 0 ? 0 : n - 1 : CLAMP(at + dir, 0, n - 1);
    cal_choose(&it[at]);
    if (!cal_in_strip(&it[at])) grid_scroll_to(it[at].span.first < cal.day ? 0 : it[at].span.from);
    return true;
}
void cal_keys(UI *ui) {
    if (ui_typing(ui) || letter_in_front() || app.settings_open || app.palette_open || hold.kind) return;
    const bool alone = !cal.beside; // C, J, K and the rest belong to the letters where there are any
    const CalView was = cal;
    static const char *const modes[] = {"d", "w", "m", "a"};
    for (int i = 0; i < 4 && alone; i++) if (ui_shortcut(ui, modes[i])) cal_go(cal.day, (CalMode)i);
    if (ui_shortcut(ui, "t")) cal_go(today(), cal.mode), grid_scroll_to(-1);
    if (alone && ui_shortcut(ui, "c")) cal_quick_open((Rect){0}, NULL);
    int step = 0;
    if (ui_key(ui, KEY_LEFT, 0)) step = -1;
    if (ui_key(ui, KEY_RIGHT, 0)) step = 1;
    if (step) cal_go(cal.day + step, cal.mode), cal_choose(NULL);
    step = 0;
    if (ui_key(ui, KEY_PGUP, 0) || ui_key(ui, KEY_LEFT, MOD_SHIFT) || (alone && ui_shortcut(ui, "k"))) step = -1;
    if (ui_key(ui, KEY_PGDN, 0) || ui_key(ui, KEY_RIGHT, MOD_SHIFT) || (alone && ui_shortcut(ui, "j"))) step = 1;
    if (step) cal_go(cal_next_period(cal.day, cal.mode, step), cal.mode);
    step = 0;
    if (ui_key(ui, KEY_UP, 0)) step = -1;
    if (ui_key(ui, KEY_DOWN, 0)) step = 1;
    if (step && cal.mode == CAL_MONTH) cal_go(cal.day + 7 * step, CAL_MONTH);
    else if (step) step_event(step);
    static const char *const ways[] = {"Day", "Week", "Month", "Agenda"};
    if (cal.mode != was.mode) a11y_say(tr(ways[cal.mode]), false);
    if (alone && (cal.day != was.day || cal.mode != was.mode || cal.event != was.event || cal.occurrence != was.occurrence)) ui_focus(ui, 0); // the keys are about the planner now, whatever Tab had come to
    // Esc lets go of the chosen event and stops there; the way to the letters is ctrl+1
    if ((alone || cal.event) && ui_key(ui, KEY_ESC, 0)) cal_choose(NULL);
    Item it;
    if (!find_chosen(&it)) {
        if (!alone) { // these mean an event, be it gone by now, and never the letter beside it
            ui_key(ui, KEY_DELETE, 0), ui_key(ui, KEY_BACKSPACE, 0), ui_shortcut(ui, "e");
            if (ui_key(ui, KEY_ENTER, 0)) cal_quick_open((Rect){0}, NULL);
        }
        if (cal.mode == CAL_MONTH && ui_key(ui, KEY_ENTER, 0)) cal_go(cal.day, CAL_DAY);
        return;
    }
    if (ui_shortcut(ui, "e") && cal_can_edit(it.e)) event_editor_open(it.e, it.start, it.end);
    else if (ui_key(ui, KEY_ENTER, 0)) cal_open_card(&it, (Rect){0});
    else if ((ui_key(ui, KEY_DELETE, 0) || ui_key(ui, KEY_BACKSPACE, 0)) && cal_can_edit(it.e)) cal_delete_event(it.e, it.start);
}
bool calendar_command(Cmd c) {
    Item it;
    switch (c) {
    case CMD_NEW_EVENT: if (!app.ui) return false; cal_quick_open((Rect){0}, NULL); return true;
    case CMD_NEXT: cal_go(cal_next_period(cal.day, cal.mode, 1), cal.mode); return true;
    case CMD_PREV: cal_go(cal_next_period(cal.day, cal.mode, -1), cal.mode); return true;
    case CMD_TRASH: if (app.ui && find_chosen(&it) && cal_can_edit(it.e)) cal_delete_event(it.e, it.start); return true;
    case CMD_OPEN: if (app.ui && find_chosen(&it)) cal_open_card(&it, (Rect){0}); return true;
    default: return false;
    }
}
void calendar_show(i64 when) {
    Day d = when > 200000 || when < -200000 ? day_of(when, NULL, NULL) : (Day)when;
    cal_setup();
    app.view = VIEW_CALENDAR;
    cal_go(d, cal.mode == CAL_MONTH ? CAL_WEEK : cal.mode);
    if (when > 200000) {
        int minute;
        day_of(when, NULL, &minute);
        grid_scroll_to(minute);
    }
}
void calendar_show_event(int id, i64 start, bool all_day) {
    calendar_show(all_day ? (i64)span_of(start, start, true, NULL).first : start);
    if (event_get(id)) {
        cal.event = id;
        cal.occurrence = start;
        cal.reveal = now_s() + 1.5;
    } else cal_choose(NULL);
    if (app.ui) ui_repaint(app.ui);
}
void events_said(int fresh, int newer, int known, char *out, int n) {
    Buf b = {0};
    if (fresh) buf_fmt(&b, fresh == 1 ? tr("Imported 1 event") : tr("Imported %d events"), fresh);
    if (newer) buf_fmt(&b, fresh ? tr(", updated %d") : newer == 1 ? tr("Updated 1 event") : tr("Updated %d events"), newer);
    if (!b.n) buf_str(&b, tr("There were no new events in this file."));
    else if (known) buf_str(&b, ", "), buf_fmt(&b, known == 1 ? tr("1 was there already") : tr("%d were there already"), known);
    snprintf(out, (size_t)n, "%s", b.p);
    buf_free(&b);
}
// The first event of the file that is still to come, or else its last one
int imported_first(i64 *at) {
    const int *ids;
    int n = cal_imported(&ids), found = 0;
    i64 now = time(NULL), best = 0;
    enum { MOST = 4096 };
    Occurrence *occ = xmalloc(MOST * sizeof *occ);
    int k = cal_range(now, now + 400 * 86400, occ, MOST);
    for (int i = 0; i < n; i++) {
        const CalEvent *c = event_get(ids[i]);
        if (!c) continue;
        i64 first = c->start;
        for (int o = 0; o < k; o++) if (occ[o].event == ids[i]) { first = occ[o].start; break; }
        bool ahead = first + (c->end - c->start) > now;
        if (!best || (ahead ? best < now || first < best : best < now && first > best)) best = first, found = ids[i];
    }
    free(occ);
    *at = best;
    return best ? found : 0;
}
void calendar_imported(void) {
    i64 at;
    const CalEvent *e = event_get(imported_first(&at));
    if (e) calendar_show_event(e->id, at, e->all_day);
}
// The card of an event that was brought up opens once the page has come to rest
static void reveal(UI *ui) {
    static Rect was;
    Item it;
    if (cal.reveal <= 0) return;
    int n;
    const Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) if ((e[i].type == EV_KEY || e[i].type == EV_BUTTON) && e[i].down) { cal.reveal = 0; return; } // the person is somewhere else already
    bool still = was.x == cal.chosen_at.x && was.y == cal.chosen_at.y && cal.chosen_at.w > 0;
    was = cal.chosen_at;
    ui_repaint(ui);
    if (now_s() < cal.reveal && (!still || cal.turned > 0)) return;
    if (find_chosen(&it) && still) cal_open_card(&it, cal.chosen_at);
    cal.reveal = 0;
    was = (Rect){0};
}

// ── A calendar goes ─────────────────────────────────────────────
static void delete_view(UI *ui) {
    if (!side.ask_delete) return;
    const Calendar *c = cal_get(side.doomed);
    if (!c) { side.ask_delete = false; return; }
    int guests, organisers;
    cal_delete_hears(c->id, &guests, &organisers);
    const char *title = tr("Delete this calendar?"), *text = arena_printf(&ui->frame, tr("“%s” and all events in it will be deleted, on the server too. Export it first if you may need them."), c->name);
    if (!guests && !organisers) {
        if (ui_confirm(ui, ID("cal-delete"), &side.ask_delete, title, text, tr("Delete calendar"), true) == 1) cal_delete(c->id, false);
        return;
    }
    // Somebody waits for us, or for word from us: how many it is about, and whether they are told
    if (guests) text = arena_printf(&ui->frame, "%s\n\n%s %s", text, arena_printf(&ui->frame, tr("Coming meetings with guests: %d."), guests), tr("If you tell them, the guests get a letter that it is cancelled."));
    if (organisers) text = arena_printf(&ui->frame, "%s\n\n%s %s", text, arena_printf(&ui->frame, tr("Coming meetings you said yes or maybe to: %d."), organisers), tr("If you tell them, the organisers get a letter that you are not coming."));
    const Choice v[] = {{ID("cal-delete-no"), tr("Cancel"), 0}, {ID("cal-delete-quiet"), tr("Delete without telling them"), BTN_DANGER}, {ID("cal-delete-tell"), tr("Delete and tell them"), BTN_PRIMARY | BTN_DANGER}};
    const float w = MIN(MAX(440, 48 + ui_answers_width(ui, v, 3)), ui->w - 32), in = w - 48, lh = ui_line(ui, 19), bh = ui_line(ui, 36);
    const float hh = dl_paragraph(NULL, ui_type(ui, T_HEAD), rect(0, 0, in, 0), ui_line(ui, 22), 0, 0, title, -1), th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, in, 0), lh, 0, 0, text, -1), ah = ui_answers_height(ui, v, 3, in, bh);
    int said = -1;
    Rect b;
    if (ui_modal_begin(ui, ID("cal-delete-ask"), &side.ask_delete, w, 24 + hh + 8 + th + 16 + ah + 24, &b)) {
        Rect r = inset(b, 24, 24), head = cut_top(&r, hh);
        dl_paragraph(ui->d, ui_type(ui, T_HEAD), head, ui_line(ui, 22), 0, ui->t->text, title, -1);
        ui_access(ui, ID("cal-delete-title"), head, "heading", title, NULL);
        cut_top(&r, 8);
        Rect words = cut_top(&r, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), words, lh, 0, ui->t->text2, text, -1);
        ui_access(ui, ID("cal-delete-text"), words, "label", text, NULL);
        said = ui_answers(ui, v, 3, cut_bottom(&r, ah), bh);
        ui_modal_end(ui);
    }
    if (said < 0) return;
    side.ask_delete = false;
    if (said) cal_delete(c->id, said == 2);
}

// ── The view ────────────────────────────────────────────────────
void cal_take_files(UI *ui, Rect over, Rect frame, float radius) { // a calendar file dropped onto the planner
    size_t n;
    if (ui_dragging(ui, "emails")) return;
    if (ui_drag_over(ui, over, "text/uri-list")) ui_frame(ui, frame, radius, 2);
    const char *uris = ui_drop(ui, over, "text/uri-list", &n);
    if (!uris) return;
    char **paths;
    const int k = uri_list_paths(uris, n, &paths);
    import_from(paths, k, NULL);
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
}
void cal_planner(UI *ui, Rect r, float radius) {
    hold_new_press(ui);
    if (cal.day >= today() - 1 && cal.day <= today() + 40) ui_repaint_in(ui, 60 - fmod((double)time(NULL), 60) + .05); // the line of now moves on
    if (hold.parked && !cal_asking()) hold = (Hold){0};
    turn_view(ui, r);
    ui_push_clip(ui, r, radius);
    const bool fades = cal.turned > 0 && cal.turn == 0;
    if (fades) dl_push_alpha(ui->d, ui_ease((float)CLAMP((ui->now - cal.turned) / TURN_TIME, 0, 1)));
    if (cal.mode == CAL_MONTH) month_view(r);
    else if (cal.mode == CAL_AGENDA) agenda_view(r);
    else grid_view(r);
    if (fades) dl_pop_alpha(ui->d);
    ui_pop_clip(ui);
}
void view_calendar(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    cal_setup();
    dl_rect(ui->d, r, t->desk, 0);
    cal.week_days = r.w < 560 ? 3 : 7;
    cal_keys(ui);
    Rect whole = r, bar = cut_top(&r, BAR_H);
    bar_view(ui, bar);
    // The planner lies on the desk like an open letter does
    float edge = whole.w < 620 ? 0 : 16;
    r = rect(r.x + edge, r.y, r.w - 2 * edge, r.h);
    r.h -= edge;
    float radius = edge > 0 ? 10 : 0;
    dl_rect(ui->d, r, t->sheet, radius);
    dl_border(ui->d, r, t->line, radius, 1);
    cal.chosen_id = cal.day_id = 0;
    cal_planner(ui, r, radius);
    ui_access_active(ui, 0, cal.event && cal.chosen_id ? cal.chosen_id : cal.day_id);
    reveal(ui);

    cal_take_files(ui, whole, inset(r, 1, 1), radius);
    delete_view(ui);
    cal_card_view();
    cal_quick_view();
    cal_change_dialogs();
}
