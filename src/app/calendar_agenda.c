// The agenda: day after day as a diary tells it, and the free days between.
#include "app/calendar.h"
#include "app/shell.h"
#include <math.h>
#include <time.h>

enum { DAYS_AHEAD = 120, DAY_PAD = 18, FREE_H = 40, NOW_GAP = 13 };
static struct { Day from; Day shown_for; bool reveal; } g = {.from = INT32_MIN};

typedef struct { Day day; int first, n; float y, h; } DayPart; // n 0: free days, `first` of them

static float two_lines(void) { return 5 + ui_line(app.ui, 20) + ui_line(app.ui, 19); }
static float row_height(const Item *it) {
    const CalEvent *e = it->e;
    return event_place(e) || e->guests.n > 1 ? two_lines() : ui_line(app.ui, 30);
}
// Before which of today's events the present lies; -1 when all are over or none has begun
static int now_index(const Item *it, int n) {
    i64 now = time(NULL);
    for (int i = 0; i < n; i++) if (!cal_in_strip(&it[i]) && it[i].end > now) return i;
    return -1;
}
static int agenda_layout(UI *ui, Item **items, DayPart **parts, float *height) {
    Item *it;
    int n = items_drawn(g.from, g.from + DAYS_AHEAD, &it), k = 0;
    DayPart *v = arena_alloc(&ui->frame, (DAYS_AHEAD * 2 + 4) * sizeof *v);
    Item *flat = arena_alloc(&ui->frame, (size_t)(n * 4 + 1) * sizeof *flat);
    int m = 0, room = n * 4;
    float y = 8;
    int free_days = 0;
    Day now = today();
    for (Day d = g.from; d <= g.from + DAYS_AHEAD; d++) {
        int first = m;
        float h = 0;
        for (int pass = 0; pass < 2; pass++) // whole days first
            for (int i = 0; i < n && m < room; i++) {
                if (d < it[i].span.first || d > it[i].span.last || cal_in_strip(&it[i]) != (pass == 0)) continue;
                flat[m++] = it[i];
                h += row_height(&it[i]);
            }
        if (m == first && d != now) { free_days++; continue; }
        if (free_days) {
            v[k++] = (DayPart){.day = d - free_days, .first = free_days, .y = y, .h = FREE_H};
            y += FREE_H;
            free_days = 0;
        }
        v[k] = (DayPart){.day = d, .first = first, .n = MAX(m - first, 0), .y = y};
        if (m == first) v[k].n = -1, h = 30; // today, with nothing in it
        else if (d == now && now_index(flat + first, m - first) > 0) h += NOW_GAP;
        v[k].h = MAX(h, 44) + 2 * DAY_PAD;
        y += v[k++].h;
    }
    *items = flat;
    *parts = v;
    *height = y + 40;
    return k;
}
static void agenda_row(UI *ui, Rect r, const Item *it, Day d, bool narrow) {
    const Theme *t = ui->t;
    const CalEvent *e = it->e;
    i64 now = time(NULL);
    bool past = it->end <= now, struck = event_look(it) == LOOK_DECLINED, two = r.h > two_lines() - 4;
    Id id = ID("ag%d-%lld-%d", e->id, (long long)it->start, d);
    Hit h = ui_hit(ui, id, r);
    float ink = h.hover ? 1 : cal_is_chosen(it) ? 1.3f : 0;
    if (ink > 0) dl_rect(ui->d, r, cal_wash(e, ink), 8);
    if (cal_is_chosen(it) && ui_focus_visible(ui, cal.chosen_id = id)) ui_focus_ring(ui, r, 8); // one stop for Tab, the arrows go on from there
    item_hit(it, &h, r);
    cal_drawn(it, r);
    // Time, then what and where in the pen of its calendar
    char a[16], b[16], when[48];
    clock_text(a, sizeof a, it->span.from);
    clock_text(b, sizeof b, it->span.to);
    if (it->span.all_day || (d > it->span.first && d < it->span.last)) snprintf(when, sizeof when, "%s", tr("All day"));
    else if (d > it->span.first) snprintf(when, sizeof when, tr("until %s"), b);
    else if (it->span.first == it->span.last && !narrow) range_text(when, sizeof when, it->span.from, it->span.to);
    else snprintf(when, sizeof when, "%s", a);
    const char *all = tr("All day");
    TextStyle body = ui_type(ui, T_BODY);
    float tw = ui_line(ui, narrow ? cfg.clock24 ? 54 : 78 : cfg.clock24 ? 108 : 146);
    tw = MAX(tw, ceilf(text_width_l(ui->d, body, all, (int)strlen(all))) + 10); // the same in every row
    tw = MAX(tw, ceilf(text_width_l(ui->d, body, when, (int)strlen(when))) + 10);
    float x = r.x + 10, lh = two ? ui_line(ui, 20) : r.h, y = two ? r.y + 3 : r.y;
    ui_text(ui, rect(x, y, tw - 8, lh), T_BODY, past ? t->text3 : t->text2, -1, when);
    x += tw;
    Color pen = struck ? t->text2 : cal_pen(e, ink);
    float right = r.x + r.w - 8;
    int stamps = e->guests.n > 1 && !narrow ? MIN(e->guests.n, 5) : 0;
    for (int i = stamps - 1; i >= 0; i--) {
        Addr who = {e->guests.v[i].name, e->guests.v[i].email};
        right -= 26;
        stamp_view(rect(right, r.y + r.h / 2 - 13, 22, 26), &who, 0, 0);
    }
    if (e->rrule && *e->rrule && !narrow) right -= 24, dl_icon(ui->d, IC_REPEAT, right, r.y + r.h / 2 - 7, 14, t->text3);
    EventLook look = event_look(it);
    if (look == LOOK_WAITING || look == LOOK_MAYBE) {
        const char *s = tr(look == LOOK_WAITING ? "Not answered" : "Maybe");
        TextStyle st = ui_type(ui, T_SMALL);
        float w = text_width_l(ui->d, st, s, (int)strlen(s));
        right -= w + 12;
        ui_text(ui, rect(right, r.y, w + 4, r.h), T_SMALL, t->text2, -1, s);
    }
    label_struck(ui, medium(ui, T_BODY), rect(x, y, right - x - 12, lh), pen, event_title(e), struck);
    if (two) {
        const char *place = event_place(e);
        const char *line = place ? place : arena_printf(&ui->frame, tr("%d guests"), e->guests.n);
        ui_text(ui, rect(x, y + lh - 1, right - x - 12, ui_line(ui, 18)), T_SMALL, past ? t->text3 : t->text2, -1, line);
    }
    char whole[160];
    span_text(whole, sizeof whole, it->span); // with its day, which only stands above
    ui_access(ui, id, r, "event", event_title(e), whole);
}
void agenda_view(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    if (g.from == INT32_MIN || cal.day < g.from || cal.day > g.from + DAYS_AHEAD - 30) g.from = cal.day, g.shown_for = cal.day, *ui_scroll_offset(ui, ID("agenda")) = 0;
    Item *it;
    DayPart *p;
    float height;
    int n = agenda_layout(ui, &it, &p, &height);
    if (n == 1 && p[0].n == -1 && g.from == today()) {
        ui_empty(ui, r, IC_CALENDAR, tr("Nothing planned"), tr("Press c, then write what and when: “Lunch with Ana tomorrow 1pm”."));
        return;
    }
    if (g.shown_for != cal.day) {
        g.shown_for = cal.day;
        for (int i = 0; i < n; i++) if (p[i].day <= cal.day && (i == n - 1 || p[i + 1].day > cal.day)) {
            float room = MAX(0, height - r.h);
            ui_scroll_to(ui, ID("agenda"), MIN(p[i].y, room), r.h - 1);
        }
    }
    bool narrow = r.w < 560;
    float dw = narrow ? ui_line(ui, 60) : ui_line(ui, 148), line = ui_line(ui, 17), pad = narrow ? 10 : 20, max_w = 1080;
    Scroll s = ui_scroll_begin(ui, ID("agenda"), r, height);
    Day now = today();
    float w = MIN(r.w - 2 * pad, max_w), x = r.x + roundf((r.w - w) / 2);
    for (int i = 0; i < n; i++) {
        float y = r.y - *s.offset + p[i].y;
        if (y > r.y + r.h || y + p[i].h < r.y) continue;
        if (p[i].n == 0) {
            const char *text = p[i].first == 1 ? tr("A free day") : arena_printf(&ui->frame, tr("%d free days"), p[i].first);
            ui_text(ui, rect(x + dw + 10, y, w - dw, FREE_H), T_SMALL, t->text3, -1, text);
            continue;
        }
        if (i && p[i - 1].n != 0) dl_rect(ui->d, rect(x, y, w, 1), t->line, 0);
        else if (i) dl_rect(ui->d, rect(x, y, w, 1), t->line, 0), dl_rect(ui->d, rect(x, p[i - 1].y + r.y - *s.offset, w, 1), t->line, 0);
        int dom, m;
        day_split(p[i].day, NULL, &m, &dom);
        Id id = ID("agday%d", p[i].day);
        Rect dr = rect(x, y + DAY_PAD - 4, dw - 12, 48);
        Hit h = ui_hit(ui, id, dr);
        if (h.hover) dl_rect(ui->d, dr, t->hover, 8), ui_cursor(ui, CUR_POINTER);
        if (p[i].day == cal.day && ui_focus_visible(ui, id)) ui_focus_ring(ui, dr, 8);
        if (h.clicked) cal_go(p[i].day, CAL_DAY);
        char full[96];
        day_text_long(full, sizeof full, p[i].day);
        ui_access(ui, id, dr, "button", full, NULL);
        items_left_say(ui, ID("agleft%d", p[i].day), rect(x + 10, y + DAY_PAD + 46, dw - 20, ui_line(ui, 18)), p[i].day, -1);
        TextStyle big = ui_type(ui, narrow ? T_TITLE : T_HERO);
        big.weight = p[i].day == now ? 600 : 400;
        const char *num = arena_printf(&ui->frame, "%d", dom);
        float nw = text_width_l(ui->d, big, num, (int)strlen(num)), cy = y + DAY_PAD + 20;
        float nx = x + 10;
        dl_text(ui->d, big, nx, cy + big.size * .36f, p[i].day < now ? t->text2 : t->text, num, (int)strlen(num));
        if (p[i].day == now) today_ring(ui, nx + nw / 2, cy, narrow ? 17 : 22, false);
        if (!narrow) {
            ui_text(ui, rect(x + ui_line(ui, 60), cy - line, dw - 6 - ui_line(ui, 60), line), T_SMALL, p[i].day == now ? t->text : t->text2, -1, p[i].day == now ? tr("Today") : p[i].day == now + 1 ? tr("Tomorrow") : weekday_name(day_weekday(p[i].day)));
            ui_text(ui, rect(x + ui_line(ui, 60), cy, dw - 6 - ui_line(ui, 60), line), T_SMALL, t->text2, -1, month_name(m));
        } else ui_text(ui, rect(x + 10, cy + 19, dw - 14, 16), T_TINY, t->text2, -1, weekday_short(day_weekday(p[i].day)));
        float ry = y + DAY_PAD;
        if (p[i].n < 0) ui_text(ui, rect(x + dw + 10, ry + 5, w - dw, 30), T_BODY, t->text2, -1, tr("Nothing planned today"));
        int now_at = p[i].day == now && p[i].n > 0 ? now_index(it + p[i].first, p[i].n) : -1;
        for (int k = 0; k < p[i].n; k++) {
            const Item *e = &it[p[i].first + k];
            float h1 = row_height(e);
            // Where the day stands: between what was and what comes
            if (k == now_at && k > 0) {
                dl_circle(ui->d, x + dw + 3, ry + 5, 3, t->text);
                dl_rect(ui->d, rect(x + dw + 3, ry + 4.5f, w - dw - 3, 1), t->text, 0);
                ry += NOW_GAP;
            }
            agenda_row(ui, rect(x + dw, ry, w - dw, h1 - 2), e, p[i].day, narrow);
            ry += h1;
        }
    }
    if (*s.offset > height - r.h - 200 && n) {
        // The end of what was asked for: there is always a way on
        Rect b = rect(x + dw, r.y - *s.offset + height - 40, 140, 32);
        if (ui_button(ui, ID("agenda-on"), b, IC_NONE, tr("Show later days"), BTN_QUIET | BTN_LEFT_ALIGN)) cal.day = g.from + DAYS_AHEAD, g.from = cal.day, *s.offset = 0;
    }
    ui_scroll_end(ui, &s);
}
// What the month has no room for: the chosen day, with names in full
void agenda_day_view(Rect r, Day d) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Item *it;
    int n = items_drawn(d, d, &it), k = 0;
    const Item **v = arena_alloc(&ui->frame, (size_t)(n + 1) * sizeof *v);
    float height = 46;
    for (int pass = 0; pass < 2; pass++) // whole days first
        for (int i = 0; i < n; i++) if (cal_in_strip(&it[i]) == (pass == 0)) v[k++] = &it[i], height += row_height(&it[i]);
    if (items_left(d)) height += 30;
    Scroll s = ui_scroll_begin(ui, ID("agenda-day%d", d), r, height + 12);
    float x = r.x + 10, w = r.w - 20, y = r.y - *s.offset;
    char name[96];
    day_text_long(name, sizeof name, d);
    Rect head = rect(x + 10, y + 10, w - 20, 28);
    ui_text(ui, head, T_BODY_MED, t->text, -1, name);
    ui_access(ui, ID("agenda-day-name"), head, "heading", name, NULL);
    y += 46;
    if (!k) ui_text(ui, rect(x + 10, y, w - 20, 28), T_BODY, t->text2, -1, tr("Nothing planned"));
    for (int i = 0; i < k; i++) {
        float h = row_height(v[i]);
        agenda_row(ui, rect(x, y, w, h - 2), v[i], d, true);
        y += h;
    }
    items_left_say(ui, ID("agenda-day-left"), rect(x + 10, y, w - 20, 28), d, -1);
    ui_scroll_end(ui, &s);
}
bool agenda_step(int dir) {
    UI *ui = app.ui;
    Item *it;
    DayPart *p;
    float height;
    if (g.from == INT32_MIN) return false;
    int n = agenda_layout(ui, &it, &p, &height), total = 0, at = -1;
    for (int i = 0; i < n; i++) total += MAX(p[i].n, 0);
    for (int i = 0; i < total; i++) if (cal_is_chosen(&it[i]) && (at < 0 || dir > 0)) at = i;
    if (!total) return false;
    at = at < 0 ? 0 : CLAMP(at + dir, 0, total - 1);
    cal_choose(&it[at]);
    for (int i = 0; i < n; i++) {
        if (p[i].n <= 0 || at < p[i].first || at >= p[i].first + p[i].n) continue;
        g.shown_for = cal.day = p[i].day;
        ui_scroll_to(ui, ID("agenda"), p[i].y, p[i].h);
    }
    return true;
}
