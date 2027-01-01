// The month: a sheet of weeks, with events written into the days.
#include "app/calendar.h"
#include <math.h>
#include <time.h>

#define HEAD_H 30.0f
#define WEEK_W 34.0f

typedef struct { float x, y, col, row, line; int rows; float week_w; } MonthGeo;

// In columns this narrow no name can be read: numbers, a dot for each event, and the chosen day below
static bool small(Rect r) { return r.w < 640; }
float month_height(Rect r) { return small(r) ? HEAD_H + 6 + 6 * roundf(CLAMP((r.h * .6f - HEAD_H) / 6, 34, 48)) : r.h; }

static Day day_under(const MonthGeo *q, Day grid, float mx, float my) {
    int c = CLAMP((int)floorf((mx - q->x) / q->col), 0, 6), r = CLAMP((int)floorf((my - q->y) / q->row), 0, q->rows - 1);
    return grid + r * 7 + c;
}
static bool as_bar(const Item *it, Span s) { return it->span.all_day || cal_in_strip(it) || s.last > s.first; }

static void month_label(UI *ui, Rect r, Color pen, const char *s, bool struck) { label_struck(ui, medium(ui, r.w > 64 ? T_SMALL : T_TINY), r, pen, s, struck); }
// "14:00 Dentist", written in the pen of its calendar
static void written(UI *ui, Rect r, const Item *it, bool hot, bool past, bool narrow) {
    const Theme *t = ui->t;
    EventLook look = event_look(it->e);
    bool struck = look == LOOK_DECLINED;
    cal_drawn(it, r);
    bool on = hot || cal_is_chosen(it);
    Color pen = struck ? t->text2 : cal_pen(it->e, on ? 1.3f : 0);
    if (on) dl_rect(ui->d, r, cal_wash(it->e, 1.3f), 5);
    float x = r.x + (r.w < 64 ? 2 : 5);
    if (look == LOOK_WAITING || look == LOOK_MAYBE) dl_border(ui->d, rect(x, r.y + r.h / 2 - 3.5f, 7, 7), pen, 3.5f, 1.2f), x += 11;
    if (!narrow) {
        char at[16];
        clock_brief(at, sizeof at, it->span.from);
        TextStyle st = ui_type(ui, T_TINY);
        x += dl_label(ui->d, st, rect(x, r.y, ui_line(ui, 60), r.h), -1, past ? t->text3 : t->text2, at, (int)strlen(at)) + 5;
    }
    month_label(ui, rect(x, r.y, r.x + r.w - x - 2, r.h), pen, event_title(it->e), struck);
}

// The whole of one day, over the sheet
static struct { Day day; Rect at; } more;
static void more_view(UI *ui) {
    Rect body;
    if (!ui_popup_is_open(ui, fixed_id("month-more"))) return;
    Item *it;
    int n = items_drawn(more.day, more.day, &it);
    if (!ui_popup_begin(ui, fixed_id("month-more"), 264, MIN(52 + (float)n * 26 + 10, 420), &body)) return;
    char title[96];
    day_text_long(title, sizeof title, more.day);
    Rect in = inset(body, 12, 8);
    ui_text(ui, cut_top(&in, 36), T_BODY_MED, ui->t->text, -1, title);
    const int left = items_left(more.day);
    Scroll s = ui_scroll_begin(ui, ID("month-more-list"), in, (float)(n + (left > 0)) * 26);
    int chosen = -1;
    Rect at = {0};
    for (int i = 0; i < n; i++) {
        Rect r = rect(in.x, in.y - *s.offset + (float)i * 26, in.w, 24);
        Hit h = ui_hit(ui, ID("more%d-%lld", it[i].e->id, (long long)it[i].start), r);
        if (as_bar(&it[i], it[i].span)) {
            dl_rect(ui->d, r, cal_wash(it[i].e, h.hover ? 1.5f : 1), 5);
            label_struck(ui, medium(ui, T_SMALL), inset(r, 6, 0), cal_pen(it[i].e, h.hover ? 1.5f : 1), event_title(it[i].e), event_look(it[i].e) == LOOK_DECLINED);
        } else written(ui, r, &it[i], h.hover, false, false);
        ui_access(ui, ID("more%d-%lld", it[i].e->id, (long long)it[i].start), r, "event", event_title(it[i].e), NULL);
        if (h.clicked) chosen = i, at = r;
    }
    items_left_say(ui, ID("month-more-left"), rect(in.x + 6, in.y - *s.offset + (float)n * 26, in.w - 12, 24), more.day, -1);
    ui_scroll_end(ui, &s);
    ui_popup_end(ui);
    if (chosen >= 0) {
        ui_popup_close(ui, fixed_id("month-more"));
        cal_open_card(&it[chosen], at);
    }
}

static void month_page(UI *ui, const MonthGeo *q, Day month, bool live) {
    const Theme *t = ui->t;
    Day grid = week_first(month_first(month), cfg.week_monday), now = today();
    int count = q->rows * 7, this_month, now_minute;
    i64 now_t = time(NULL);
    day_of(now_t, NULL, &now_minute);
    day_split(month, NULL, &this_month, NULL);
    Item *it;
    int n = items_drawn(grid, grid + count - 1, &it);
    TextStyle num = ui_type(ui, T_SMALL);

    for (int row = 0; row < q->rows; row++) {
        Day d0 = grid + row * 7;
        float y = q->y + (float)row * q->row;
        dl_rect(ui->d, rect(q->x - q->week_w, y, q->week_w + 7 * q->col, 1), t->line, 0);
        if (q->week_w > 0) {
            Id id = ID("week%d", d0);
            Rect wr = rect(q->x - q->week_w + 6, y + 6, q->week_w - 8, 22);
            Hit h = live ? ui_hit(ui, id, wr) : (Hit){0};
            if (h.hover) dl_rect(ui->d, wr, t->hover, 5);
            ui_textf(ui, wr, T_TINY, h.hover ? t->text : t->text3, 0, "%d", day_week_number(d0 + 3));
            if (live) ui_tooltip(ui, id, wr, tr("Open this week"));
            if (h.clicked) cal_go(d0 + (cal.day >= d0 && cal.day < d0 + 7 ? cal.day - d0 : 0), CAL_WEEK);
        }
        for (int c = 0; c < 7; c++) {
            Day d = d0 + c;
            int dom, m;
            day_split(d, NULL, &m, &dom);
            Rect cell = rect(q->x + (float)c * q->col, y, q->col, q->row);
            if (day_weekday(d) > 4) dl_rect(ui->d, rect(cell.x + 1, y + 1, cell.w - 1, cell.h - 1), with_alpha(t->text, t->dark ? .02f : .022f), 0);
            if (c || q->week_w > 0) dl_rect(ui->d, rect(cell.x, y, 1, q->row), t->line, 0);
            if (live && d == cal.day && d != now) dl_rect(ui->d, rect(cell.x + 5, y + 6, 24, 22), t->select, 6);
            bool in = m == this_month;
            const char *s = dom == 1 ? arena_printf(&ui->frame, "%d %s", dom, month_short(m)) : arena_printf(&ui->frame, "%d", dom);
            if (d == now) {
                TextStyle st = num;
                st.weight = 600;
                const char *of = dom == 1 ? month_short(m) : NULL; // beside the ring, where the waves are on other days
                s = arena_printf(&ui->frame, "%d", dom);
                dl_label(ui->d, st, rect(cell.x + 17 - text_width_l(ui->d, st, s, (int)strlen(s)) / 2, y + 6, 60, 22), -1, t->text, s, (int)strlen(s));
                if (of && 34 + text_width_l(ui->d, st, of, (int)strlen(of)) < q->col) dl_label(ui->d, st, rect(cell.x + 34, y + 6, q->col - 34, 22), -1, t->text, of, (int)strlen(of));
                today_ring(ui, cell.x + 17, y + 17, 11.5f, !of && q->col > 80);
            } else {
                TextStyle st = num;
                if (dom == 1) st.weight = 500;
                dl_label(ui->d, st, rect(cell.x + 9, y + 6, 70, 22), -1, in ? d < now ? t->text2 : t->text : t->text3, s, (int)strlen(s));
            }
        }

        // Rows inside the week: long events first, then the day's own
        int max = MAX(0, (int)((q->row - 32) / q->line));
        Bar *b = arena_alloc(&ui->frame, (size_t)(n + 1) * sizeof *b);
        int k = 0;
        u8 *taken = arena_alloc(&ui->frame, (size_t)(7 * (n + 1)));
        for (int i = 0; i < n; i++) {
            Span s = hold_item(&it[i]) ? hold.now : it[i].span;
            if (s.last < d0 || s.first > d0 + 6 || !as_bar(&it[i], s)) continue;
            b[k++] = (Bar){MAX(s.first, d0), MIN(s.last, d0 + 6), .tag = i};
        }
        bars_layout(b, k);
        int per_day[7] = {0}, total[7] = {0};
        for (int i = 0; i < k; i++) for (Day d = b[i].first; d <= b[i].last; d++) taken[(d - d0) * (n + 1) + b[i].row] = 1, total[d - d0]++;
        for (int i = 0; i < n; i++) {
            Span s = hold_item(&it[i]) ? hold.now : it[i].span;
            if (!as_bar(&it[i], s) && s.first >= d0 && s.first <= d0 + 6) total[s.first - d0]++;
        }
        for (int c = 0; c < 7; c++) total[c] += items_left(d0 + c);
        Hit cell_hit[7];
        for (int c = 0; c < 7 && live; c++) {
            Id id = ID("day%d", d0 + c);
            Rect cell = rect(q->x + (float)c * q->col, y, q->col, q->row);
            Hit h = cell_hit[c] = ui_hit(ui, id, cell);
            char name[96];
            day_text_long(name, sizeof name, d0 + c);
            ui_access(ui, id, cell, "cell", name, NULL);
            if (d0 + c == cal.day) cal.day_id = id;
            if (h.dragging && !hold.kind && cal_default()) hold_begin(HOLD_NEW, NULL, (Span){.first = d0 + c, .last = d0 + c, .to = DAY_MIN, .all_day = true}, d0 + c, 0);
            if (h.clicked) {
                // On the number: the day itself. Elsewhere: only choose it
                if (!h.keyed && ui->my < y + 30 && ui->mx < cell.x + 40) cal_go(d0 + c, CAL_DAY);
                else cal.day = d0 + c, cal_choose(NULL);
            }
            if (h.double_clicked && cal_default()) {
                Span s = {.first = d0 + c, .last = d0 + c, .to = DAY_MIN, .all_day = true};
                cal.day = d0 + c;
                cal_quick_open(cell, &s);
            }
        }
        // With more than fits, the last line says how many
        int fits[7];
        for (int c = 0; c < 7; c++) fits[c] = total[c] > max ? MAX(0, max - 1) : max;
        for (int i = 0; i < k; i++) {
            const Item *e = &it[b[i].tag];
            bool show = true;
            for (Day d = b[i].first; d <= b[i].last; d++) show &= b[i].row < fits[d - d0];
            if (!show) continue;
            for (Day d = b[i].first; d <= b[i].last; d++) per_day[d - d0]++;
            Span s = hold_item(e) ? hold.now : e->span;
            Rect r = rect(q->x + (float)(b[i].first - d0) * q->col + 4, y + 30 + (float)b[i].row * q->line, (float)(b[i].last - b[i].first + 1) * q->col - 7, q->line - 2);
            Id id = ID("mbar%d-%lld-%d", e->e->id, (long long)e->start, row);
            Hit h = live && !hold.kind ? ui_hit(ui, id, r) : (Hit){0};
            EventLook look = event_look(e->e);
            bool held = hold_item(e);
            cal_drawn(e, r);
            if (held) dl_shadow(ui->d, r, 5, 14, 4, t->shadow);
            // It goes on into the next week: that end is left open
            float rad[4] = {s.first < d0 ? 0 : 5, s.last > d0 + 6 ? 0 : 5, s.last > d0 + 6 ? 0 : 5, s.first < d0 ? 0 : 5};
            float ink = (look == LOOK_NORMAL ? s.last < now ? .65f : 1 : .3f) + (h.hover || cal_is_chosen(e) ? .5f : 0);
            dl_rect4(ui->d, r, cal_wash(e->e, ink), rad);
            if (look != LOOK_NORMAL) dl_border(ui->d, r, with_alpha(e->ink, .5f), 5, 1);
            month_label(ui, inset(r, q->col < 72 ? 4 : 6, 0), look == LOOK_DECLINED ? t->text2 : cal_pen(e->e, ink), event_title(e->e), look == LOOK_DECLINED);
            if (!live) continue;
            if (h.dragging && cal_can_edit(e->e)) hold_begin(HOLD_MOVE, e, e->span, day_under(q, grid, ui->mx - h.drag_dx, ui->my - h.drag_dy), 0);
            else item_hit(e, &h, r);
            if (cal_is_chosen(e) && ui_focus_visible(ui, cal.chosen_id = id)) ui_focus_ring(ui, r, 5);
            ui_access(ui, id, r, "event", event_title(e->e), NULL);
        }
        for (int i = 0; i < n; i++) {
            const Item *e = &it[i];
            Span s = hold_item(e) ? hold.now : e->span;
            if (as_bar(e, s) || s.first < d0 || s.first > d0 + 6) continue;
            int c = s.first - d0, at = 0;
            while (at < n && taken[c * (n + 1) + at]) at++;
            if (at >= fits[c]) continue;
            taken[c * (n + 1) + at] = 1;
            per_day[c]++;
            Rect r = rect(q->x + (float)c * q->col + 4, y + 30 + (float)at * q->line, q->col - 7, q->line - 2);
            Id id = ID("mev%d-%lld", e->e->id, (long long)e->start);
            Hit h = live && !hold.kind ? ui_hit(ui, id, r) : (Hit){0};
            if (hold_item(e)) dl_shadow(ui->d, r, 5, 14, 4, t->shadow), dl_rect(ui->d, r, t->sheet, 5);
            written(ui, r, e, h.hover || hold_item(e), e->end <= now_t, q->col < 126);
            if (!live) continue;
            if (h.dragging && cal_can_edit(e->e)) hold_begin(HOLD_MOVE, e, e->span, day_under(q, grid, ui->mx - h.drag_dx, ui->my - h.drag_dy), 0);
            else item_hit(e, &h, r);
            if (cal_is_chosen(e) && ui_focus_visible(ui, cal.chosen_id = id)) ui_focus_ring(ui, r, 5);
            char when[128];
            span_text(when, sizeof when, e->span);
            ui_access(ui, id, r, "event", event_title(e->e), when);
        }
        for (int c = 0; c < 7; c++) {
            if (per_day[c] >= total[c]) continue;
            Rect r = rect(q->x + (float)c * q->col + 4, y + 30 + (float)fits[c] * q->line, q->col - 7, q->line - 2);
            if (r.y + r.h > y + q->row + 2) continue;
            Id id = ID("mmore%d", d0 + c);
            Hit h = live ? ui_hit(ui, id, r) : (Hit){0};
            if (h.hover) dl_rect(ui->d, r, t->hover, 5);
            const char *label = arena_printf(&ui->frame, tr("%d more"), total[c] - per_day[c]);
            ui_text(ui, inset(r, 5, 0), T_SMALL, h.hover ? t->text : t->text2, -1, label);
            if (live) ui_access(ui, id, r, "button", label, NULL);
            if (h.clicked) more.day = d0 + c, ui_popup_open(ui, fixed_id("month-more"), r);
        }
        // What is being made
        Span s;
        if ((hold.kind == HOLD_NEW && live && (s = hold.now, true)) || (live && cal_quick_span(&s)))
            if (s.first <= d0 + 6 && s.last >= d0) {
                Day a = MAX(s.first, d0), z = MIN(s.last, d0 + 6);
                ui_frame(ui, rect(q->x + (float)(a - d0) * q->col + 2, y + 2, (float)(z - a + 1) * q->col - 3, q->row - 3), 6, 1.5f);
            }
    }
}

// One month of numbers; always six weeks, so that what stands below stays where it is
static void small_page(UI *ui, const MonthGeo *q, Day month, bool live) {
    const Theme *t = ui->t;
    Day grid = week_first(month_first(month), cfg.week_monday), now = today();
    int this_month, count = q->rows * 7, n;
    day_split(month, NULL, &this_month, NULL);
    Item *it;
    n = items_drawn(grid, grid + count - 1, &it);
    Span made;
    bool making = live && cal_quick_span(&made);
    for (int i = 0; i < count; i++) {
        Day d = grid + i;
        int dom, m;
        day_split(d, NULL, &m, &dom);
        Rect cell = rect(q->x + (float)(i % 7) * q->col, q->y + (float)(i / 7) * q->row, q->col, q->row), wash = inset(cell, 2, 1);
        float cx = cell.x + cell.w / 2, cy = cell.y + q->row * .5f - 6;
        if (live && d == cal.day) dl_rect(ui->d, wash, t->select, 8);
        if (live) {
            Id id = ID("day%d", d);
            Hit h = ui_hit(ui, id, cell);
            if (h.hover && d != cal.day) dl_rect(ui->d, wash, t->hover, 8);
            if (h.clicked) cal_go(d, CAL_MONTH), cal_choose(NULL);
            if (h.double_clicked && cal_default()) {
                Span s = {.first = d, .last = d, .to = DAY_MIN, .all_day = true};
                cal_quick_open(cell, &s);
            }
            if (d == cal.day && ui_focus_visible(ui, id)) ui_focus_ring(ui, wash, 8); // one stop, the arrows go on from there
        }
        TextStyle st = ui_type(ui, T_BODY);
        if (d == now) st.weight = 600;
        const char *num = arena_printf(&ui->frame, "%d", dom);
        dl_label(ui->d, st, rect(cell.x, cy - 11, cell.w, 22), 0, m != this_month ? t->text3 : d < now ? t->text2 : t->text, num, (int)strlen(num));
        if (d == now) today_ring(ui, cx, cy, 13, false);
        int has = 0;
        Color ink[3];
        for (int k = 0; k < n; k++) {
            if (d < it[k].span.first || d > it[k].span.last || event_look(it[k].e) == LOOK_DECLINED) continue;
            if (has < 3) ink[has] = m == this_month ? it[k].ink : with_alpha(it[k].ink, .5f);
            has++;
        }
        int dots = MIN(has, 3);
        has += items_left_met(d);
        for (int k = 0; k < dots; k++) dl_circle(ui->d, cx + ((float)k - (float)(dots - 1) / 2) * 7, MIN(cy + 19, cell.y + q->row - 4), 2, ink[k]);
        if (making && d >= made.first && d <= made.last) ui_frame(ui, wash, 8, 1.5f);
        if (!live) continue;
        char name[96];
        day_text_long(name, sizeof name, d);
        if (d == cal.day) cal.day_id = ID("day%d", d);
        ui_access(ui, ID("day%d", d), cell, "button", name, has == 1 ? tr("1 event") : has ? arena_printf(&ui->frame, tr("%d events"), has) : NULL);
    }
}

void month_view(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Page pages[2];
    bool numbers = small(r);
    Rect below = r;
    r.h = month_height(r);
    cut_top(&below, r.h);
    MonthGeo q = {.week_w = numbers ? 0 : WEEK_W, .rows = 6, .line = ui_line(ui, 20)};
    Rect head = cut_top(&r, HEAD_H);
    Day grid = week_first(month_first(cal.day), cfg.week_monday);
    // Five weeks are enough for most months
    Day next = day_add_months(month_first(cal.day), 1);
    q.rows = numbers ? 6 : MAX(4, (next - grid + 6) / 7);
    q.x = r.x + q.week_w;
    q.col = (r.w - q.week_w) / 7;
    // The wheel and the keys go down the months; two fingers from side to side take them along
    bool across = cal.across;
    r.h -= numbers ? 6 : 0;
    int np = cal_pages(across ? r.w : r.h, pages);
    dl_push_clip(ui->d, head, 0);
    for (int p = 0; p < (across ? np : 1); p++)
        for (int c = 0; c < 7; c++) {
            int wd = day_weekday(grid + c);
            float x = q.x + (float)c * q.col + 9 + (across ? roundf(pages[p].shift * r.w) : 0);
            ui_text(ui, numbers ? rect(x - 9, head.y + 6, q.col, 22) : rect(x, head.y + 6, q.col - 12, 22), T_SMALL, t->text2, numbers ? 0 : -1, q.col > 120 ? weekday_name(wd) : weekday_short(wd));
        }
    dl_pop_clip(ui->d);
    ui_push_clip(ui, r, 0);
    for (int p = np - 1; p >= 0; p--) {
        MonthGeo g = q;
        Day pg = week_first(month_first(pages[p].day), cfg.week_monday), pn = day_add_months(month_first(pages[p].day), 1);
        g.rows = numbers ? 6 : MAX(4, (pn - pg + 6) / 7);
        g.row = r.h / (float)g.rows;
        g.y = r.y + (across ? 0 : roundf(pages[p].shift * r.h));
        if (across) g.x += roundf(pages[p].shift * r.w);
        ui_push_id(ui, (Id)p + 1);
        (numbers ? small_page : month_page)(ui, &g, pages[p].day, p == 0 && np == 1);
        ui_pop_id(ui);
    }
    q.y = r.y;
    q.row = r.h / (float)q.rows;
    ui_pop_clip(ui);
    if (numbers) {
        if (hold.kind) hold_cancel(); // the window became narrow in the middle of a drag
        dl_rect(ui->d, rect(below.x, below.y, below.w, 1), t->line, 0);
        cut_top(&below, 1);
        agenda_day_view(below, cal.day);
        return;
    }
    if (hold.kind && !hold.parked) {
        ui_capture_escape(ui);
        ui_track(ui);
        ui_cursor(ui, CUR_GRABBING);
        if (ui_key(ui, KEY_ESC, 0)) { hold_cancel(); return; }
        Day d = day_under(&q, grid, ui->mx, ui->my);
        if (hold.kind == HOLD_NEW) hold.now.first = MIN(hold.grab_day, d), hold.now.last = MAX(hold.grab_day, d), hold.moved = true;
        else {
            int by = d - hold.grab_day;
            hold.now = hold.was;
            hold.now.first += by;
            hold.now.last += by;
            hold.moved = by != 0;
        }
        if (hold_released(ui)) {
            int c = (hold.now.first - grid) % 7, row = (hold.now.first - grid) / 7;
            hold_end(rect(q.x + (float)c * q.col, q.y + (float)row * q.row, q.col, q.row));
        }
    }
    more_view(ui);
}
