// The list of conversations: rows with stamps under date headings, drawn only
// where they show, with hover, swipe, drag, selection and keyboard.
#include "app/calendar.h"
#include "app/compose.h"
#include "app/reader_look.h"
#include "app/shell.h"
#include "base/loop.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HEAD_H 32.0f  // a date heading
#define GUTTER 20.0f  // stamps, titles and headings begin here

// ── Where every row lies; kept until the mail or the view changes ─
typedef struct { int id; float y; } Row;
typedef struct { float y; char text[40]; } Head;
static struct {
    bool ready, searching, more, grouped;
    SearchPart part;
    int today;
    u64 version, key;
    Vec(Row) rows;
    Vec(Head) heads;
    float height, row_h;
} lay;
static Id list_id, menu_id;
static Rect list_rect;      // where the rows are, for events
#define GROUND ui_sub(list_id, 'G') // the same, as long as nothing lies over it: ui_ground
static int reveal, anchor;  // a row to bring into view; where a shift-click range begins
static bool by_keyboard;    // show the cursor
static bool by_tab;         // Tab came to the list: its place is shown on the open letter's row too
static bool wide;           // one line per row
static float place;         // where the next list that is shown begins

typedef struct { float pad, stamp_w, stamp_h, text_x; int previews; } Look;
static Look look(void) {
    Look k = {.pad = cfg.density == 0 ? 15 : cfg.density == 2 ? 7 : 11, .previews = cfg.density == 2 ? 0 : CLAMP(cfg.preview_lines, 0, 3)};
    if (wide) k.pad = cfg.density == 0 ? 10 : cfg.density == 2 ? 4 : 7, k.previews = 0;
    k.stamp_w = wide ? 25 : k.previews ? 36 : 30;
    k.stamp_h = wide ? 30 : k.previews ? 44 : 37;
    k.text_x = GUTTER + (cfg.show_stamps ? k.stamp_w + 12 : 16);
    return k;
}
static float row_height(void) {
    Look k = look();
    float s = app.ui->text_scale;
    return roundf(wide ? k.pad * 2 + MAX(30, 20 * s) : k.pad * 2 + 40 * s + 18 * s * (float)k.previews);
}

static int day_number(i64 t) { // local days, to tell today from yesterday
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    tm.tm_hour = 12, tm.tm_min = tm.tm_sec = 0, tm.tm_isdst = -1;
    return (int)((mktime(&tm) + 43200) / 86400);
}
static i64 row_date(const Email *e) {
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    if (b && b->role == ROLE_SNOOZED && e->snooze_until) return e->snooze_until;
    if (b && b->role == ROLE_SCHEDULED && e->send_at) return e->send_at;
    return e->date;
}
// Snoozed and scheduled letters stand in the order in which they come back or go, the next one first
typedef struct { int id; i64 date; bool pinned; } Planned;
static int by_plan_date(const void *a, const void *b) {
    const Planned *x = a, *y = b;
    return x->date != y->date ? (x->date > y->date) - (x->date < y->date) : x->id - y->id;
}
// The heading for a date, and from when to when the same one holds: a hundred
// thousand rows then cost a few dozen calendar computations
typedef struct { char name[40]; i64 from, to; } Group;
static i64 midnight(const struct tm *n, int days_ago) {
    struct tm d = *n;
    d.tm_mday -= days_ago;
    d.tm_hour = d.tm_min = d.tm_sec = 0, d.tm_isdst = -1;
    return mktime(&d);
}
static Group group_of(i64 t, const struct tm *n) {
    Group g;
    if (t >= midnight(n, -2) && t < midnight(n, -7)) { // a day of the week to come goes by its name
        time_t at = (time_t)t;
        struct tm day;
        localtime_r(&at, &day);
        g.from = midnight(&day, 0), g.to = midnight(&day, -1);
        snprintf(g.name, sizeof g.name, "%s", tr_weekday(day.tm_wday, false));
        return g;
    }
    int weekday = cfg.week_monday ? (n->tm_wday + 6) % 7 : n->tm_wday; // days of this week that are over
    const struct { const char *name; int from, to; } near[] = { // in days before today; from is not included in to
        {tr("Later"), INT32_MIN, -7}, {tr("Tomorrow"), -1, -2}, {tr("Today"), 0, -1}, {tr("Yesterday"), 1, 0}, {tr("This week"), weekday, 1}, {tr("Last week"), weekday + 7, MAX(weekday, 1)},
    };
    for (int i = 0; i < COUNT(near); i++) {
        g.from = i ? midnight(n, near[i].from) : midnight(n, near[i].to);
        g.to = i ? midnight(n, near[i].to) : INT64_MAX;
        if (t < g.from || t >= g.to) continue;
        snprintf(g.name, sizeof g.name, "%s", near[i].name);
        return g;
    }
    time_t tt = (time_t)t;
    struct tm d;
    if (!localtime_r(&tt, &d)) d = *n;
    struct tm first = {.tm_year = d.tm_year, .tm_mon = d.tm_mon, .tm_mday = 1, .tm_isdst = -1}, next = {.tm_year = d.tm_year, .tm_mon = d.tm_mon + 1, .tm_mday = 1, .tm_isdst = -1};
    g.from = mktime(&first);
    g.to = MIN((i64)mktime(&next), midnight(n, weekday + 7));
    if (d.tm_year == n->tm_year) snprintf(g.name, sizeof g.name, "%s", tr_month(d.tm_mon, false));
    else snprintf(g.name, sizeof g.name, "%s %d", tr_month(d.tm_mon, false), d.tm_year + 1900);
    return g;
}

static bool *selection_map(int *n) { // to look many rows up in it: by id, of n
    int most = 0;
    for (int i = 0; i < app.selected.n; i++) most = MAX(most, app.selected.v[i]);
    bool *is = xcalloc((size_t)most + 1, sizeof *is);
    for (int i = 0; i < app.selected.n; i++) is[MAX(app.selected.v[i], 0)] = true;
    *n = most + 1;
    return is;
}

static bool rows_new; // since the selection was compared with them
static void selection_true(void) { // rows that are gone cannot stay selected
    if (!rows_new || app_lent()) return; // the selection is the main window's
    rows_new = false;
    if (!app.selected.n) return;
    int n = 0;
    bool *is = selection_map(&n);
    app.selected.n = 0;
    for (int i = 0; i < lay.rows.n; i++) if (lay.rows.v[i].id < n && is[lay.rows.v[i].id]) vec_push(&app.selected, lay.rows.v[i].id);
    free(is);
}
static void layout(void) {
    if (!app.ui) return;
    rows_kind();
    app.query.search = app.search[0] ? app.search : NULL;
    i64 now = (i64)time(NULL);
    int today = day_number(now);
    float rh = row_height();
    struct { int box, account, sort, asc, threads, label, today, grouped, week; u32 filter; float rh; } k;
    memset(&k, 0, sizeof k);
    k.box = app.query.box, k.account = app.query.account, k.sort = app.query.sort, k.asc = app.query.ascending, k.threads = app.query.threads;
    k.label = app.query.label, k.filter = app.query.filter, k.rh = rh, k.today = today, k.grouped = cfg.group_by_date, k.week = cfg.week_monday;
    u64 key = hash_bytes(&k, sizeof k, hash_str(app.search)) * 31 + hash_str(cfg.language); // the headings are words
    if (lay.ready && lay.key == key && lay.version == mail_version()) { selection_true(); return; }
    List l = mail_list(&app.query);
    lay.ready = true, lay.key = key, lay.version = mail_version();
    lay.searching = l.searching, lay.part = l.part, lay.more = l.more, lay.row_h = rh, lay.today = today;
    lay.rows.n = lay.heads.n = 0;
    time_t tt = (time_t)now;
    struct tm n;
    localtime_r(&tt, &n);
    bool grouped = lay.grouped = cfg.group_by_date && app.query.sort == SORT_DATE;
    float y = grouped ? 0 : 4;
    Mailbox *in = app.query.box > 0 ? box_get(app.query.box) : NULL;
    bool by_plan = in && (in->role == ROLE_SNOOZED || in->role == ROLE_SCHEDULED); // dated by when they come or go, not by when they came
    char last[40] = "";
    Group group = {.from = 1};
    vec_room(&lay.rows, l.n);
    Planned *plan = NULL;
    if (by_plan && app.query.sort == SORT_DATE) {
        plan = xmalloc(((size_t)l.n + 1) * sizeof *plan);
        for (int i = 0; i < l.n; i++) {
            plan[i] = (Planned){.id = l.v[i]};
            mail_list_row(i, &plan[i].date, &plan[i].pinned);
            const Email *e = app.query.threads ? row_email(l.v[i]) : email_get(l.v[i]);
            if (e) plan[i].date = row_date(e);
        }
        if (l.n) qsort(plan, (size_t)l.n, sizeof *plan, by_plan_date);
        if (app.query.ascending) for (int i = 0; i < l.n / 2; i++) { Planned x = plan[i]; plan[i] = plan[l.n - 1 - i], plan[l.n - 1 - i] = x; }
    }
    for (int pass = 0; pass < 2; pass++) { // pinned ones first
        bool begins = true; // a run under another heading may begin here
        for (int i = 0; i < l.n; i++) { // all of them, for every change: nothing slow in here
            i64 date = 0;
            bool pinned = false;
            int id = plan ? plan[i].id : l.v[i];
            if (plan) date = plan[i].date, pinned = plan[i].pinned;
            else if (!mail_list_row(i, &date, &pinned)) break;
            if ((pinned && !app.search[0]) == (pass == 1)) continue;
            if (pass && grouped) {
                if (date < group.from || date >= group.to) group = group_of(date, &n), begins = true;
            }
            if (begins) {
                const char *name = !pass ? tr("Pinned") : grouped ? group.name : "";
                begins = false;
                if (name[0] && strcmp(name, last)) {
                    Head h = {.y = y};
                    snprintf(h.text, sizeof h.text, "%s", name);
                    vec_push(&lay.heads, h);
                    y += HEAD_H;
                    snprintf(last, sizeof last, "%s", name);
                } else if (!name[0] && last[0]) y += 12, last[0] = 0; // pinned ones, then the rest without headings
            }
            lay.rows.v[lay.rows.n++] = (Row){id, y};
            y += rh;
        }
    }
    free(plan);
    lay.height = y;
    rows_new = true;
    selection_true();
}
static int row_index(int id) {
    for (int i = 0; i < lay.rows.n; i++) if (lay.rows.v[i].id == id) return i;
    return -1;
}
static int first_visible(float y) {
    int lo = 0, hi = lay.rows.n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (lay.rows.v[mid].y + lay.row_h < y) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// ── What others ask the list ────────────────────────────────────
int row_of_thread(int thread) {
    layout();
    if (app.query.threads) return row_index(thread) >= 0 ? thread : 0;
    if (app.cursor && row_thread(app.cursor) == thread) return app.cursor;
    Thread *t = thread_get(thread);
    for (int i = t ? t->emails.n - 1 : -1; i >= 0; i--) if (row_index(t->emails.v[i]) >= 0) return t->emails.v[i];
    return 0;
}
int list_neighbour(int id, int dir) {
    layout();
    int i = row_index(id);
    if (i < 0) return 0;
    i += dir;
    return i >= 0 && i < lay.rows.n ? lay.rows.v[i].id : 0;
}
int list_after_selection(int id, int dir) {
    layout();
    int i = row_index(id), n = 0, found = 0;
    bool *is = selection_map(&n);
    if (i < 0 && app.selected.n) i = row_index(app.selected.v[0]);
    for (i += dir; !found && i >= 0 && i < lay.rows.n; i += dir)
        if (lay.rows.v[i].id >= n || !is[lay.rows.v[i].id]) found = lay.rows.v[i].id;
    free(is);
    return found;
}
static struct { int id; double at; } brought; // a row that is being scrolled into view
void list_reveal(int id) { reveal = id, brought.id = id, brought.at = now_s(); }
bool list_in_sight(int id) { // it is in sight, or on its way there
    layout();
    const int i = row_index(id);
    if (i < 0 || list_rect.h <= 0 || !list_id || (brought.id == id && now_s() - brought.at < .5)) return true;
    const float y = lay.rows.v[i].y + lay.row_h / 2 - *ui_scroll_offset(app.ui, list_id);
    return y >= 0 && y < list_rect.h;
}
bool list_empty(void) { layout(); return !lay.rows.n && !lay.searching; }
bool list_has(int id) { layout(); return row_index(id) >= 0; }
float list_place(void) { return app.ui && list_id ? *ui_scroll_offset(app.ui, list_id) : 0; }
void list_place_set(float y) { place = y; }
void list_top(void) { if (app.ui && list_id) ui_scroll_to(app.ui, list_id, 0, 1); }

static bool selected(int id) {
    for (int i = 0; i < app.selected.n; i++) if (app.selected.v[i] == id) return true;
    return false;
}
static Vec(int) chosen_before; // what a range is added to: the selection when its anchor was set
static void keep_chosen(void) {
    chosen_before.n = 0;
    for (int i = 0; i < app.selected.n; i++) vec_push(&chosen_before, app.selected.v[i]);
}
void list_select_toggle(int id) {
    anchor = id;
    int n = app.selected.n;
    for (int i = 0; i < app.selected.n; i++) if (app.selected.v[i] == id) { vec_del(&app.selected, i); break; }
    if (app.selected.n == n) vec_push(&app.selected, id);
    keep_chosen();
}
void list_select_all(void) {
    layout();
    app.selected.n = 0;
    for (int i = 0; i < lay.rows.n; i++) vec_push(&app.selected, lay.rows.v[i].id);
}
static void select_range(int from, int to) {
    int a = row_index(from), b = row_index(to);
    if (a < 0) a = b;
    if (b < 0) return;
    if (!app.selected.n) chosen_before.n = 0;
    app.selected.n = 0;
    for (int i = 0; i < chosen_before.n; i++) {
        int k = row_index(chosen_before.v[i]);
        if (k >= 0 && (k < MIN(a, b) || k > MAX(a, b))) vec_push(&app.selected, chosen_before.v[i]);
    }
    for (int i = MIN(a, b); i <= MAX(a, b); i++) vec_push(&app.selected, lay.rows.v[i].id);
}
void list_stale(void) { lay.ready = false; }
void list_focus(void) { // the keyboard is here now: one ring in the window, not two
    if (app_lent()) return; // not in this window
    by_keyboard = true;
    if (app.ui && list_id && !ui_has_focus(app.ui, list_id)) ui_focus(app.ui, list_id);
}
int list_ringed(void) {
    if (app_lent() || !by_keyboard || !app.query.threads || app.view != VIEW_MAIL || !app.thread || shell_single()) return 0;
    return app.cursor && app.cursor != app.thread && list_has(app.cursor) ? app.cursor : 0;
}
static void cursor_to(int i, bool extend) {
    if (!lay.rows.n) return;
    int before = app.cursor;
    app.cursor = lay.rows.v[CLAMP(i, 0, lay.rows.n - 1)].id;
    list_focus();
    list_reveal(app.cursor);
    if (extend) {
        if (!app.selected.n) anchor = before ? before : app.cursor;
        select_range(anchor, app.cursor);
    }
}
void list_move(int dir, bool extend) {
    layout();
    int i = row_index(app.cursor);
    cursor_to(i < 0 ? 0 : i + dir, extend);
}
void list_page(int dir) {
    layout();
    cursor_to(row_index(app.cursor) + dir * MAX(1, (int)(list_rect.h / lay.row_h) - 1), false);
}
void list_edge(int dir) {
    layout();
    cursor_to(dir < 0 ? 0 : lay.rows.n - 1, false);
}
static void open_row(int id) {
    int thread = row_thread(id);
    if (!thread) return;
    app.cursor = id;
    open_thread(thread);
}
void list_open_cursor(void) {
    layout();
    if (row_index(app.cursor) < 0 && lay.rows.n) app.cursor = lay.rows.v[0].id;
    if (app.cursor) open_row(app.cursor);
}

// ── Swipe and pull, from the touchpad ───────────────────────────
#define SWIPE_FAR 88.0f
#define PULL_FAR 56.0f
#define FLY_S .12  // a row that is let go past the threshold flies on for so long
#define SLIDE_S .16f // and the others need this to close the gap
static struct { int row; float dx, sum_x, sum_y, pull; bool decided, sideways; double back; float from; int fly; double flown; } sw; // fly: the command that comes when the row is out
static struct { float y; Color color; double t0; } gap; // where a row flew off, still in its colour while it closes

static Color swipe_color(int cmd) {
    switch (cmd) {
    case CMD_ARCHIVE: return 0xFF23806B;
    case CMD_TRASH: return 0xFFC8385A;
    case CMD_SNOOZE: return 0xFFB9791F;
    case CMD_SPAM: return 0xFFA94F35;
    case CMD_LABEL: case CMD_MOVE: return 0xFF7B4A8E;
    default: return 0xFF2C5F93;
    }
}
static int swipe_meant(float dx) { // nothing where it may not be done with this letter
    int cmd = dx < 0 ? cfg.swipe_left : cfg.swipe_right;
    return cmd && (!sw.row || cmd_enabled_on((Cmd)cmd, sw.row)) ? cmd : 0;
}
static int swipe_cmd(void) { return swipe_meant(sw.dx); }
static void swipe_calm(void) { // back to where it was, and nothing happens
    if (sw.sideways) sw.from = sw.dx, sw.back = app.ui->now;
    sw.pull = 0;
    sw.decided = sw.sideways = false;
    sw.sum_x = sw.sum_y = 0;
    ui_repaint(app.ui);
}
static bool row_waits(int row) { // nothing of it has left yet: it can only be taken back
    int *v, n = outbox_count() ? row_targets(row, &v) : 0;
    for (int i = 0; i < n; i++) if (!outbox_for(v[i]).id) return false;
    return n > 0;
}
static void swipe_out(void *user) { // the row has left the screen: now it leaves the list
    (void)user;
    int cmd = sw.fly, row = sw.row;
    sw.fly = sw.row = 0;
    if (!cmd || !app.ui) return;
    int i = row_index(row);
    float y = i >= 0 ? lay.rows.v[i].y : 0;
    cmd_run_on((Cmd)cmd, row);
    layout();
    if (i >= 0 && row_index(row) < 0) gap.y = y, gap.color = swipe_color(cmd), gap.t0 = now_s(); // else it stays, and comes back
    ui_repaint(app.ui);
}
bool list_busy(void) { return sw.fly || sw.sideways || sw.pull > 0; }
static void swipe_end(void) { // the fingers were lifted
    int cmd = sw.sideways && sw.row && fabsf(sw.dx) >= SWIPE_FAR ? swipe_cmd() : 0, row = sw.row;
    bool pulled = sw.pull >= PULL_FAR;
    swipe_calm();
    if (cmd && cmd_goes_at_once((Cmd)cmd, row) && !row_waits(row) && !cfg.reduce_motion) {
        sw.fly = cmd, sw.flown = app.ui->now, sw.back = 0;
        loop_timer(FLY_S, swipe_out, NULL);
    } else if (cmd) cmd_run_on((Cmd)cmd, row);
    if (pulled) cmd_run(CMD_REFRESH);
}

static void drag_leaves(void);
static void loading_said(void *user) { (void)user; } // only to take that message away again
static struct { Buf uris; int next, turn; bool busy, whole, outside; } away; // the files of rows that are dragged out; turn: which drag an answer belongs to
static bool went_out; // rows of ours are on their way to another program, until the next press
bool list_event(const Event *e) {
    UI *ui = app.ui;
    if (e->type == EV_BUTTON && e->down) went_out = false;
    if (e->type == EV_KEY && e->down && e->key == KEY_TAB) by_keyboard = by_tab = false; // until it comes back to the list
    if (e->type == EV_BUTTON && e->down && list_ringed()) by_keyboard = false; // the pointer means what is in front, not the ring
    if (app.view != VIEW_MAIL || !list_id || (shell_single() && app.thread)) return false; // not on the screen
    // Fingers that rest keep the row where it is, however long. Anything else that comes meanwhile says that the end of
    // the swipe was lost: then it springs back and does nothing
    if (e->type == EV_CANCEL) { // nobody has lifted the fingers
        if (sw.sideways || sw.pull > 0) swipe_calm();
        sw.decided = false, sw.sum_x = sw.sum_y = 0;
        return false;
    }
    if ((sw.sideways || sw.pull > 0) && (e->type == EV_MOTION || e->type == EV_BUTTON || e->type == EV_LEAVE || e->type == EV_KEY)) swipe_calm();
    if (ui_dragging(ui, "emails")) {
        bool beside = e->type == EV_LEAVE || (e->type == EV_MOTION && (e->x < 0 || e->y < 0 || e->x >= ui->w || e->y >= ui->h));
        if (beside && !away.outside) drag_leaves();
        else if (e->type == EV_MOTION && !beside) away.outside = false;
        else if (e->type == EV_BUTTON && !e->down && away.outside && away.busy) ui_toast(ui, tr("Still loading. Drag it out again in a moment."), NULL, loading_said, NULL);
        if (beside) return false;
    }
    if (e->type != EV_SCROLL || !e->smooth) return false;
    if (sw.fly) return true; // one at a time
    if (e->stop) {
        bool ours = sw.sideways || sw.pull > 0;
        swipe_end();
        return ours;
    }
    const bool here = ui_reaches(ui, GROUND, e->x, e->y);
    if (!here && !sw.sideways) return false;
    float *offset = ui_scroll_offset(ui, list_id);
    if (!sw.sideways && offset && *offset <= 0 && (e->dy < 0 || sw.pull > 0) && fabsf(e->dy) >= fabsf(e->dx)) {
        sw.pull = CLAMP(sw.pull - e->dy * .5f, 0, 84);
        ui_repaint(ui);
        return true;
    }
    if (!sw.decided) {
        sw.sum_x += e->dx, sw.sum_y += e->dy;
        if (fabsf(sw.sum_x) + fabsf(sw.sum_y) < 6) return fabsf(sw.sum_x) > fabsf(sw.sum_y);
        sw.decided = true;
        sw.sideways = fabsf(sw.sum_x) > 1.5f * fabsf(sw.sum_y);
        if (sw.sideways) {
            float y = e->y - list_rect.y + (offset ? *offset : 0);
            int i = first_visible(y);
            sw.row = i < lay.rows.n && y >= lay.rows.v[i].y ? lay.rows.v[i].id : 0;
            sw.dx = -sw.sum_x;
        }
    } else if (sw.sideways) {
        sw.dx -= e->dx;
        int cmd = swipe_cmd();
        if (!cmd) sw.dx *= .3f;
    }
    if (sw.sideways) ui_repaint(ui);
    return sw.sideways;
}

// The rows being dragged left the window: hand them to the compositor as files
void handed_dir(char *out, int n); // reader_data.c: files handed to other programs
void file_safe_name(char *out, int n, const char *name); // reader_data.c
char *path_to_uri(const char *path); // sys/uri.c
static bool drag_dir(char *out, size_t max, int pid) {
    char root[1024];
    handed_dir(root, sizeof root);
    return snprintf(out, max, "%s/drag-%d", root, pid) < (int)max;
}
static void drag_dir_remove(int pid) {
    char dir[1200], path[1500];
    int fd = drag_dir(dir, sizeof dir, pid) ? open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return; }
    for (struct dirent *e; (e = readdir(d));) if (str_ends(e->d_name, ".eml") && snprintf(path, sizeof path, "%s", e->d_name) > 0) unlinkat(fd, path, 0);
    closedir(d);
    rmdir(dir);
}
void list_clean_up(void) { drag_dir_remove((int)getpid()); }
static void sweep_dead(void) { // of runs that ended without cleaning up
    char root[1024];
    handed_dir(root, sizeof root);
    DIR *d = opendir(root);
    for (struct dirent *e; d && (e = readdir(d));) {
        int pid = 0, used = 0;
        if (sscanf(e->d_name, "drag-%d%n", &pid, &used) == 1 && !e->d_name[used] && pid > 0 && kill(pid, 0) && errno == ESRCH) drag_dir_remove(pid);
    }
    if (d) closedir(d);
}

// The letters of the drag. Other programs want files, and a letter may still lie on the server: they are fetched when the
// pointer leaves the window, and the drag goes out as soon as all of them are there, never before
static Vec(int) dragged;
int list_dragged(const int **v) { *v = dragged.v; return ui_dragging(app.ui, "emails") ? dragged.n : 0; }
static void drag_begun(const int *v, int n) {
    bool same = n == dragged.n && !memcmp(v, dragged.v, (size_t)n * sizeof *v);
    away.outside = false;
    if (same && (away.busy || away.whole)) return; // the second try finds what the first one fetched
    away.turn++, away.next = 0, away.busy = away.whole = false, away.uris.n = 0;
    dragged.n = 0;
    for (int i = 0; i < n; i++) vec_push(&dragged, v[i]);
}
static bool out_dir(char *dir, size_t max) { // ours alone, or not at all
    char root[1024];
    struct stat st;
    handed_dir(root, sizeof root);
    return make_dirs(root) && drag_dir(dir, max, (int)getpid()) && (!mkdir(dir, 0700) || errno == EEXIST) && !lstat(dir, &st) && S_ISDIR(st.st_mode) && st.st_uid == getuid();
}
static void hand_over(void) {
    UI *ui = app.ui;
    const Email *one = email_get(dragged.v[0]);
    const char *text = dragged.n > 1 ? arena_printf(&ui->frame, tr("%d letters"), dragged.n) : one && one->subject && *one->subject ? one->subject : tr("(no subject)");
    Image *im = drag_image(text);
    ui_toast_drop(ui, loading_said);
    ui_event(ui, &(Event){.type = EV_BUTTON, .x = -1, .y = -1, .button = BTN_LEFT, .down = false, .clicks = 1}); // our own drag ends here
    u64 token[2];
    random_bytes(token, sizeof token);
    char ours[64]; // for when it comes back: then it is dropped on a mailbox or a time like one that never left. A name for this one drag, and nothing else: which letters it is about only we know
    snprintf(ours, sizeof ours, "application/x-fosta-%016lx%016lx", token[0], token[1]);
    ui_drag_back(ui, "emails", ours, dragged.v, (size_t)dragged.n * sizeof *dragged.v);
    drag_start(app.win, (ClipItem[]){{"text/uri-list", away.uris.p, away.uris.n}, {ours, "", 0}}, 2, im, NULL, NULL);
    went_out = true;
    image_free(im);
}
// The name of the file: the subject and the day. No number of ours, which would say how many letters somebody has; of two that
// are alike the second gets (2). The same letter has the same name again as long as Fosta runs
static Vec(struct { int email; char *path; }) named;
static const char *out_path(const Email *e, const char *dir) {
    for (int i = 0; i < named.n; i++) if (named.v[i].email == e->id) return named.v[i].path;
    char name[160], path[1400];
    int y, m, d;
    file_safe_name(name, sizeof name, e->subject && *e->subject ? e->subject : tr("(no subject)"));
    day_split(day_of(e->date, NULL, NULL), &y, &m, &d);
    for (int k = 1; k < 10000; k++) {
        const char *more = k > 1 ? arena_printf(&app.ui->frame, " (%d)", k) : "";
        if (snprintf(path, sizeof path, "%s/%s %04d-%02d-%02d%s.eml", dir, name, y, m, d, more) >= (int)sizeof path) return NULL;
        bool free_ = true;
        for (int i = 0; i < named.n; i++) free_ &= !str_ieq(named.v[i].path, path);
        if (!free_) continue;
        vec_push(&named, ((typeof(*named.v)){e->id, xstrdup(path)}));
        return named.v[named.n - 1].path;
    }
    return NULL;
}
static void out_next(void *turn);
static void out_got(const void *data, size_t n, const char *err, void *turn) {
    if ((int)(intptr_t)turn != away.turn || !away.busy) return; // of a drag that is over
    const Email *e = email_get(dragged.v[away.next]);
    char dir[1200];
    if (!err && e && out_dir(dir, sizeof dir)) {
        const char *path = out_path(e, dir);
        if (path && write_file(path, data, n, 0600)) {
            char *uri = path_to_uri(path);
            buf_fmt(&away.uris, "%s\r\n", uri);
            free(uri);
            away.next++;
            loop_post(out_next, turn);
            return;
        }
    }
    away.busy = false; // one that is missing without a word would be worse than none
    if (app.ui && away.outside) ui_toast(app.ui, dragged.n > 1 ? tr("Not every letter could be loaded, so none went out.") : tr("The letter could not be loaded."), NULL, NULL, NULL);
}
static void out_next(void *turn) {
    if ((int)(intptr_t)turn != away.turn || !away.busy) return;
    if (away.next < dragged.n) { mail_source(dragged.v[away.next], out_got, turn); return; }
    away.busy = false, away.whole = true;
    if (app.ui && away.outside && ui_dragging(app.ui, "emails")) hand_over();
}
static void drag_leaves(void) {
    away.outside = true;
    if (away.whole) { hand_over(); return; }
    if (away.busy || !dragged.n) return;
    sweep_dead();
    away.busy = true, away.next = 0, away.uris.n = 0;
    out_next((void *)(intptr_t)away.turn);
}

// Files from another program over r: true while they are there. Dropped, they go into box. What we handed out
// ourselves and comes back is no new mail
bool list_take_files(Rect r, int box) {
    UI *ui = app.ui;
    size_t n;
    if (went_out || ui_dragging(ui, "emails")) return false;
    const u64 was = ui_drop_for(ui, 1 + (u64)(i64)box);
    const bool over = ui_drag_over(ui, r, "text/uri-list");
    const char *uris = over ? ui_drop(ui, r, "text/uri-list", &n) : NULL;
    ui_drop_for(ui, was);
    if (!over) return false;
    if (!uris) return true;
    char root[1024];
    handed_dir(root, sizeof root);
    char *own = path_to_uri(root);
    if (n && !strstr(uris, own)) files_dropped(uris, n, box);
    free(own);
    return false;
}

// ── One row ─────────────────────────────────────────────────────
static bool is_me(const Addr *a, int account) { // of the account the letter lies in: the other one may be somebody else's
    Account *acc = account_get(account);
    if (!acc) return false;
    if (str_ieq(acc->email, a->email)) return true;
    for (int k = 0; k < acc->identities.n; k++) if (str_ieq(acc->identities.v[k].email, a->email)) return true;
    return false;
}
static size_t first_name(const char *name) {
    if (strchr(name, '@')) return strcspn(name, "@");
    size_t n = strcspn(name, " ");
    return n > 1 ? n : strlen(name);
}
// Who the row is about: the people writing, or for our own letters the people written to. The stamp is that of the
// sender of a letter, or of somebody written to. A forged letter is by nobody we know, nor by us
static bool by_me(const Email *e) { return e->from.n && is_me(&e->from.v[0], e->account) && !letter_forged(e); }
typedef struct { const Addr *to; const Email *from; } Stamp;
static const char *row_people(const Thread *t, const Email *e, Stamp *stamp) {
    UI *ui = app.ui;
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    bool ours = b && (b->role == ROLE_SENT || b->role == ROLE_DRAFTS || b->role == ROLE_SCHEDULED);
    *stamp = (Stamp){.from = e};
    if (ours || (by_me(e) && (!t || t->emails.n == 1))) {
        if (!e->to.n) return b && b->role == ROLE_DRAFTS ? tr("No recipient yet") : tr("Me");
        *stamp = (Stamp){.to = &e->to.v[0]};
        const char *who = person_name(e->to.v[0].email, e->to.v[0].name);
        return e->to.n > 1 ? arena_printf(&ui->frame, tr("To %s and %d more"), who, e->to.n - 1) : arena_printf(&ui->frame, tr("To %s"), who);
    }
    if (!t || t->emails.n < 2) return sender_name(e);
    const Email *who[4];
    int n = 0;
    for (int i = t->emails.n - 1; i >= 0 && n < 4; i--) { // the newest first
        const Email *m = email_get(t->emails.v[i]);
        if (!m || !m->from.n) continue;
        bool seen = false;
        for (int k = 0; k < n; k++) seen |= str_ieq(who[k]->from.v[0].email, m->from.v[0].email);
        if (!seen) who[n++] = m;
    }
    for (int k = 0; k < n; k++) if (!by_me(who[k])) { stamp->from = who[k]; break; }
    if (n == 1) return by_me(who[0]) ? tr("Me") : sender_name(who[0]);
    Buf b2 = {0};
    for (int k = 0; k < n; k++) if (by_me(who[k])) { // we come last: a row is about the others
        const Email *me = who[k];
        for (int j = k; j + 1 < n; j++) who[j] = who[j + 1];
        who[n - 1] = me;
        break;
    }
    for (int k = 0; k < n; k++) {
        const char *name = by_me(who[k]) ? tr("me") : sender_name(who[k]);
        if (b2.n) buf_str(&b2, ", ");
        buf_add(&b2, name, by_me(who[k]) ? strlen(name) : first_name(name));
    }
    char *out = arena_strndup(&ui->frame, b2.p ? b2.p : "", b2.n);
    buf_free(&b2);
    return out;
}

// The words of a search get a wash of yellow where they show
static void mark_hits(Rect r, TextStyle st, const char *s) {
    if (!app.search[0]) return;
    UI *ui = app.ui;
    char q[512];
    snprintf(q, sizeof q, "%s", app.search);
    for (char *save, *w = strtok_r(q, " \"", &save); w; w = strtok_r(NULL, " \"", &save)) {
        if (strchr(w, ':') || *w == '-' || !w[1] || !strcmp(w, "OR")) continue;
        const char *at = s;
        for (int i = 0; i < 4 && (at = str_ifind(at, w)); i++) {
            float x = text_width_l(ui->d, st, s, (int)(at - s)), ww = text_width_l(ui->d, st, at, (int)MIN(strlen(w), strlen(at)));
            if (x + ww > r.w - 12) break;
            dl_rect(ui->d, rect(r.x + x - 1, r.y + r.h / 2 - 9, ww + 2, 18), ui->t->find, 3);
            at += strlen(w);
            if (at > s + strlen(s)) break;
        }
    }
}
// The words around the one that was looked for, when a row does not show it by itself. In a conversation it
// may stand in any letter: the newest one that has it
// The text as one line: blanks of every kind and in every number are one, and what nobody sees is left out
static void one_line(const char *s, size_t n, Buf *out) {
    const char *end = s + n;
    bool blank = false;
    while (s < end) {
        const char *at = s;
        u32 c = utf8_next(&s, end);
        if (c == 0xAD || c == 0x34F || (c >= 0x200B && c <= 0x200F) || (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF) continue;
        if (c <= ' ' || c == 0xA0 || cp_is_space(c)) { blank = out->n > 0; continue; }
        if (blank) buf_ch(out, ' ');
        blank = false;
        buf_add(out, at, (size_t)(s - at));
    }
}
static bool words_around(const char *text, const char *word, Buf *out) { // text: as one_line makes it
    const char *at = text ? str_ifind(text, word) : NULL, *from = at;
    if (!at) return false;
    for (int n = 0; from > text && n < 18; n++) from = text + utf8_prev(text, (int)(from - text)); // a few words before it, so that it shows in a narrow row too
    while (from < at && from > text && from[-1] != ' ') from++; // whole words
    if (from > text) buf_str(out, "…");
    size_t begin = out->n;
    for (const char *p = from; *p && out->n < 300;) {
        size_t n = strcspn(p, " ");
        if (n && strspn(p, "*>#|=_-") < n) { // the marks of lists and quotes say nothing here
            if (out->n > begin) buf_ch(out, ' ');
            buf_add(out, p, n);
        }
        p += n + strspn(p + n, " ");
    }
    if (out->n > 300) out->p[out->n = (size_t)utf8_prev(out->p, 300)] = 0; // no half characters
    return true;
}
static const char *found_text(const Thread *t, const Email *e, const char *people, const char *subject) {
    static struct { int email; u64 key; char *text; } kept[64];
    static int oldest;
    const char *plain = e->preview ? e->preview : "", *seen;
    char word[64] = "", q[512];
    snprintf(q, sizeof q, "%s", app.search);
    for (char *save, *w = strtok_r(q, " \"", &save); w && !word[0]; w = strtok_r(NULL, " \"", &save))
        if (!strchr(w, ':') && *w != '-' && w[1] && strcmp(w, "OR")) snprintf(word, sizeof word, "%s", w);
    if (!word[0] || ((seen = str_ifind(plain, word)) && seen - plain < 24) || str_ifind(subject, word) || str_ifind(people, word)) return plain;
    u64 key = hash_str(app.search); // and which letters are here in full
    for (int i = t ? t->emails.n - 1 : -1; i >= 0; i--) { const Email *m = email_get(t->emails.v[i]); key = key * 31 + (m ? (u64)m->id * 2 + (m->text || m->html) : 0); }
    if (!t) key = key * 2 + (e->text || e->html);
    int slot = 0;
    while (slot < COUNT(kept) && kept[slot].email != e->id) slot++;
    if (slot == COUNT(kept)) slot = oldest, oldest = (oldest + 1) % COUNT(kept);
    if (kept[slot].email != e->id || kept[slot].key != key) {
        Buf out = {0};
        bool found = false;
        for (int i = t ? t->emails.n - 1 : 0; i >= 0 && !found; i--) {
            const Email *m = t ? email_get(t->emails.v[i]) : e;
            if (!m) continue;
            Buf b = {0}, line = {0};
            if (!m->text && m->html) html_words(m->html, strlen(m->html), &b); // the same words that were searched; no parser of letters in a frame
            const char *text = m->text ? m->text : b.p;
            if (text) one_line(text, strlen(text), &line);
            found = words_around(line.p, word, &out);
            if (!found && m->preview) line.n = 0, one_line(m->preview, strlen(m->preview), &line), found = words_around(line.p, word, &out); // the letter itself is not here yet
            buf_free(&b);
            buf_free(&line);
        }
        free(kept[slot].text);
        kept[slot].text = out.p, kept[slot].email = e->id, kept[slot].key = key;
    }
    return kept[slot].text && *kept[slot].text ? arena_printf(&app.ui->frame, "%s", kept[slot].text) : plain;
}
// People are found in either alphabet: there the whole word of the name is marked that stands for what was typed
static void mark_names(Rect r, TextStyle st, const char *s) {
    if (!app.search[0]) return;
    UI *ui = app.ui;
    char q[512], part[128];
    snprintf(q, sizeof q, "%s", app.search);
    for (char *save, *w = strtok_r(q, " \"", &save); w; w = strtok_r(NULL, " \"", &save)) {
        const bool from = str_istarts(w, "from:");
        if (from) w += 5;
        if (strchr(w, ':') || *w == '-' || !w[0] || !w[1] || !strcmp(w, "OR") || (!from && str_ifind(s, w))) continue; // what stands there as typed, mark_hits has marked
        for (const char *p = s; *p;) {
            size_t n = strcspn(p, " ,");
            snprintf(part, sizeof part, "%.*s", (int)MIN(n, sizeof part - 1), p);
            float x = text_width_l(ui->d, st, s, (int)(p - s)), ww = text_width_l(ui->d, st, p, (int)n);
            if (n && x + ww < r.w + 2 && name_spelt(part, w)) dl_rect(ui->d, rect(r.x + x - 1, r.y + r.h / 2 - 9, ww + 2, 18), ui->t->find, 3);
            p += n + strspn(p + n, " ,");
        }
    }
}
static void row_text(Rect r, Type type, Color c, const char *s) {
    mark_hits(r, ui_type(app.ui, type), s);
    ui_text(app.ui, r, type, c, -1, s);
}

static float label_chips(float right, float y, float room, const Email *e) { // right-aligned; returns the space taken
    UI *ui = app.ui;
    float used = 0;
    for (int i = 0; i < MIN(e->labels.n, 2); i++) {
        Label *l = label_get(e->labels.v[i]);
        if (!l || l->id == app.query.label) continue;
        float w = MIN(text_width_l(ui->d, ui_type(ui, T_TINY), l->name, -1), 80) + 21;
        if (used + w > room * .5f) break;
        Rect chip = rect(right - used - w, y, w, 18);
        dl_rect(ui->d, chip, mix(ui->t->desk, l->color | 0xFF000000, ui->t->dark ? .34f : .16f), 4);
        dl_circle(ui->d, chip.x + 8, chip.y + 9, 3, l->color | 0xFF000000);
        ui_text(ui, rect(chip.x + 15, chip.y, w - 19, 18), T_TINY, ui->t->text, -1, l->name);
        used += w + 6;
    }
    return used;
}
static float row_marks(float right, float cy, u32 flags) { // small signs, right-aligned
    UI *ui = app.ui;
    const Theme *t = ui->t;
    const struct { u32 flag; Icon icon; Color c; } marks[] = {
        {F_STAR, IC_STAR_FILL, t->star}, {F_ATTACH, IC_ATTACH, t->text2}, {F_INVITE, IC_CALENDAR, t->text2}, {F_ENCRYPTED, IC_LOCK, t->text2},
        {F_MUTED, IC_MUTE, t->text2}, {F_ANSWERED, IC_REPLY, t->text3}, {F_FORWARDED, IC_FORWARD, t->text3},
    };
    float used = 0;
    for (int i = 0; i < COUNT(marks); i++) {
        if (!(flags & marks[i].flag)) continue;
        if (marks[i].flag == F_STAR) ui_star(ui, right - used - 16, cy - 8, 16);
        else dl_icon(ui->d, marks[i].icon, right - used - 16, cy - 8, 16, marks[i].c);
        used += 20;
        if (used >= 80) break;
    }
    return used;
}

// The buttons on the row under the pointer: up to six of the commands, "list.buttons = read, snooze, delete, archive"
static int quick_actions(Cmd *out, int max) {
    const char *said = setting_get("list.buttons");
    int n = 0;
    for (const char *p = said ? said : "toggle-read snooze delete archive"; *p && n < max;) {
        size_t k = strcspn(p, ", ");
        Cmd c = k ? cmd_by_slug(arena_strndup(&app.ui->frame, p, k)) : CMD_NONE;
        if (k == 4 && !strncmp(p, "read", 4)) c = CMD_TOGGLE_READ;
        if (c == CMD_ARCHIVE) c = cmd_putting_away();
        bool twice = false;
        for (int i = 0; i < n; i++) twice |= out[i] == c;
        if (cmd_needs_mail(c) && !twice) out[n++] = c; // "nothing" leaves its place out
        p += k;
        p += strspn(p, ", ");
    }
    return n;
}

// What the eye sees of a row at a glance, for ears: "unread, 6 letters, 8:35 AM, starred, with files, Family"
static i64 row_time(const Thread *th, const Email *e) { return th && row_date(e) == e->date ? th->date : row_date(e); }
static void row_day(char *out, int n, const Email *e, i64 date) { // when a letter comes back or goes, its day matters in another year too
    if (row_date(e) != e->date && date >= day_at(today() + 7, 0, NULL)) day_text(out, n, day_of(date, NULL, NULL), false);
    else time_short(out, n, date);
}
// A letter of ours that has not left, or may not have. say NULL: nothing to tell
typedef struct { const char *say; Icon sign; bool failed; } Held;
// Which of a conversation it is about: what failed, else what has something to say, else whatever waits; of several the newest
static OutItem row_item(const Thread *th, int id) {
    OutItem of = {0};
    int best = 0;
    for (int i = th ? th->emails.n - 1 : 0; i >= 0 && best < 3 && outbox_count(); i--) { // nothing is held, as nearly always
        int email = th ? th->emails.v[i] : id;
        OutItem o = outbox_for(email);
        if (!o.id) o = outbox_copies(email); // that one lies in Sent, and only copies for Bcc are in doubt
        int is = !o.id ? 0 : o.state == 2 && !o.doubt ? 3 : o.state == 2 || (o.state <= 1 && o.offline) ? 2 : 1;
        if (is > best) best = is, of = o;
    }
    return of;
}
static Held row_held(const Thread *th, const Email *e) {
    OutItem o = row_item(th, e->id);
    if (o.state == 2) return (Held){letter_stuck(&o), IC_WARNING, !o.doubt};
    if (o.id && o.state <= 1 && o.offline) return (Held){tr("Waits for the connection"), IC_CLOUD_OFF};
    return (Held){0};
}
static const char *row_words(const Thread *th, const Email *e, u32 flags, bool unread) {
    Buf b = {0};
    if (app.thread && app.thread == e->thread) buf_fmt(&b, "%s, ", tr("open"));
    char when[64];
    i64 date = row_time(th, e);
    int age = lay.today - day_number(date), n = age == 1 ? snprintf(when, sizeof when, "%s ", tr("Yesterday")) : 0; // nobody reads out the heading
    if (age == 0 || age == 1) time_clock(when + n, (int)sizeof when - n, date);
    else row_day(when, sizeof when, e, date);
    if (unread) buf_fmt(&b, "%s, ", tr("unread"));
    Held held = row_held(th, e);
    if (held.say) buf_fmt(&b, "%s, ", held.say);
    if (th && th->emails.n > 1) buf_fmt(&b, tr("%d letters"), th->emails.n), buf_str(&b, ", ");
    buf_str(&b, when);
    if (flags & F_PINNED) buf_fmt(&b, ", %s", tr("Pinned"));
    if (flags & F_STAR) buf_fmt(&b, ", %s", tr("Starred"));
    if (flags & F_ATTACH) buf_fmt(&b, ", %s", tr("With attachments"));
    for (int i = 0; i < e->labels.n; i++) if (label_get(e->labels.v[i])) buf_fmt(&b, ", %s", label_get(e->labels.v[i])->name);
    char *out = arena_strndup(&app.ui->frame, b.p, b.n);
    buf_free(&b);
    return out;
}
static const char *row_subject(const Thread *th, const Email *e) {
    const char *subject = e->subject && *e->subject ? e->subject : tr("(no subject)");
    while (th && th->emails.n > 1 && (str_istarts(subject, "re: ") || str_istarts(subject, "fw: ")) && subject[4]) subject += 4; // the names and the number say that it goes back and forth
    return subject;
}
static u32 row_flags(const Thread *th, const Email *e) {
    return th && th->emails.n > 1 ? th->flags & ~(u32)(F_ANSWERED | F_FORWARDED) : th ? th->flags : e->flags; // "me" among the names says it already
}
static int said; // the row a screen reader heard of last
bool list_will_say(int row) { return row && row != said && app.ui && list_id && ui_has_focus(app.ui, list_id); }
// The keyboard is about this row: a screen reader has to hear it also when it is not in view
static void row_say(int id, Rect at) {
    UI *ui = app.ui;
    const Thread *th = app.query.threads ? thread_get(id) : NULL;
    const Email *e = row_email(id);
    if (!e) return;
    u32 flags = row_flags(th, e);
    Stamp who;
    ui_access(ui, ID("row %d", id), at, "listitem", arena_printf(&ui->frame, "%s, %s", row_people(th, e, &who), row_subject(th, e)), selected(id) ? "selected" : app.selected.n ? "unselected" : NULL);
    ui_access_hint(ui, ID("row %d", id), row_words(th, e, flags, !(flags & F_SEEN)));
}

static int menu_row;
// Rows may slide under a pointer that rests, when a letter comes: their buttons wait then until the pointer moves, or half a
// second. Not after a button of a row was pressed itself: one after the other can be put away without moving the hand
static struct { int row; float x, y; double from; } hand;
static bool hand_there(int id) {
    const UI *ui = app.ui;
    if (ui->mx != hand.x || ui->my != hand.y || !hand.row) hand.from = 0;
    else if (hand.row != id) hand.from = ui->now + .5;
    hand.row = id, hand.x = ui->mx, hand.y = ui->my;
    if (ui->now < hand.from) { ui_repaint(app.ui); return false; }
    return true;
}
static void row_draw(int id, Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Thread *th = app.query.threads ? thread_get(id) : NULL;
    Email *e = row_email(id);
    if (!e) return;
    u32 flags = row_flags(th, e);
    bool unread = !(flags & F_SEEN), open = app.thread && (th ? app.thread == id : app.cursor == id);
    bool chosen = selected(id), several = app.selected.n > 0;
    Look k = look();
    float s = ui->text_scale;
    Id rid = ID("row %d", id);
    Hit h = ui_hit(ui, rid, r);
    bool hover = h.hover || (h.held && !h.dragging) || (ui_menu_is_open(ui, menu_id) && menu_row == id);

    // Swiped aside: the action shows underneath
    float dx = 0;
    if (sw.row == id) {
        if (sw.sideways) dx = sw.dx;
        else if (sw.fly) {
            float p = MIN((float)((ui->now - sw.flown) / FLY_S), 1); // it leaves with about the speed it had, and faster
            dx = sw.from + ((sw.from < 0 ? -r.w : r.w) - sw.from) * p * (1 + p) / 2;
            ui_repaint(ui);
        } else if (sw.from != 0) {
            float p = cfg.reduce_motion ? 1 : (float)((ui->now - sw.back) / SLIDE_S);
            if (p >= 1) sw.from = 0, sw.row = 0;
            else dx = sw.from * (1 - ui_ease(p)), ui_repaint(ui);
        }
    }
    Rect slot = r;
    if (dx != 0) hover = false; // what passes under the pointer meanwhile does not answer it
    if (dx != 0) {
        int cmd = swipe_meant(dx);
        bool far = fabsf(dx) >= SWIPE_FAR;
        Rect under = inset(r, 8, 1);
        dl_rect(ui->d, under, far ? swipe_color(cmd) : mix(t->desk, swipe_color(cmd), .45f), 8);
        if (cmd) {
            const CmdInfo *info = cmd_info((Cmd)cmd);
            float grow = ui_anim(ui, ID("swipe grow"), far ? 24 : 20, .12f);
            float ix = dx < 0 ? under.x + under.w - 16 - grow : under.x + 16;
            dl_icon(ui->d, info->icon, ix, r.y + (r.h - grow) / 2, grow, 0xFFFFFFFF);
        }
        dl_push_clip(ui->d, inset(r, 8, 1), 8);
        r.x += dx;
        dl_rect(ui->d, inset(r, 8, 1), t->desk, 8);
    }

    Rect wash = inset(r, 8, 1);
    if (chosen || (open && !several)) dl_rect(ui->d, wash, t->select, 8); // while others are chosen the open one does not look like one of them
    else if (hover && dx == 0) dl_rect(ui->d, wash, t->hover, 8);
    if (app.cursor == id && (by_keyboard || (!app.thread && !several)) && !ui_typing(ui) && // with nothing open and nothing chosen the keys mean this one, however one came here
        (!open || (by_tab && ui_has_focus(ui, list_id)))) {
        if (t->accent_line == t->accent) dl_border(ui->d, wash, t->accent, 8, 1.5f);
        else ui_focus_ring(ui, inset(wash, 4, 4), 4); // yellow alone is not seen on a light ground; this one ends at the edge of the row
    }

    Stamp who;
    const char *people = row_people(th, e, &who);
    float top = r.y + k.pad, x = r.x + k.text_x, right = r.x + r.w - GUTTER;

    // The stamp; under the pointer it offers to select the row
    const Held held = row_held(th, e);
    const Mailbox *in = app.query.box > 0 ? box_get(app.query.box) : NULL;
    const bool stays = who.to && (e->flags & F_DRAFT || outbox_for(e->id).state == 3 || (in && in->role == ROLE_SCHEDULED)); // a draft, or one for later, also of another computer
    float cancel = ui_anim(ui, ID("cancel %d", id), unread || stays || (held.say && (who.to || outbox_for(who.from->id).id)) ? 0 : 1, .18f); // no postmark on ours before it has left
    if (cfg.show_stamps) {
        Rect stamp = rect(r.x + GUTTER, wide || !k.previews ? r.y + roundf((r.h - k.stamp_h) / 2) : top - 1, k.stamp_w, k.stamp_h);
        if (who.to) stamp_view(stamp, who.to, cancel, e->date);
        else letter_stamp(ui, stamp, who.from, cancel);
        Id sid = ID("pick %d", id);
        Hit sh = ui_hit(ui, sid, inset(stamp, -6, -4));
        if (sh.clicked) {
            if (ui->mods & MOD_SHIFT) select_range(anchor ? anchor : app.cursor, id);
            else list_select_toggle(id);
        }
        if ((sh.hover && dx == 0) || (several && !chosen && hover)) {
            Rect box = rect(stamp.x + (stamp.w - 20) / 2, stamp.y + (stamp.h - 20) / 2, 20, 20);
            dl_rect(ui->d, box, with_alpha(0xFF17202C, .75f), 5);
            dl_border(ui->d, box, 0xFFFFFFFF, 5, 1.5f);
        }
        if (chosen) {
            Rect box = rect(stamp.x + (stamp.w - 22) / 2, stamp.y + (stamp.h - 22) / 2, 22, 22);
            dl_rect(ui->d, stamp, with_alpha(t->desk, .55f), 0);
            dl_rect(ui->d, box, t->accent, 6);
            dl_icon(ui->d, IC_CHECK, box.x + 2, box.y + 2, 18, t->on_accent);
        }
        hover |= sh.hover;
    } else if (unread) ui_dot(ui, r.x + GUTTER + 4, wide ? r.y + r.h / 2 : top + 10 * s, 4);

    // Hover: the quick actions stand where the time was
    char when[32];
    i64 date = row_time(th, e);
    int age = lay.today - day_number(date);
    if (age == 0 || (age == 1 && lay.grouped)) time_clock(when, sizeof when, date); // the heading says which day
    else row_day(when, sizeof when, e, date);
    float time_w = text_width_l(ui->d, ui_type(ui, T_SMALL), when, -1);
    float line_y = wide ? r.y + (r.h - 20 * s) / 2 : top;
    float edge = right - time_w - 12;
    bool actions = hover && !several && dx == 0 && !ui_dragging(ui, "emails");
    if (actions) {
        Cmd quick[6];
        float bx = right + 6;
        const bool there = hand_there(id);
        for (int i = quick_actions(quick, COUNT(quick)) - 1; i >= 0; i--) {
            bx -= 30;
            const CmdInfo *info = cmd_info(quick[i]);
            Icon icon = quick[i] == CMD_TOGGLE_READ ? unread ? IC_READ : IC_UNREAD : info->icon;
            const char *key = cmd_key(quick[i]);
            const char *name = quick[i] == CMD_TOGGLE_READ ? unread ? tr("Mark as read") : tr("Mark as unread") : cmd_label_on(quick[i], id);
            const bool may = cmd_enabled_on(quick[i], id);
            const char *tip = !may ? cmd_tip_on(quick[i], id) : key ? arena_printf(&ui->frame, "%s|%s", name, key) : name;
            if (!there) ui_hit(ui, ID("quick wait %d %d", id, i), rect(bx, wide ? r.y + (r.h - 28) / 2 : top - 5, 28, 28)); // nor does the press open the letter
            if (ui_icon_button(ui, ID("quick %d %d", id, i), rect(bx, wide ? r.y + (r.h - 28) / 2 : top - 5, 28, 28), icon, tip, BTN_QUIET | BTN_SMALL | BTN_PASSING | (may && there ? 0 : BTN_DISABLED))) cmd_run_on(quick[i], id), hand.row = 0;
        }
        edge = bx - 8;
    } else ui_text(ui, rect(right - time_w - 2, line_y, time_w + 2, 20 * s), T_SMALL, unread ? t->text : t->text2, 1, when);
    Account *of = account_count() > 1 && app.query.box < 0 ? account_get(e->account) : NULL;
    if (of) { // whose letter: a short line under the stamp in the colour of the account. Not a dot, everywhere else that says unread
        Color c = mix(of->color | 0xFF000000, 0xFFFFFFFF, t->dark ? .2f : 0);
        if (cfg.show_stamps && !wide) dl_rect(ui->d, rect(r.x + GUTTER + 6, (k.previews ? top - 1 : r.y + roundf((r.h - k.stamp_h) / 2)) + k.stamp_h + 4, k.stamp_w - 12, 2), c, 1);
        else dl_rect(ui->d, rect(r.x + 10, r.y + r.h / 2 - 8, 2, 16), c, 1);
    }

    // Who, how many
    float name_right = wide ? MIN(edge, x + 200) : edge;
    char count[16] = "";
    float count_w = 0;
    if (th && th->emails.n > 1) {
        snprintf(count, sizeof count, "%d", th->emails.n);
        count_w = text_width_l(ui->d, ui_type(ui, T_SMALL), count, -1) + 8;
    }
    Type name_type = unread ? T_BODY_BOLD : T_BODY;
    float most = MAX(20, name_right - x - count_w);
    const char *shown = name_fit(ui, ui_type(ui, name_type), people, most); // of an address the end says who it is
    float name_w = MIN(text_width_l(ui->d, ui_type(ui, name_type), shown, -1) + 1, most);
    mark_names(rect(x, line_y, name_w, 20 * s), ui_type(ui, name_type), shown);
    row_text(rect(x, line_y, name_w, 20 * s), name_type, t->text, shown);
    if (count_w > 0) ui_text(ui, rect(x + name_w + 6, line_y, count_w, 20 * s), T_SMALL, t->text2, -1, count);

    const char *subject = row_subject(th, e);
    const char *preview = held.say ? held.say : app.search[0] ? found_text(th, e, people, subject) : e->preview ? e->preview : "";
    Color low = held.failed ? t->danger : held.say ? t->warn : t->text2;
    if (wide) {
        float sx = x + 216, marks = row_marks(edge, r.y + r.h / 2, flags);
        float to = edge - marks - 8;
        to -= label_chips(to, r.y + (r.h - 18) / 2, to - sx, e);
        Type type = unread ? T_BODY_MED : T_BODY;
        float sw_ = MIN(text_width_l(ui->d, ui_type(ui, type), subject, -1) + 1, to - sx);
        if (sw_ > 0) row_text(rect(sx, line_y, sw_, 20 * s), type, unread ? t->text : t->text2, subject);
        float px = sx + sw_ + 12;
        if (held.say) dl_icon(ui->d, held.sign, px, r.y + r.h / 2 - 8, 16, low), px += 22;
        if (to - px > 48) row_text(rect(px, line_y, to - px, 20 * s), T_BODY, held.say ? low : t->text3, preview);
    } else {
        float marks = row_marks(right, top + 30 * s, flags);
        if (held.say && !k.previews) dl_icon(ui->d, held.sign, right - marks - 16, top + 30 * s - 8, 16, low), marks += 20;
        float to = right - (marks > 0 ? marks + 6 : 0);
        float chips = k.previews ? 0 : label_chips(to, top + 21 * s, to - x, e);
        row_text(rect(x, top + 20 * s, to - chips - x, 20 * s), unread ? T_BODY_MED : T_BODY, unread ? t->text : t->text2, subject);
        if (k.previews) {
            chips = label_chips(right, top + 40 * s, right - x, e);
            Rect p = rect(x, top + 40 * s, right - x - chips, 18 * s * (float)k.previews);
            TextStyle st = ui_type(ui, T_SMALL);
            if (held.say) dl_icon(ui->d, held.sign, p.x - 1, p.y + 9 * s - 7, 14, low), cut_left(&p, 19), p.h = 18 * s;
            if (held.say || k.previews == 1) row_text(p, T_SMALL, low, preview);
            else dl_paragraph(ui->d, st, p, 18 * s, k.previews, t->text2, preview, -1);
        }
    }
    if (dx != 0) dl_pop_clip(ui->d);
    ui_access(ui, rid, slot, "listitem", arena_printf(&ui->frame, "%s, %s", people, subject), chosen ? "selected" : app.selected.n ? "unselected" : NULL);
    if (ui_access_wanted(ui)) ui_access_hint(ui, rid, row_words(th, e, flags, unread));

    if (h.clicked) {
        by_keyboard = by_tab = false;
        if (ui_typing(ui)) ui_focus(ui, 0); // the keys mean the list now, not the letter one was writing or the search
        if (ui->mods & MOD_CTRL) {
            int first = app.query.threads ? app.thread : app.thread && row_thread(app.cursor) == app.thread ? app.cursor : 0;
            if (!several && first && first != id && row_index(first) >= 0) vec_push(&app.selected, first); // the open letter is the first one
            list_select_toggle(id);
        }
        else if (ui->mods & MOD_SHIFT) select_range(anchor ? anchor : app.cursor, id);
        else clear_selection(), anchor = id, open_row(id);
        if (ui->mods & (MOD_CTRL | MOD_SHIFT)) app.cursor = id;
    }
    if (h.middle_clicked || h.double_clicked) open_message_window(row_thread(id), app.query.threads ? 0 : id);
    if (h.right_clicked) {
        menu_row = id;
        ui_menu_open(ui, menu_id, ui->mx, ui->my);
    }
    if (h.dragging && !ui_dragging(ui, "emails")) {
        int *v, n = row_targets(id, &v), rows = chosen ? app.selected.n : 1;
        if (n) drag_begun(v, n), ui_drag_begin(ui, "emails", v, (size_t)n * sizeof *v, rows > 1 ? arena_printf(&ui->frame, tr("%d conversations"), rows) : subject, rows);
    }
}

void list_menu_at(float x, float y) {
    menu_row = app.cursor;
    if (menu_row) ui_menu_open(app.ui, menu_id, x, y);
}
void list_forget(void) { // the rows are of another kind, and their old numbers mean others
    anchor = menu_row = reveal = brought.id = 0;
    chosen_before.n = 0;
    sw = (typeof(sw)){0};
}
static void row_menu(void) {
    UI *ui = app.ui;
    if (!menu_row || !ui_menu_is_open(ui, menu_id)) return;
    const int cmds[] = {
        CMD_REPLY, CMD_REPLY_ALL, CMD_FORWARD, 0,
        cmd_putting_away(), CMD_TRASH, CMD_SNOOZE, CMD_MOVE, CMD_COPY, CMD_LABEL, 0,
        CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_MUTE, 0,
        CMD_SPAM, CMD_BLOCK, CMD_UNSUBSCRIBE, 0, -1,
        CMD_NEW_WINDOW, CMD_FORWARD_FILE, CMD_REDIRECT, CMD_RULE_FROM, CMD_SAVE_EML, CMD_PRINT, CMD_SOURCE,
    }; // behind the -1: the submenu
    // The labels depend on the row, so they are asked for with it as the target
    int cursor = app.cursor, thread = app.thread;
    typeof(app.selected) sel = app.selected;
    if (!selected(menu_row)) app.selected = (typeof(app.selected)){0};
    app.cursor = menu_row, app.thread = app.query.threads ? menu_row : app.thread;
    enum { TAKE_BACK = CMD_COUNT + 1, SEND_AGAIN, LET_BE };
    MenuItem items[COUNT(cmds) + 6];
    const char *why = NULL;
    int n = 0, more = 0;
    OutItem out = {0}; // a letter that has not left comes first in the menu, there is little else to do with it
    const Thread *th = app.query.threads ? thread_get(menu_row) : NULL;
    bool only = outbox_count() && app.selected.n < 2; // nothing of this row has left
    for (int i = th ? th->emails.n - 1 : 0; i >= 0 && only; i--) only = outbox_for(th ? th->emails.v[i] : menu_row).id;
    if (app.selected.n < 2) out = row_item(th, menu_row); // the one whose words the row shows
    if (out.id && !out.rests && (out.state != 1 || out.offline)) {
        if (out.doubt) items[n++] = (MenuItem){.label = tr("Let it be"), .icon = IC_CHECK, .id = LET_BE}; // the recipient has it
        if (!out.begun) items[n++] = (MenuItem){.label = tr("Take back"), .icon = IC_UNDO, .id = TAKE_BACK};
        if (out.again) items[n++] = (MenuItem){.label = out.doubt ? tr("Send again") : tr("Try again"), .icon = IC_REFRESH, .id = SEND_AGAIN};
        if (!only) items[n++] = (MenuItem){0};
    } else only = false;
    for (int i = 0; i < COUNT(cmds) && !only; i++) {
        if (cmds[i] < 0) { more = n; items[n++] = (MenuItem){.label = tr("More"), .icon = IC_MORE, .submenu = more + 1, .submenu_n = COUNT(cmds) - 1 - i}; continue; }
        if (!cmds[i]) { items[n++] = (MenuItem){0}; continue; }
        if (cmds[i] == CMD_UNSUBSCRIBE && !cmd_enabled(CMD_UNSUBSCRIBE)) continue;
        const char *key = cmd_key((Cmd)cmds[i]);
        items[n++] = (MenuItem){.label = cmd_label((Cmd)cmds[i]), .shortcut = key ? key_text(key) : NULL, .icon = cmd_info((Cmd)cmds[i])->icon,
                                .id = cmds[i], .disabled = !cmd_enabled((Cmd)cmds[i])};
        if (!why && items[n - 1].disabled) why = cmd_why((Cmd)cmds[i]);
    }
    if (why) items[n++] = (MenuItem){0}, items[n++] = (MenuItem){.label = why}; // once, at the foot
    app.cursor = cursor, app.thread = thread, app.selected = sel;
    int c = ui_menu(ui, menu_id, items, only || why ? n : more + 1, false);
    if (c == TAKE_BACK) sent_take_back(out.id);
    else if (c == SEND_AGAIN) outbox_retry(out.id);
    else if (c == LET_BE) outbox_let_be(out.id);
    else if (c) cmd_run_on((Cmd)c, menu_row);
}

// ── The bar on top ──────────────────────────────────────────────
static const struct { u32 bit; const char *name; Icon icon; } filters[] = {
    {FILT_UNREAD, "Unread", IC_UNREAD}, {FILT_STAR, "Starred", IC_STAR}, {FILT_ATTACH, "With attachments", IC_ATTACH}, {FILT_TO_ME, "To me", IC_PERSON},
};
static void filter_menu(void) {
    UI *ui = app.ui;
    MenuItem items[COUNT(filters)];
    for (int i = 0; i < COUNT(filters); i++)
        items[i] = (MenuItem){.label = tr(filters[i].name), .icon = filters[i].icon, .id = i + 1, .checked = app.query.filter & filters[i].bit};
    int c = ui_menu(ui, ID("filter menu"), items, COUNT(items), false);
    if (c) app.query.filter ^= filters[c - 1].bit, app.cursor = 0;
}
static void sort_menu(void) {
    UI *ui = app.ui;
    static const char *const sorts[] = {"Date", "Sender", "Subject", "Size", "Unread first"};
    MenuItem items[16];
    int n = 0;
    for (int i = 0; i < COUNT(sorts); i++) items[n++] = (MenuItem){.label = tr(sorts[i]), .id = i + 1, .checked = (int)app.query.sort == i};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = app.query.sort == SORT_DATE ? tr("Oldest first") : tr("Reverse order"), .id = 10, .checked = app.query.ascending};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = tr("Conversations"), .id = 11, .checked = cfg.threads};
    items[n++] = (MenuItem){.label = tr("Date headings"), .id = 12, .checked = cfg.group_by_date};
    items[n++] = (MenuItem){.label = tr("Split the inbox"), .id = 14, .checked = cfg.split_inbox};
    items[n++] = (MenuItem){0};
    items[n++] = (MenuItem){.label = cmd_label(CMD_MARK_ALL_READ), .icon = IC_READ, .id = 13, .disabled = !cmd_enabled(CMD_MARK_ALL_READ), .shortcut = key_text(cmd_key(CMD_MARK_ALL_READ))};
    if (ui->w < 480) items[n++] = (MenuItem){.label = cmd_label(CMD_BESIDE), .icon = IC_CALENDAR, .id = 15, .shortcut = key_text(cmd_key(CMD_BESIDE))}; // no room for its button
    int c = ui_menu(ui, ID("sort menu"), items, n, false);
    if (!c) return;
    if (c <= COUNT(sorts)) app.query.sort = (Sort)(c - 1), app.query.ascending = c == 2 || c == 3; // names from A to Z, the rest newest and largest first
    else if (c == 10) app.query.ascending = !app.query.ascending;
    else if (c == 11) cfg.threads = !cfg.threads, app.cursor = 0, app.selected.n = 0, settings_save();
    else if (c == 12) cfg.group_by_date = !cfg.group_by_date, settings_save();
    else if (c == 14) cfg.split_inbox = !cfg.split_inbox, app.query.filter = 0, settings_save();
    else if (c == 15) cmd_run(CMD_BESIDE);
    else cmd_run(CMD_MARK_ALL_READ);
}

static void bulk_bar(Rect bar) {
    UI *ui = app.ui;
    float x = bar.x + 12;
    if (ui_icon_button(ui, ID("select none"), rect(x, bar.y + 10, 32, 32), IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Clear the selection")), 0)) { clear_selection(); return; }
    const Cmd cmds[] = {cmd_putting_away(), CMD_TRASH, CMD_TOGGLE_READ, CMD_SNOOZE, CMD_LABEL, CMD_MOVE};
    float right = bar.x + bar.w - 12;
    for (int i = COUNT(cmds) - 1; i >= 0; i--) {
        right -= 32;
        if (right < x + 120) continue;
        if (ui_icon_button(ui, ID("bulk %d", i), rect(right, bar.y + 10, 32, 32), cmd_info(cmds[i])->icon, cmd_tip(cmds[i]), cmd_enabled(cmds[i]) ? 0 : BTN_DISABLED)) cmd_run(cmds[i]);
    }
    const char *count = arena_printf(&ui->frame, tr("%d selected"), app.selected.n); // the number alone where the word has no room
    if (text_width_l(ui->d, ui_type(ui, T_BODY_MED), count, -1) > right - x - 44) count = arena_printf(&ui->frame, "%d", app.selected.n);
    ui_text(ui, rect(x + 40, bar.y, right - x - 44, BAR_H), T_BODY_MED, ui->t->text, -1, count);
}

static void top_bar(Rect bar) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    float lead = shell_lead();
    bar.w -= MAX(0, shell_tail() - 12);
    if (app.selected.n) { cut_left(&bar, lead); bulk_bar(bar); return; }
    float right = bar.x + bar.w - 12, x = bar.x + (lead > 0 ? lead + 4 : GUTTER);
    Id fm = ID("filter menu"), sm = ID("sort menu");
    const bool searches = app.searching || app.search[0];
    if (!searches && !(app.sidebar_shown && lead == 0)) { // the sidebar has one while it shows
        if (ui_icon_button(ui, ID("new letter"), rect(right - 32, bar.y + 10, 32, 32), IC_COMPOSE, cmd_tip(CMD_COMPOSE), BTN_PRIMARY)) cmd_run(CMD_COMPOSE);
        right -= 40;
    }
    Rect sort = rect(right - 32, bar.y + 10, 32, 32), filter = rect(right - 64, bar.y + 10, 32, 32), find = rect(right - 96, bar.y + 10, 32, 32);
    if (searches) {
        view_search(rect(bar.x + (lead > 0 ? lead : 12), bar.y + 8, bar.x + bar.w - 12 - bar.x - (lead > 0 ? lead : 12), 36));
        return;
    }
    if (ui_icon_button(ui, ID("find"), find, IC_SEARCH, cmd_tip(CMD_SEARCH), 0)) cmd_run(CMD_SEARCH);
    if (ui_icon_button(ui, ID("filter"), filter, IC_FILTER, tr("Filter"), app.query.filter & 15 || ui_menu_is_open(ui, fm) ? BTN_ON : 0)) ui_menu_open_rect(ui, fm, filter);
    if (ui_icon_button(ui, ID("sort"), sort, IC_SORT, tr("Sort and view"), ui_menu_is_open(ui, sm) ? BTN_ON : 0)) ui_menu_open_rect(ui, sm, sort);
    filter_menu();
    sort_menu();
    Label *label = app.query.label ? label_get(app.query.label) : NULL;
    const char *title = label ? label->name : box_title(app.query.box);
    int unread = label ? 0 : box_unread(app.query.box);
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    if (b && (b->role == ROLE_DRAFTS || b->role == ROLE_SENT || b->role == ROLE_TRASH || b->role == ROLE_JUNK)) unread = 0;
    float room = find.x - 8 - x, w = MIN(text_width_l(ui->d, ui_type(ui, T_TITLE), title, -1) + 1, room);
    ui_text(ui, rect(x, bar.y, w, BAR_H), T_TITLE, t->text, -1, title);
    if (unread) {
        const char *n = arena_printf(&ui->frame, tr("%d unread"), unread);
        if (w + 10 + text_width_l(ui->d, ui_type(ui, T_SMALL), n, -1) <= room) {
            // Sits on the title's baseline, not in the middle of the bar
            float base = text_ascent(ui_type(ui, T_TITLE)) - text_descent(ui_type(ui, T_TITLE)), small = text_ascent(ui_type(ui, T_SMALL)) - text_descent(ui_type(ui, T_SMALL));
            ui_text(ui, rect(x + w + 10, bar.y + (base - small) / 2, room - w - 10, BAR_H), T_SMALL, t->text2, -1, n);
        }
    }
    ui_access(ui, ID("list title"), rect(x, bar.y, w, BAR_H), "heading", title, NULL);
}

static void split_tabs(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    static const struct { u32 bit; const char *name; } tabs[] = {{0, "All"}, {FILT_PEOPLE, "People"}, {FILT_NOTICES, "Notifications"}, {FILT_NEWS, "Newsletters"}};
    const u32 all = FILT_PEOPLE | FILT_NOTICES | FILT_NEWS;
    float x = r.x + GUTTER;
    for (int i = 0; i < COUNT(tabs); i++) {
        bool on = (app.query.filter & all) == tabs[i].bit;
        const char *name = tr(tabs[i].name);
        float w = text_width_l(ui->d, ui_type(ui, T_BODY_MED), name, -1);
        Rect tab = rect(x - 8, r.y, w + 16, r.h);
        Id id = ID("tab %d", i);
        Hit h = ui_hit(ui, id, tab);
        ui_focusable(ui, id, tab);
        ui_access(ui, id, tab, "tab", name, on ? "selected" : NULL);
        ui_text(ui, rect(x, r.y, w + 2, r.h - 4), on ? T_BODY_MED : T_BODY, on || h.hover ? t->text : t->text2, -1, name);
        if (on) dl_rect(ui->d, rect(x, r.y + r.h - 2, w, 2), t->accent_line, 1);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(tab, 0, 4), 6);
        if (h.clicked) app.query.filter = (app.query.filter & ~all) | tabs[i].bit, app.cursor = 0;
        x += w + 20;
    }
    dl_rect(ui->d, rect(r.x, r.y + r.h - 1, r.w, 1), t->line, 0);
}

static void filter_chips(Rect r) {
    UI *ui = app.ui;
    float x = r.x + GUTTER;
    for (int i = 0; i < COUNT(filters); i++) {
        if (!(app.query.filter & filters[i].bit)) continue;
        Hit h = {0};
        bool close = false;
        x += ui_chip(ui, ID("chip %d", i), x, r.y + 2, filters[i].icon, tr(filters[i].name), 0, true, &h, &close) + 6;
        if (close || h.clicked) app.query.filter &= ~filters[i].bit, app.cursor = 0;
    }
}

// ── Nothing to show ─────────────────────────────────────────────
static void empty_state(Rect r) {
    UI *ui = app.ui;
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    const char *title = tr("Nothing here"), *hint = tr("Letters you move here will show up in this list."), *button = NULL;
    Icon icon = box_icon(app.query.box);
    int what = 0;
    if (app.search[0]) {
        icon = IC_SEARCH;
        title = tr("Nothing found");
        hint = search_here ? tr("Only this mailbox was searched.") : tr("Check the spelling, or use fewer words.");
        if (search_instead(&button)) hint = tr("No letter has these words."), what = 5;
        else if (search_here) button = tr("Search all mail"), what = 1;
        else button = tr("Clear the search"), what = 2;
    } else if (app.query.filter & 15) {
        icon = IC_FILTER;
        title = tr("Nothing passes the filter");
        hint = tr("The other letters are hidden while it is on.");
        button = tr("Show everything"), what = 3;
    } else if (app.query.filter & (FILT_PEOPLE | FILT_NOTICES | FILT_NEWS)) hint = tr("Letters of this kind will show up here."); // one part of the inbox
    else if (app.query.label) hint = tr("Letters with this label will show up here.");
    else if (app.query.box == SMART_ALL_INBOXES || (b && b->role == ROLE_INBOX)) title = tr("The inbox is empty"), hint = tr("New letters arrive here by themselves.");
    else if (app.query.box == SMART_UNREAD) title = tr("Everything is read"), hint = tr("New letters show up here until you open them.");
    else if (app.query.box == SMART_STARRED) title = tr("No starred letters"), hint = arena_printf(&ui->frame, tr("Press %s on a letter to keep it at hand."), key_text(cmd_key(CMD_STAR)));
    else if (b && b->role == ROLE_DRAFTS) title = tr("No drafts"), hint = tr("Letters you begin and leave are kept here."), button = tr("New letter"), what = 4;
    else if (b && b->role == ROLE_SNOOZED) title = tr("Nothing is snoozed"), hint = arena_printf(&ui->frame, tr("Press %s on a letter to have it come back later."), key_text(cmd_key(CMD_SNOOZE)));
    else if (b && b->role == ROLE_TRASH) title = tr("The trash is empty"), hint = tr("Deleted letters wait here until you empty it.");
    else if (b && b->role == ROLE_JUNK) title = tr("No spam"), hint = tr("Letters that look like spam end up here.");
    else if (b && b->role == ROLE_SENT) hint = tr("Letters you send will show up here.");
    else if (b && b->role == ROLE_SCHEDULED) hint = tr("Letters you send later wait here until their time.");
    else if (app.query.box == SMART_TODAY) hint = tr("Letters that arrive today will show up here.");
    else if (app.query.box == SMART_ATTACHMENTS) hint = tr("Letters with attachments will show up here.");
    else if (app.query.box == SMART_ALL_MAIL) hint = tr("All your letters will show up here.");
    else if (app.query.box <= SMART_SAVED) hint = tr("Letters that this search finds will show up here.");
    Rect area = rect(r.x, r.y, r.w, MIN(r.h, MAX(260, r.h * .8f)));
    ui_empty(ui, area, icon, title, hint);
    ui_access(ui, ID("empty title"), area, "heading", title, NULL);
    ui_access(ui, ID("empty hint"), area, "paragraph", hint, NULL);
    if (button) { // under the hint, with the same left edge as ui_empty's block
        float lh = roundf(19 * ui->text_scale), most = MIN(280, area.w - 32);
        float block = MAX(MIN(most, ceilf(text_width_l(ui->d, ui_type(ui, T_HEAD), title, -1)) + 1), MIN(most, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), hint, -1)) + 1));
        float hh = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, block, 0), lh, 0, 0, hint, -1);
        float y = area.y + (area.h - (74 + hh)) * .44f + 74 + hh + 16, w = ui_button_width(ui, IC_NONE, button, 0);
        if (ui_button(ui, ID("empty action"), rect(area.x + (area.w - block) / 2, y, w, 36), IC_NONE, button, 0)) {
            if (what == 1) search_here = false, do_search(arena_strndup(&ui->frame, app.search, strlen(app.search)));
            else if (what == 2) search_close();
            else if (what == 3) app.query.filter &= ~15u;
            else if (what == 5) search_take_instead();
            else cmd_run(CMD_COMPOSE);
        }
    }
}

// ── The view ────────────────────────────────────────────────────
static void keys_of_list(void) {
    UI *ui = app.ui;
    static bool had_focus; // looked at in every frame: also when it leaves for a letter being written, or for a field
    bool has = ui_focus_visible(ui, list_id), came = has && !had_focus;
    had_focus = has;
    if (ui_typing(ui) || app.palette_open || app.settings_open || app.shortcuts_open || app.setup_open || app.locked) return;
    if (reader_has_keys() || beside_has_keys()) return; // Tab led into the letter: there the arrows read on, and in the calendar they go from event to event
    if (letter_in_front() && !has) return; // but Tab may lead here from a letter: then the arrows and Enter are the list's
    bool open = app.thread && !shell_single();
    int before = app.cursor;
    if (shell_single() && app.thread) return; // the letter has the keys
    while (ui_key(ui, KEY_DOWN, 0)) list_move(1, false); // several may have come since the last frame
    while (ui_key(ui, KEY_UP, 0)) list_move(-1, false);
    while (ui_key(ui, KEY_DOWN, MOD_SHIFT)) list_move(1, true), open = false;
    while (ui_key(ui, KEY_UP, MOD_SHIFT)) list_move(-1, true), open = false;
    if (!app.thread) {
        while (ui_key(ui, KEY_PGDN, 0)) list_page(1);
        while (ui_key(ui, KEY_PGUP, 0)) list_page(-1);
        if (ui_key(ui, KEY_HOME, 0)) list_edge(-1);
        if (ui_key(ui, KEY_END, 0)) list_edge(1);
    }
    if (open && app.cursor && app.cursor != before) open_row(app.cursor);
    if (came && !by_keyboard) { // with Tab: the cursor shows where we are
        by_keyboard = by_tab = true;
        if (row_index(app.cursor) < 0 && lay.rows.n) app.cursor = lay.rows.v[0].id;
    }
    if (ui_key(ui, KEY_ENTER, 0)) by_tab = false, list_open_cursor();
}

typedef struct { float to, from; double t0; u32 frame; } Slide;
static u32 slide_frame; // counts the frames of the list
static float slide(Id id, float y) { // rows and headings close the gap when a row leaves, and open one when it comes back
    UI *ui = app.ui;
    Slide *s = ui_state(ui, id, sizeof *s);
    bool here = s->frame && s->frame + 1 >= slide_frame; // it was there a frame ago; what comes from elsewhere is at its place at once
    s->frame = slide_frame;
    float p = here && !cfg.reduce_motion ? (float)((ui->now - s->t0) / SLIDE_S) : 1;
    float at = p >= 1 ? s->to : s->from + (s->to - s->from) * ui_ease(p);
    if (!here || cfg.reduce_motion || fabsf(y - s->to) > lay.row_h * 4) { s->to = s->from = y; s->t0 = 0; return y; }
    if (y != s->to) s->from = at, s->to = y, s->t0 = ui->now, p = 0;
    if (p < 1) ui_repaint(ui);
    return p >= 1 ? y : at;
}

void view_list(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    wide = r.w >= 760;
    dl_rect(ui->d, r, t->desk, 0);
    layout();
    list_id = ID("list");
    menu_id = ID("row menu");
    keys_of_list();

    Rect bar = cut_top(&r, BAR_H);
    top_bar(bar);
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    bool inbox = !app.search[0] && (app.query.box == SMART_ALL_INBOXES || (b && b->role == ROLE_INBOX));
    if (app.search[0]) { // nothing that was found lies under what is offered
        cut_top(&r, ui_anim(ui, ID("offers"), MAX(0, search_panel() - r.y), .12f));
        cut_top(&r, search_strip(r, lay.rows.n, lay.searching));
        cut_top(&r, search_part(r, lay.part));
    } else if (app.query.box <= SMART_SAVED) cut_top(&r, search_part(r, lay.part));
    if (cfg.split_inbox && inbox) split_tabs(cut_top(&r, 36));
    if (app.query.filter & 15) filter_chips(cut_top(&r, 36));
    if (b && (b->role == ROLE_TRASH || b->role == ROLE_JUNK) && b->total && !app.search[0] && !(app.query.filter & 15)) { // it takes those too that a filter hides
        Rect strip = cut_top(&r, 40);
        int count = lay.more ? b->total : lay.rows.n;
        const char *label = b->role == ROLE_TRASH ? tr("Empty the trash") : tr("Empty spam");
        float w = ui_button_width(ui, IC_NONE, label, BTN_SMALL);
        ui_textf(ui, rect(strip.x + GUTTER, strip.y, strip.w - GUTTER * 2 - w - 8, 32), T_SMALL, t->text2, -1, count == 1 ? app.query.threads ? tr("%d conversation") : tr("%d letter") : app.query.threads && !lay.more ? tr("%d conversations") : tr("%d letters"), count);
        if (ui_button(ui, ID("empty box"), rect(strip.x + strip.w - GUTTER - w, strip.y + 2, w, 28), IC_NONE, label, BTN_SMALL)) ask_empty(b->id);
    }
    list_rect = r;
    ui_ground(ui, GROUND, r);
    layout(); // a click in the bar may have changed what is asked for

    // Another mailbox begins at the top, or where one was in it
    static u64 shown;
    u64 what = hash_bytes(&(int[]){app.query.box, app.query.label, (int)app.query.filter, (int)app.query.sort, app.query.ascending}, 5 * sizeof(int), hash_str(app.search));
    float *offset = ui_scroll_offset(ui, list_id);
    if (what != shown) { shown = what; if (offset) *offset = place; place = 0; sw = (typeof(sw)){0}; gap.t0 = 0; }

    float pull = ui_anim(ui, ID("pull"), sw.pull, sw.pull > 0 ? .01f : .16f);
    if (pull > 1) {
        Rect strip = cut_top(&r, pull);
        dl_push_clip(ui->d, strip, 0);
        bool far = sw.pull >= PULL_FAR;
        ui_text(ui, rect(strip.x, strip.y + pull - 40, strip.w, 40), T_SMALL, far ? t->text : t->text2, 0, far ? tr("Let go to check for mail") : tr("Pull to check for mail"));
        dl_pop_clip(ui->d);
    }

    if (list_take_files(r, app.query.box)) {
        dl_rect(ui->d, inset(r, 8, 4), t->hover, 8);
        ui_frame(ui, inset(r, 8, 4), 8, 1.5f);
    }
    row_menu(); // before the rows: the press that opens it must not reach it
    if (!lay.rows.n) {
        bool first = false;
        bool opening = account_count() && !box_count(); // the keyring has not answered yet
        for (int i = 0; i < account_count(); i++) first |= account_at(i)->sync < 1 && account_at(i)->state <= ACC_CONNECTING;
        if (lay.searching || first || opening) {
            ui_spinner(ui, r.x + r.w / 2, r.y + 96, 10, t->text2);
            ui_text(ui, rect(r.x, r.y + 116, r.w, 24), T_BODY, t->text2, 0, lay.searching ? tr("Searching") : opening ? tr("Opening your mail") : tr("Fetching your mail"));
        } else empty_state(r);
        return;
    }
    float foot = lay.more ? 56 : 16;
    if (reveal) {
        int i = row_index(reveal);
        if (i >= 0) {
            bool under_head = false;
            for (int k = 0; k < lay.heads.n; k++) under_head |= fabsf(lay.heads.v[k].y + HEAD_H - lay.rows.v[i].y) < 1;
            float up = under_head ? HEAD_H : 0;
            ui_scroll_to(ui, list_id, lay.rows.v[i].y - up, lay.row_h + up);
        }
        reveal = 0;
    }
    Scroll s = ui_scroll_begin(ui, list_id, r, lay.height + foot);
    const char *name = app.search[0] ? tr("Search") : app.query.label && label_get(app.query.label) ? label_get(app.query.label)->name : box_title(app.query.box);
    ui_access(ui, list_id, r, "list", name, NULL);
    ui_focusable(ui, list_id, r); // one stop of the Tab key, between the bar above and the letter; the arrows do the rest
    ui_push_id(ui, what);
    float off = *s.offset;
    slide_frame++;
    if (gap.t0 > 0) { // what is left of a row that flew off
        float p = (float)((ui->now - gap.t0) / SLIDE_S), h = lay.row_h * (1 - ui_ease(p));
        if (p >= 1) gap.t0 = 0;
        else if (h > 4) dl_rect(ui->d, inset(rect(r.x, r.y + gap.y - off, r.w, h), 8, 1), gap.color, 8);
    }
    int first = first_visible(off - lay.row_h * 4), last = first, n_lines = 0;
    while (last < lay.rows.n && lay.rows.v[last].y < off + r.h + lay.row_h * 4) last++;
    typedef struct { const char *head; int id; float y, h; } Line;
    Line *lines = arena_alloc(&ui->frame, (size_t)(last - first + lay.heads.n + 1) * sizeof *lines);
    for (int i = first, k = 0; i < last || k < lay.heads.n;) {
        if (k < lay.heads.n && (i >= last || lay.heads.v[k].y < lay.rows.v[i].y)) lines[n_lines++] = (Line){lay.heads.v[k].text, 0, slide(ID("head %s", lay.heads.v[k].text), lay.heads.v[k].y), HEAD_H}, k++;
        else lines[n_lines++] = (Line){NULL, lay.rows.v[i].id, slide(ID("slide %d", lay.rows.v[i].id), lay.rows.v[i].y), lay.row_h}, i++;
    }
    // While rows make room for one that comes back, it shows only as far as those after it have gone
    float next = 1e9f;
    for (int i = n_lines - 1; i >= 0; i--) lines[i].h = MIN(lines[i].h, next - lines[i].y), next = MIN(next, lines[i].y);
    for (int i = 0; i < n_lines; i++) {
        Line *l = &lines[i];
        float full = l->head ? HEAD_H : lay.row_h;
        if (l->h < 1 || l->y > off + r.h || l->y + l->h < off) continue;
        Rect line = rect(r.x, r.y + l->y - off, r.w, full);
        bool covered = l->h < full - .5f;
        if (covered) ui_push_clip(ui, rect(line.x, line.y, line.w, l->h), 0);
        if (l->head) ui_text(ui, rect(line.x + GUTTER, line.y + 6, line.w - 2 * GUTTER, HEAD_H - 8), T_SMALL, t->text2, -1, l->head);
        else row_draw(l->id, line);
        if (covered) ui_pop_clip(ui);
    }
    if (ui_has_focus(ui, list_id)) { // the list has the keyboard, the arrows are about one of its rows
        int i = row_index(app.cursor);
        Id rid = i < 0 ? 0 : ID("row %d", app.cursor);
        if (rid && ui_access_wanted(ui)) row_say(app.cursor, rect(r.x, CLAMP(r.y + lay.rows.v[i].y - off, r.y, r.y + r.h - 1), r.w, lay.row_h));
        ui_access_active(ui, list_id, rid);
        said = app.cursor;
    }
    ui_pop_id(ui);
    if (lay.more) {
        float y = r.y + lay.height - off;
        const bool coming = y < r.y + r.h * 2 && mail_list_more(&app.query);
        if (coming && y < r.y + r.h) { // without a connection nothing turns, and nothing is drawn again for it
            ui_spinner(ui, r.x + r.w / 2 - 66, y + 28, 7, t->text2);
            ui_text(ui, rect(r.x + r.w / 2 - 50, y + 16, 160, 24), T_SMALL, t->text2, -1, tr("Fetching older letters"));
        }
    }
    ui_scroll_end(ui, &s);
    if (off > 0 && !(cfg.split_inbox && inbox)) dl_rect(ui->d, rect(r.x, r.y, r.w, 1), with_alpha(t->line, MIN(1, off / 12)), 0);
    if (lay.grouped) { // "Today" is something else after midnight
        time_t now = time(NULL);
        struct tm n;
        localtime_r(&now, &n);
        ui_repaint_in(ui, (double)(midnight(&n, -1) - (i64)now) + 1);
    }
    if (!ui_typing(ui) && !app.thread && !letter_in_front() && (ui_key(ui, KEY_MENU, 0) || ui_key(ui, KEY_F10, MOD_SHIFT))) { // at the row it is about
        int i = row_index(app.cursor);
        float at = i < 0 ? r.y : r.y + lay.rows.v[i].y - off + lay.row_h * .6f;
        list_menu_at(r.x + look().text_x, CLAMP(at, r.y, r.y + r.h));
    }
}
