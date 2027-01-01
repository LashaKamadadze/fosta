// Day and week: hours down the page, days across it, and events that can be
// drawn, moved and stretched with the pointer.
#include "app/calendar.h"
#include "pim/pim.h"
#include <math.h>
#include <time.h>

#define STEP 15          // minutes the pointer snaps to
#define TOP_PAD 10.0f    // room for the first hour's label
#define STRIP_ROW 24.0f
enum { STRIP_ROWS = 4 }; // shown before "3 more"

static struct {
    float second;       // where the times of the other zone stand
    bool letter;        // one is held over the hours: `over` is the time it would become an event at
    Span over;
} g;

void grid_scroll_to(int minute) { cal.hour_to = minute; cal.hour_wanted = true; }

// Where everything is in this frame
typedef struct {
    Rect days;      // the area of the hours, without the gutter
    float gutter;   // width at the left for the times
    float top;      // y of midnight, scrolled
    float col;      // width of a day
    int n;          // days on a page
} Geo;

static float y_of(const Geo *q, int minute) { return q->top + (float)minute / 60 * cal.hour_h; }
static int minute_at(const Geo *q, float y) { return (int)floorf((y - q->top) / cal.hour_h * 60); }
static Day day_at_x(const Geo *q, Day first, float x) { return first + CLAMP((int)floorf((x - q->days.x) / q->col), 0, q->n - 1); }

// ── One event ───────────────────────────────────────────────────
// How strong the wash is. Not answered yet: only an outline, to be filled in
static float strength_of(const Item *it, bool hot, bool past) {
    EventLook look = event_look(it->e);
    return (look == LOOK_NORMAL ? past ? .5f : 1 : look == LOOK_MAYBE ? .45f : 0) + (hot || cal_is_chosen(it) || it->e == cal.asked ? .55f : 0);
}
static void slip(UI *ui, Rect r, const Item *it, bool hot, bool lifted, bool past) {
    EventLook look = event_look(it->e);
    bool chosen = cal_is_chosen(it) || it->e == cal.asked;
    cal_drawn(it, r);
    float radius = MIN(6, r.h / 3);
    if (lifted) dl_shadow(ui->d, r, radius, 18, 6, ui->t->shadow);
    dl_rect(ui->d, r, cal_wash(it->e, strength_of(it, hot, past)), radius);
    if (look != LOOK_NORMAL) dl_border(ui->d, r, with_alpha(it->ink, look == LOOK_DECLINED ? .3f : .6f), radius, 1);
    if (chosen || lifted) dl_border(ui->d, r, it->ink, radius, 1.5f);
}
static void slip_words(UI *ui, Rect r, const Item *it, Span s, bool hot, bool past, bool live) {
    const CalEvent *e = it->e;
    bool struck = event_look(e) == LOOK_DECLINED;
    // Events that are over have less ink under them; their words stay readable
    Color pen = struck ? ui->t->text2 : cal_pen(e, strength_of(it, hot, past)), quiet = pen;
    TextStyle head = medium(ui, T_SMALL), small = ui_type(ui, T_TINY);
    char a[16], range[48];
    const char *when = range;
    clock_text(a, sizeof a, s.from);
    range_text(range, sizeof range, s.from, s.to);
    float lh = roundf(head.size * 1.3f), sh = roundf(small.size * 1.35f), pad = MIN(7, r.w * .08f);
    Rect in = rect(r.x + pad, r.y + 4, r.w - pad - 4, r.h - 6);
    const char *title = event_title(e);
    if (!live && text_width_l(ui->d, small, range, (int)strlen(range)) > in.w) when = a; // the whole or only the beginning, never a cut number
    float aw = text_width_l(ui->d, small, a, (int)strlen(a));
    dl_push_clip(ui->d, r, 4);
    if (r.h < lh + sh + 6) {
        // One line: the time follows the title while both fit
        float size = r.h < 16 ? small.size : head.size;
        TextStyle st = head;
        st.size = size;
        Rect line = rect(in.x, r.y, in.w, r.h);
        if (live) label_struck(ui, small, line, pen, when, false);
        else {
            float w = text_width_l(ui->d, st, title, (int)strlen(title));
            label_struck(ui, st, line, pen, title, struck);
            if (w + 6 + aw < in.w) label_struck(ui, small, rect(in.x + w + 6, r.y, in.w - w - 6, r.h), quiet, a, false);
        }
        dl_pop_clip(ui->d);
        return;
    }
    if (r.w > 320) {
        // Room to the side, as in the day view: when and where in one line, the guests at the right
        const char *where = event_place(e), *line = where ? arena_printf(&ui->frame, "%s, %s", when, where) : when;
        float right = r.x + r.w - 10, sth = MIN(r.h - 10, 34);
        for (int i = MIN(e->guests.n, 6) - 1; i >= 0 && e->guests.n > 1; i--) {
            Addr who = {e->guests.v[i].name, e->guests.v[i].email};
            right -= sth / 1.2f + 4;
            stamp_view(rect(right, r.y + 5, sth / 1.2f, sth), &who, 0, 0);
        }
        label_struck(ui, head, rect(in.x, r.y + 4, right - in.x - 8, lh), pen, title, struck);
        dl_label(ui->d, small, rect(in.x, r.y + 4 + lh, right - in.x - 8, sh), -1, quiet, line, (int)strlen(line));
        if (e->notes && *e->notes && r.h > lh + 2 * sh + 24)
            dl_paragraph(ui->d, small, rect(in.x, r.y + 12 + lh + sh, MIN(right - in.x - 8, 560), 0), sh + 1, (int)((r.h - lh - sh - 18) / (sh + 1)), quiet, e->notes, (int)strlen(e->notes));
        dl_pop_clip(ui->d);
        return;
    }
    // Side by side there may be no room for a whole word: smaller if it fits then, or else one line that is cut
    float widest = 0;
    for (const char *w = title; *w;) {
        size_t n = strcspn(w, " ");
        widest = MAX(widest, text_width_l(ui->d, head, w, (int)n));
        w += n;
        w += strspn(w, " ");
    }
    float ratio = small.size / head.size;
    if (widest > in.w && widest * ratio <= in.w) head.size = small.size, lh = sh, widest *= ratio; // only when that helps
    int lines = widest > in.w ? 1 : MAX(1, (int)((in.h - sh) / lh));
    if (when == a && aw > in.w) clock_brief(a, sizeof a, s.from);
    float h = lh;
    if (lines == 1) dl_label(ui->d, head, rect(in.x, in.y, in.w, lh), -1, pen, title, (int)strlen(title));
    else h = dl_paragraph(ui->d, head, rect(in.x, in.y, in.w, in.h), lh, MIN(lines, 3), pen, title, (int)strlen(title));
    if (struck) dl_line(ui->d, in.x, in.y + lh / 2 + 1, in.x + MIN(in.w, text_width_l(ui->d, head, title, (int)strlen(title))), in.y + lh / 2 + 1, 1, pen);
    float y = in.y + h;
    if (y + sh <= r.y + r.h - 1) dl_label(ui->d, small, rect(in.x, y, in.w, sh), -1, quiet, when, (int)strlen(when)), y += sh;
    const char *place = event_place(e);
    if (place && y + sh <= r.y + r.h - 3) dl_label(ui->d, small, rect(in.x, y, in.w, sh), -1, quiet, place, (int)strlen(place)), y += sh;
    // Who comes, as their stamps, where there is room for it
    if (e->guests.n > 1 && y + 30 <= r.y + r.h - 4 && in.w > 60) {
        float x = in.x;
        for (int i = 0; i < e->guests.n && x + 18 < r.x + r.w - 4; i++, x += 22) {
            Addr who = {e->guests.v[i].name, e->guests.v[i].email};
            stamp_view(rect(x, r.y + r.h - 28, 18, 22), &who, 0, 0);
        }
    }
    dl_pop_clip(ui->d);
}

// ── One day's hours ─────────────────────────────────────────────
// What is about to be made: its time, and its name as far as it is written
static bool made_now(Span *s) {
    if (hold.kind == HOLD_NEW) { *s = hold.now; return true; }
    if (g.letter) { *s = g.over; return true; }
    return cal_quick_span(s);
}
static const char *made_title(void) { return hold.kind ? "" : g.letter ? cal_letter_title() : cal_quick_title(); }
static void ghost(UI *ui, Rect r, Span s, bool named) {
    const Theme *t = ui->t;
    dl_rect(ui->d, r, mix(t->sheet, t->accent, t->dark ? .18f : .28f), 6);
    ui_frame(ui, r, 6, 1.5f);
    if (!named) return;
    char a[16], range[48];
    clock_text(a, sizeof a, s.from);
    range_text(range, sizeof range, s.from, s.to);
    const char *when = text_width_l(ui->d, ui_type(ui, T_SMALL), range, (int)strlen(range)) < r.w - 11 ? range : a, *title = made_title();
    TextStyle st = medium(ui, T_SMALL), small = ui_type(ui, T_TINY);
    Rect in = rect(r.x + 7, r.y, r.w - 11, r.h);
    if (!*title) { ui_text(ui, rect(in.x, in.y + (r.h < 28 ? 0 : 3), in.w, MIN(r.h, 20)), T_SMALL, t->text, -1, when); return; }
    if (r.h < 36) { ui_text(ui, in, T_SMALL, t->text, -1, title); return; }
    const float line = ui_line(ui, 16);
    float h = dl_paragraph(ui->d, st, rect(in.x, r.y + 4, in.w, 0), line, MAX(1, (int)((r.h - 4 - line) / line)), t->text, title, (int)strlen(title));
    dl_label(ui->d, small, rect(in.x, r.y + 4 + h, in.w, ui_line(ui, 15)), -1, t->text2, when, (int)strlen(when));
}
// The span an item has right now: the one under the pointer while it is held
static Span span_now(const Item *it) { return hold_item(it) ? hold.now : it->span; }

static void day_events(UI *ui, const Geo *q, Day d, float x, const Item *it, int n, bool live) {
    Slot *slots = arena_alloc(&ui->frame, (size_t)(n + 2) * sizeof *slots);
    int k = 0;
    int now_minute;
    Day now = day_of(time(NULL), NULL, &now_minute);
    for (int i = 0; i < n; i++) {
        Span s = it[i].span;
        if (cal_in_strip(&it[i]) || hold_item(&it[i]) || d < s.first || d > s.last) continue;
        slots[k++] = (Slot){d == s.first ? s.from : 0, d == s.last ? s.to : DAY_MIN, .tag = i};
    }
    Span new;
    if (live && made_now(&new) && !new.all_day && d >= new.first && d <= new.last)
        slots[k++] = (Slot){d == new.first ? new.from : 0, d == new.last ? new.to : DAY_MIN, .tag = -1};
    int min_len = (int)(18 / cal.hour_h * 60);
    slots_layout(slots, k, min_len);
    // A margin at the right keeps every hour open to the pen
    float room = q->col - 5;
    for (int i = 0; i < k; i++) {
        const Slot *s = &slots[i];
        float cw = room / (float)s->cols, h = MAX(17, (float)(s->to - s->from) / 60 * cal.hour_h - 1);
        Rect r = rect(x + 1 + cw * (float)s->col, y_of(q, s->from) + .5f, cw * (float)s->span - 2, h);
        r.h = MIN(r.h, y_of(q, DAY_MIN) - r.y);
        if (s->tag < 0) { ghost(ui, r, new, d == new.first); continue; }
        const Item *e = &it[s->tag];
        bool past = d < now || (d == now && s->to <= now_minute), hot = false;
        if (live && !hold.kind) {
            Id id = ID("ev%d-%lld-%d", e->e->id, (long long)e->start, d);
            Hit hit = ui_hit(ui, id, r);
            hot = hit.hover;
            bool edit = cal_can_edit(e->e);
            float edge = r.h > 30 ? 6 : 4;
            bool at_top = edit && d == e->span.first && ui->my < r.y + edge && r.h > 24, at_end = edit && d == e->span.last && ui->my > r.y + r.h - edge;
            if (hit.hover) ui_cursor(ui, at_top || at_end ? CUR_ROW_RESIZE : CUR_POINTER);
            static HoldKind armed;
            static int armed_minute;
            if (hit.pressed) armed = at_top ? HOLD_START : at_end ? HOLD_END : HOLD_MOVE, armed_minute = minute_at(q, ui->my);
            if (hit.dragging && edit) hold_begin(armed, e, e->span, d, armed_minute);
            else item_hit(e, &hit, r);
            if (cal_is_chosen(e) && ui_focus_visible(ui, cal.chosen_id = id)) ui_focus_ring(ui, r, 6); // one stop for Tab, the arrows go on from there
            char when[128];
            span_text(when, sizeof when, e->span);
            ui_access(ui, id, r, "event", event_title(e->e), when);
        }
        slip(ui, r, e, hot, false, past);
        slip_words(ui, r, e, e->span, hot, past, false);
    }
}
static void held_event(UI *ui, const Geo *q, Day d, float x, const Item *it, int n) {
    for (int i = 0; i < n; i++) {
        if (!hold_item(&it[i])) continue;
        Span s = span_now(&it[i]);
        if (s.all_day || d < s.first || d > s.last) continue;
        int from = d == s.first ? s.from : 0, to = d == s.last ? s.to : DAY_MIN;
        Rect r = rect(x + 1, y_of(q, from) + .5f, q->col - 7, MAX(17, (float)(to - from) / 60 * cal.hour_h - 1));
        slip(ui, r, &it[i], true, true, false);
        slip_words(ui, r, &it[i], s, true, false, true);
    }
}

// ── The pointer over the hours ──────────────────────────────────
static void scroll_along(UI *ui, Rect view, float *offset, float push) { // near the edge the page goes with what is held
    *offset = CLAMP(*offset + CLAMP(push, -40, 40) * (float)MIN(ui->dt, .05) * 12, 0, MAX(24 * cal.hour_h + 2 * TOP_PAD - view.h, 0));
    ui_repaint(ui);
}
static void hold_track(UI *ui, const Geo *q, Day first, float *offset, Rect strip, Rect view) {
    if (!hold.kind || hold.parked) return;
    if (ui_key(ui, KEY_ESC, 0)) { hold_cancel(); ui_capture_escape(ui); return; }
    ui_capture_escape(ui);
    ui_track(ui);
    ui_cursor(ui, hold.kind == HOLD_MOVE ? CUR_GRABBING : hold.kind == HOLD_NEW ? CUR_DEFAULT : CUR_ROW_RESIZE);
    float push = ui->my < view.y + 24 ? ui->my - view.y - 24 : ui->my > view.y + view.h - 24 ? ui->my - view.y - view.h + 24 : 0;
    bool over_strip = ui->my < strip.y + strip.h && strip.h > 0;
    if (push != 0 && !over_strip) scroll_along(ui, view, offset, push);
    Day d = day_at_x(q, first, ui->mx);
    int m = CLAMP(minute_at(q, ui->my), 0, DAY_MIN);
    Span s = hold.was;
    int len = (hold.was.last - hold.was.first) * DAY_MIN + hold.was.to - hold.was.from;
    switch (hold.kind) {
    case HOLD_NEW: {
        hold.moved = true;
        if (hold.was.all_day) { s.first = MIN(hold.grab_day, d); s.last = MAX(hold.grab_day, d); break; }
        int a = hold.grab_day * DAY_MIN + hold.grab_minute / STEP * STEP, b = d * DAY_MIN + snap(m, STEP);
        if (b <= a) { int t = a + STEP; a = b == a ? a : d * DAY_MIN + m / STEP * STEP; b = t; } // upwards, or not moved yet
        s = (Span){.first = a / DAY_MIN, .from = a % DAY_MIN, .last = b / DAY_MIN, .to = b % DAY_MIN};
        if (s.to == 0 && s.last > s.first) s.last--, s.to = DAY_MIN;
        break;
    }
    case HOLD_MOVE:
        if (over_strip) {
            int days = hold.was.all_day ? hold.was.last - hold.was.first : 0;
            s = (Span){.first = d, .last = d + days, .to = DAY_MIN, .all_day = true};
        } else {
            if (hold.was.all_day) len = 60;
            int from = d * DAY_MIN + snap(hold.was.all_day ? m - 30 : hold.was.from + m - hold.grab_minute, STEP) - (hold.was.all_day ? 0 : (hold.grab_day - hold.was.first) * DAY_MIN);
            int to = from + len;
            s = (Span){.first = (from - ((from % DAY_MIN) + DAY_MIN) % DAY_MIN) / DAY_MIN, .last = (to - 1) / DAY_MIN};
            s.from = from - s.first * DAY_MIN;
            s.to = to - s.last * DAY_MIN;
        }
        hold.moved = true;
        break;
    case HOLD_START: {
        int end = s.last * DAY_MIN + s.to, from = MIN(d * DAY_MIN + snap(m, STEP), end - STEP);
        s.first = from / DAY_MIN;
        s.from = from % DAY_MIN;
        hold.moved = true;
        break;
    }
    case HOLD_END: {
        int start = s.first * DAY_MIN + s.from, to = MAX(d * DAY_MIN + snap(m, STEP), start + STEP);
        s.last = (to - 1) / DAY_MIN;
        s.to = to - s.last * DAY_MIN;
        hold.moved = true;
        break;
    }
    default: break;
    }
    hold.now = s;
}

// ── The strip above the hours: whole days ───────────────────────
static int strip_rows(UI *ui, Day first, int n, const Item *it, int count, Bar **out) {
    Bar *b = arena_alloc(&ui->frame, (size_t)(count + 1) * sizeof *b);
    int k = 0;
    for (int i = 0; i < count; i++) {
        Span s = span_now(&it[i]);
        if (hold_item(&it[i]) ? !s.all_day : !cal_in_strip(&it[i])) continue;
        if (s.last < first || s.first >= first + n) continue;
        b[k++] = (Bar){.first = MAX(s.first, first), .last = MIN(s.last, first + n - 1), .tag = i};
    }
    bars_layout(b, k);
    *out = b;
    return k;
}
static int rows_of(const Bar *b, int n) {
    int rows = 0;
    for (int i = 0; i < n; i++) rows = MAX(rows, b[i].row + 1);
    return rows;
}
static void strip_page(UI *ui, const Geo *q, Rect strip, Day first, float dx, const Item *it, const Bar *b, int n, bool live) {
    int rows = rows_of(b, n), shown = cal.strip_open || rows <= STRIP_ROWS ? rows : STRIP_ROWS - 1;
    Day now = today();
    for (int i = 0; i < n; i++) {
        const Item *e = &it[b[i].tag];
        if (b[i].row >= shown) continue;
        Span s = span_now(e);
        Rect r = rect(q->days.x + dx + (float)(b[i].first - first) * q->col + 1, strip.y + 2 + (float)b[i].row * STRIP_ROW, (float)(b[i].last - b[i].first + 1) * q->col - 7, STRIP_ROW - 3);
        bool hot = false, past = s.last < now;
        if (live && !hold.kind) {
            Id id = ID("bar%d-%lld", e->e->id, (long long)e->start);
            Hit h = ui_hit(ui, id, r);
            hot = h.hover;
            if (h.dragging && cal_can_edit(e->e) && e->span.all_day) hold_begin(HOLD_MOVE, e, e->span, day_at_x(q, first, ui->mx - h.drag_dx), 0);
            else item_hit(e, &h, r);
            if (cal_is_chosen(e) && ui_focus_visible(ui, cal.chosen_id = id)) ui_focus_ring(ui, r, 6); // one stop for Tab, the arrows go on from there
            char when[128];
            span_text(when, sizeof when, e->span);
            ui_access(ui, id, r, "event", event_title(e->e), when);
        }
        slip(ui, r, e, hot, hold_item(e), past);
        Color pen = event_look(e->e) == LOOK_DECLINED ? ui->t->text2 : cal_pen(e->e, strength_of(e, hot, past));
        label_struck(ui, medium(ui, T_SMALL), rect(r.x + 7, r.y, r.w - 12, r.h), pen, event_title(e->e), event_look(e->e) == LOOK_DECLINED);
    }
    if (shown < rows)
        for (int c = 0; c < q->n; c++) {
            int more = 0;
            for (int i = 0; i < n; i++) more += b[i].row >= shown && b[i].first <= first + c && b[i].last >= first + c;
            Rect r = rect(q->days.x + dx + (float)c * q->col + 1, strip.y + 2 + (float)shown * STRIP_ROW, q->col - 7, STRIP_ROW - 3);
            if (more && ui_button(ui, ID("strip-more%d", c), r, IC_NONE, arena_printf(&ui->frame, tr("%d more"), more), BTN_QUIET | BTN_SMALL | BTN_LEFT_ALIGN)) cal.strip_open = true;
        }
    Span q_s;
    bool made = live && made_now(&q_s) && q_s.all_day;
    if (made && q_s.first < first + q->n && q_s.last >= first) {
        Day a = MAX(q_s.first, first), z = MIN(q_s.last, first + q->n - 1);
        Rect r = rect(q->days.x + dx + (float)(a - first) * q->col + 1, strip.y + 2 + (float)MIN(rows, shown) * STRIP_ROW, (float)(z - a + 1) * q->col - 7, STRIP_ROW - 3);
        ghost(ui, r, q_s, false);
        ui_text(ui, inset(r, 7, 0), T_SMALL, ui->t->text, -1, made_title());
    }
}

// ── A letter over the hours ─────────────────────────────────────
static void letter_over(UI *ui, const Geo *q, Day first, float *offset, Rect strip, Rect view) {
    const u64 page = (u64)(u32)first << 20 | (u32)(i32)*offset << 1 | 1; // this hour, for as long as nobody turns the page or scrolls
    ui_drop_for(ui, page + 2);
    const bool was = g.letter, whole_day = ui_drag_over(ui, strip, "emails");
    ui_drop_for(ui, page);
    g.letter = whole_day || ui_drag_over(ui, view, "emails");
    ui_drop_for(ui, 0);
    if (g.letter != was) ui_repaint(ui);
    if (!g.letter) return;
    ui_track(ui);
    ui_drag_drawn(ui);
    const Day d = day_at_x(q, first, ui->mx);
    const float push = whole_day ? 0 : ui->my < view.y + 24 ? ui->my - view.y - 24 : ui->my > view.y + view.h - 24 ? ui->my - view.y - view.h + 24 : 0;
    if (push != 0) scroll_along(ui, view, offset, push);
    const int m = CLAMP(minute_at(q, ui->my) / 30 * 30, 0, DAY_MIN - 60);
    g.over = whole_day ? (Span){.first = d, .last = d, .to = DAY_MIN, .all_day = true} : (Span){.first = d, .last = d, .from = m, .to = m + 60};
    size_t n;
    ui_drop_for(ui, whole_day ? page + 2 : page);
    const int *v = ui_drop(ui, whole_day ? strip : view, "emails", &n);
    ui_drop_for(ui, 0);
    if (!v) return;
    g.letter = false;
    cal_event_from(v, (int)(n / sizeof *v), &g.over);
}

// ── The names of the days ───────────────────────────────────────
static void heads_page(UI *ui, const Geo *q, Rect head, Day first, float dx, bool live) {
    const Theme *t = ui->t;
    Day now = today();
    TextStyle num = ui_type(ui, T_TITLE), small = ui_type(ui, T_SMALL);
    for (int i = 0; i < q->n; i++) {
        Day d = first + i;
        int dom, m;
        day_split(d, NULL, &m, &dom);
        float x = q->days.x + dx + (float)i * q->col;
        Rect r = rect(x, head.y, q->col, head.h);
        const char *n = arena_printf(&ui->frame, "%d", dom), *wd = q->col > 150 ? weekday_name(day_weekday(d)) : weekday_short(day_weekday(d));
        bool is_now = d == now, off = day_weekday(d) > 4;
        Color c = is_now ? t->text : d < now || off ? t->text2 : t->text;
        dl_label(ui->d, small, rect(x + 9, head.y + 10, q->col - 11, ui_line(ui, 16)), -1, is_now ? t->text : t->text2, wd, (int)strlen(wd));
        TextStyle st = num;
        st.weight = is_now ? 600 : 400;
        float w = text_width_l(ui->d, st, n, (int)strlen(n)), cy = head.y + 10 + ui_line(ui, 33);
        const float nx = x + (is_now ? MAX(9, 19 - w / 2) : 9); // the ring of today begins inside its own column, also around a single digit
        Rect chip = rect(nx - 6, cy - 14, w + 12, 28);
        if (live) {
            Hit h = ui_hit(ui, ID("head%d", d), r);
            if (h.hover && q->n > 1) dl_rect(ui->d, chip, t->hover, 6), ui_cursor(ui, CUR_POINTER);
            else if (d == cal.day && !is_now && q->n > 1) dl_rect(ui->d, chip, t->select, 6);
            if (h.clicked && cal.beside) cal.pick = true;
            else if (h.clicked) cal_go(d, q->n > 1 ? CAL_DAY : CAL_WEEK);
            if (d == cal.day) cal.day_id = ID("head%d", d);
            if (d == cal.day && ui_focus_visible(ui, ID("head%d", d))) ui_focus_ring(ui, chip, 6);
            char name[96];
            day_text_long(name, sizeof name, d);
            ui_access(ui, ID("head%d", d), r, "button", name, is_now ? "today" : NULL);
        }
        if (live) items_left_say(ui, ID("left%d", d), rect(x + 60, head.y + 10, q->col - 70, ui_line(ui, 16)), d, 1);
        float base = cy + st.size * .36f;
        dl_text(ui->d, st, nx, base, c, n, (int)strlen(n));
        if (is_now) today_ring(ui, nx + w / 2, cy, 17, q->col > 78);
        if (q->n == 1) {
            float at = (is_now ? MAX(x + 66, nx + w / 2 + 46) : x + 9 + w + 10); // clear of the waves
            float end = at + dl_text(ui->d, small, at, cy + small.size * .36f, t->text2, month_name(m), (int)strlen(month_name(m)));
            if (cal.beside) dl_icon(ui->d, IC_CHEVRON_DOWN, end + 4, cy - 6, 14, t->text3); // the small month opens from here
        }
    }
}

// ── Time zones ──────────────────────────────────────────────────
static const char *city(UI *ui, const char *zone) { // "America/New_York" → "New York"
    const char *s = strrchr(zone, '/');
    char *c = arena_printf(&ui->frame, "%s", s ? s + 1 : zone);
    for (char *p = c; *p; p++) if (*p == '_') *p = ' ';
    return c;
}
static void zone_corner(UI *ui, Rect r) {
    const Theme *t = ui->t;
    Day first, last;
    cal_period(cal.day, cal.mode, &first, &last);
    int week = day_week_number(first + (last - first) / 2);
    Id id = ID("cal-zone");
    if (!*cal.zone2) {
        // The number of the week, and behind it the second zone
        ui_textf(ui, rect(r.x + 14, r.y + 10, r.w, 16), T_TINY, t->text3, -1, tr("Wk %d"), week);
        // The globe shows up under the pointer or the keyboard; the corner stays quiet otherwise
        Rect gl = rect(r.x + 9, r.y + 30, 26, 26);
        bool near = ui_hit(ui, ID("cal-corner"), r).hover || ui_has_focus(ui, id) || ui_menu_is_open(ui, fixed_id("cal-zones"));
        if (cal.beside) return;
        if (near && ui_icon_button(ui, id, gl, IC_GLOBE, tr("Show a second time zone"), BTN_SMALL)) ui_menu_open_rect(ui, fixed_id("cal-zones"), gl);
        if (!near) ui_focusable(ui, id, gl), ui_access(ui, id, gl, "button", tr("Show a second time zone"), NULL);
    } else {
        Rect b = rect(r.x, r.y + r.h - 24, r.w, 20);
        Hit h = ui_hit(ui, id, b);
        if (h.hover) ui_cursor(ui, CUR_POINTER);
        dl_push_clip(ui->d, rect(b.x, b.y, b.w - 2, b.h), 0);
        ui_text(ui, rect(b.x + 14, b.y, g.second - 14, b.h), T_TINY, t->text2, -1, tr("Here"));
        ui_text(ui, rect(b.x + g.second, b.y, b.w - g.second - 2, b.h), T_TINY, h.hover ? t->text : t->text2, -1, city(ui, cal.zone2));
        dl_pop_clip(ui->d);
        ui_tooltip(ui, id, b, cal.zone2);
        ui_access(ui, id, b, "button", tr("Second time zone"), cal.zone2);
        if (h.clicked) ui_menu_open_rect(ui, fixed_id("cal-zones"), b);
    }
    if (!ui_menu_is_open(ui, fixed_id("cal-zones"))) return;
    const char **zones;
    int n = MIN(zone_list(&zones), 700), k = 0;
    MenuItem *items = arena_alloc(&ui->frame, (size_t)(n + 2) * sizeof *items);
    if (*cal.zone2) items[k++] = (MenuItem){.label = tr("Only my own time zone"), .id = 1, .icon = IC_CLOSE};
    for (int i = 0; i < n; i++) items[k++] = (MenuItem){.label = zones[i], .id = i + 2, .checked = str_eq(zones[i], cal.zone2)};
    int got = ui_menu(ui, fixed_id("cal-zones"), items, k, true);
    if (!got) return;
    snprintf(cal.zone2, sizeof cal.zone2, "%s", got == 1 ? "" : zones[got - 2]);
    setting_set("calendar.zone2", *cal.zone2 ? cal.zone2 : NULL);
}

// ── The whole page ──────────────────────────────────────────────
void grid_view(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Page pages[2];
    Day first, last;
    cal_period(cal.day, cal.mode, &first, &last);
    // The times have a column as wide as the widest of them, the one of now in bold
    TextStyle bold = ui_type(ui, T_TINY);
    bold.weight = 600;
    const char *widest = cfg.clock24 ? "00:00" : "00:00 AM";
    float times = 14 + ceilf(text_width_l(ui->d, bold, widest, (int)strlen(widest))) + 6;
    g.second = MAX(58, times);
    Geo q = {.n = last - first + 1, .gutter = *cal.zone2 ? g.second + 60 : MAX(cfg.clock24 ? 56 : 64, times)};
    float width = r.w - q.gutter;
    int np = cal_pages(width, pages);
    q.col = width / (float)q.n;
    q.days = rect(r.x + q.gutter, r.y, width, r.h);

    Rect head = cut_top(&r, 35 + ui_line(ui, 33));
    zone_corner(ui, rect(head.x, head.y, q.gutter, head.h));

    // Everything of the pages in sight
    Day start[2];
    Item *it[2];
    int n[2], nb[2] = {0}, rows = 0;
    Bar *bars[2];
    for (int p = 0; p < np; p++) {
        Day e;
        cal_period(pages[p].day, cal.mode, &start[p], &e);
        // A held event may have left its own page
        n[p] = items_drawn(start[p] - (hold.kind ? 370 : 0), e + (hold.kind ? 370 : 0), &it[p]);
        nb[p] = strip_rows(ui, start[p], q.n, it[p], n[p], &bars[p]);
        if (p == 0) rows = rows_of(bars[p], nb[p]);
    }
    Span made;
    if (made_now(&made) && made.all_day) rows++;
    int shown = cal.strip_open ? rows : MIN(rows, STRIP_ROWS);
    if (rows <= STRIP_ROWS) cal.strip_open = false;
    float sh = ui_anim(ui, ID("cal-strip"), rows ? (float)shown * STRIP_ROW + 5 : 14, .14f);
    Rect strip = cut_top(&r, roundf(sh));
    Rect over = rect(q.days.x, head.y, width, head.h + strip.h);

    // Hours
    Id sid = ID("cal-hours");
    float content = 24 * cal.hour_h + 2 * TOP_PAD;
    if (cal.hour_wanted) {
        int m;
        Day d = day_of(time(NULL), NULL, &m);
        // From seven in the morning, or as late as it takes to see now and what follows
        int to = cal.hour_to >= 0 ? cal.hour_to : m;
        float want = d >= first && d <= last ? (float)m / 60 * cal.hour_h - r.h * .5f : 0;
        want = CLAMP(MAX(want, 7 * cal.hour_h - 4), 0, MAX(0, content - r.h));
        if (cal.hour_to >= 0) {
            ui_scroll_to(ui, sid, TOP_PAD + (float)to / 60 * cal.hour_h - 40, MIN(160, r.h - 1)); // stays where it is when that is in sight
        } else *ui_scroll_offset(ui, sid) = want;
        cal.hour_wanted = false;
    }
    // Ctrl and the wheel, or a pinch: taller or shorter hours, around the pointer
    const float larger = ui_zoom(ui, ID("cal-zoom"), r);
    if (larger != 1) {
        float *off = ui_scroll_offset(ui, sid), at = (ui->my - r.y + *off - TOP_PAD) / cal.hour_h;
        cal.hour_h = CLAMP(cal.hour_h * larger, 32, 128);
        *off = CLAMP(at * cal.hour_h + TOP_PAD - (ui->my - r.y), 0, MAX(0, 24 * cal.hour_h + 2 * TOP_PAD - r.h));
        content = 24 * cal.hour_h + 2 * TOP_PAD;
        setting_set("calendar.hour", arena_printf(&ui->frame, "%.0f", (double)cal.hour_h));
    }
    Scroll s = ui_scroll_begin(ui, sid, r, content);
    q.top = r.y - *s.offset + TOP_PAD;
    q.days.y = r.y;
    q.days.h = r.h;

    // Rules of the paper: a hairline per hour, and one between the days
    int now_minute;
    Day now = day_of(time(NULL), NULL, &now_minute);
    bool now_here = false;
    for (int p = 0; p < np; p++) now_here |= now >= start[p] && now < start[p] + q.n;
    int h0 = CLAMP(minute_at(&q, r.y) / 60, 0, 24), h1 = CLAMP(minute_at(&q, r.y + r.h) / 60 + 1, 0, 24);
    for (int h = h0; h <= h1; h++) {
        float y = y_of(&q, h * 60);
        dl_rect(ui->d, rect(q.days.x, y, width, 1), t->line, 0);
        char text[16];
        clock_brief(text, sizeof text, h * 60);
        bool covered = now_here && abs(h * 60 - now_minute) * cal.hour_h / 60 < ui_line(ui, 13);
        if (h < 24 && !covered) ui_text(ui, rect(r.x + 14, y - 8, q.gutter, 16), T_TINY, t->text3, -1, text);
        if (h < 24 && *cal.zone2) {
            int m2;
            day_of(day_at(first, h * 60, NULL), cal.zone2, &m2);
            clock_brief(text, sizeof text, m2);
            ui_text(ui, rect(r.x + g.second, y - 8, q.gutter, 16), T_TINY, t->text3, -1, text);
        }
    }
    dl_push_clip(ui->d, q.days, 0);
    // The empty hours: click and drag to write something in
    Id ground = ID("cal-ground");
    Hit gh = ui_hit(ui, ground, q.days);
    for (int p = 0; p < np; p++) {
        float dx = roundf(pages[p].shift * width);
        bool live = p == 0 && np == 1;
        ui_push_id(ui, (Id)p + 1);
        for (int i = 0; i < q.n; i++) {
            Day d = start[p] + i;
            float x = q.days.x + dx + (float)i * q.col;
            if (day_weekday(d) > 4) dl_rect(ui->d, rect(x + 1, r.y, q.col - 1, r.h), with_alpha(t->text, t->dark ? .02f : .022f), 0);
            if (i || dx != 0) dl_rect(ui->d, rect(x, r.y, 1, r.h), t->line, 0);
        }
        for (int i = 0; i < q.n; i++) {
            Day d = start[p] + i;
            float x = q.days.x + dx + (float)i * q.col;
            // Now: a stroke of the pen across today, showing faintly through what is written there
            float y = roundf(y_of(&q, now_minute));
            if (d == now) dl_rect(ui->d, rect(x, y - .5f, q.col, 1.5f), t->text, 0);
            day_events(ui, &q, d, x, it[p], n[p], live);
        }
        for (int i = 0; i < q.n; i++) {
            Day d = start[p] + i;
            float x = q.days.x + dx + (float)i * q.col;
            if (d == now) {
                float y = roundf(y_of(&q, now_minute));
                dl_rect(ui->d, rect(x, y - .5f, q.col, 1.5f), with_alpha(t->text, .28f), 0);
                dl_circle(ui->d, x, y + .25f, 3.5f, t->text);
            }
            if (p == 0) held_event(ui, &q, d, x, it[p], n[p]);
        }
        ui_pop_id(ui);
    }
    dl_pop_clip(ui->d);
    if (now_here && !hold.kind) {
        char text[16];
        clock_text(text, sizeof text, now_minute);
        float y = roundf(y_of(&q, now_minute));
        TextStyle st = ui_type(ui, T_TINY);
        st.weight = 600;
        dl_label(ui->d, st, rect(r.x + 14, y - 8, times - 14, 16), -1, t->text, text, (int)strlen(text));
    }
    if (hold.kind && !hold.parked && !hold.now.all_day) {
        // The times it would have, where the hours stand
        int at[2] = {hold.now.from, hold.now.to};
        for (int i = 0; i < 2; i++) {
            if ((i == 0 && hold.kind == HOLD_END) || (i == 1 && hold.kind == HOLD_START)) continue;
            char text[16];
            clock_text(text, sizeof text, at[i]);
            float y = roundf(y_of(&q, at[i]));
            dl_rect(ui->d, rect(r.x + 8, y - 9, times - 10, 18), cal.beside ? t->desk : t->sheet, 0);
            TextStyle st = ui_type(ui, T_TINY);
            st.weight = 600;
            dl_label(ui->d, st, rect(r.x + 14, y - 8, times - 14, 16), -1, t->text, text, (int)strlen(text));
        }
    }
    Rect hours = q.days;
    if (np == 1 && !hold.kind) {
        if (gh.dragging && cal_default()) {
            float px = ui->mx - gh.drag_dx, py = ui->my - gh.drag_dy;
            Day d = day_at_x(&q, first, px);
            hold_begin(HOLD_NEW, NULL, (Span){.first = d, .last = d}, d, CLAMP(minute_at(&q, py), 0, DAY_MIN - STEP));
        } else if ((gh.double_clicked || (cal.beside && gh.clicked)) && cal_default()) { // beside the mail one press is enough
            int m = CLAMP(minute_at(&q, ui->my) / 30 * 30, 0, DAY_MIN - 60);
            Day d = day_at_x(&q, first, ui->mx);
            Span made_here = {.first = d, .last = d, .from = m, .to = m + 60};
            cal_quick_open(rect(q.days.x + (float)(d - first) * q.col, y_of(&q, m), q.col - 6, cal.hour_h), &made_here);
        } else if (gh.clicked) {
            cal_choose(NULL);
            cal.day = day_at_x(&q, first, ui->mx);
        }
    }
    hold_track(ui, &q, start[0], s.offset, over, hours);
    ui_scroll_end(ui, &s);
    letter_over(ui, &q, start[0], s.offset, over, hours);

    // The heads and the strip lie over the hours
    dl_rect(ui->d, rect(q.days.x, strip.y + strip.h - 1, width, 1), t->line, 0);
    dl_push_clip(ui->d, over, 0);
    Hit sh_hit = ui_hit(ui, ID("cal-strip-ground"), strip);
    for (int p = 0; p < np; p++) {
        float dx = roundf(pages[p].shift * width);
        ui_push_id(ui, (Id)p + 3);
        heads_page(ui, &q, head, start[p], dx, p == 0 && np == 1);
        strip_page(ui, &q, strip, start[p], dx, it[p], bars[p], nb[p], p == 0 && np == 1);
        ui_pop_id(ui);
    }
    dl_pop_clip(ui->d);
    if (np == 1) {
        if (sh_hit.dragging && !hold.kind && cal_default()) {
            // Drawing across the strip: whole days
            Day a = day_at_x(&q, first, ui->mx - sh_hit.drag_dx), b = day_at_x(&q, first, ui->mx);
            hold_begin(HOLD_NEW, NULL, (Span){.first = a, .last = b, .to = DAY_MIN, .all_day = true}, a, 0);
        } else if (sh_hit.double_clicked && cal_default()) {
            Day d = day_at_x(&q, first, ui->mx);
            Span made_here = {.first = d, .last = d, .to = DAY_MIN, .all_day = true};
            cal_quick_open(rect(q.days.x + (float)(d - first) * q.col, strip.y, q.col, strip.h), &made_here);
        }
    }
    if (hold_released(ui)) {
        Rect anchor = {0};
        if (hold.now.all_day) anchor = rect(q.days.x + (float)(MAX(hold.now.first, first) - first) * q.col, strip.y, q.col, strip.h);
        else {
            float y = y_of(&q, hold.now.from), end = hold.now.last > hold.now.first ? q.days.y + q.days.h : y_of(&q, hold.now.to);
            anchor = rect_and(rect(q.days.x + (float)(CLAMP(hold.now.first, first, last) - first) * q.col, y, q.col - 6, end - y), q.days);
        }
        hold_end(anchor);
    }
}
