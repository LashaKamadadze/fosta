// Menus: at a point or under a button, with submenus, a filter, and the
// keyboard for everything. The view passes the items anew in every frame.
#include "ui/ui_impl.h"

#define PAD 5.f
#define SUB_DELAY .12
#define HOLD_BACK .28 // how long a neighbour waits while the pointer heads for the submenu

static void menu_reset(UI *ui, Id owner) {
    MenuState *m = &ui->s->menu;
    Buf q = m->query;
    q.n = 0;
    if (q.p) q.p[0] = 0;
    *m = (MenuState){.owner = owner, .since = ui->now, .query = q, .by_key = ui->s->kbd, .px = ui->mx, .py = ui->my, .open_x = ui->mx, .open_y = ui->my};
    m->lv[0].sel = m->lv[0].parent = -1;
}
static void menu_open(UI *ui, Id owner, Rect anchor, bool at_point) {
    Overlay *o = ui_ov_push(ui, OV_MENU, owner, anchor);
    o->at_point = at_point;
    menu_reset(ui, owner);
}
void ui_menu_open(UI *ui, Id owner, float x, float y) {
    UIState *s = ui->s;
    if (s->menu_key_at == s->frame && s->menu_key_at) { // asked for by keyboard: the pointer may be anywhere
        x = s->menu_key_r.x + MIN(16, s->menu_key_r.w / 2);
        y = s->menu_key_r.y + s->menu_key_r.h - MIN(8, s->menu_key_r.h / 4);
        s->kbd = true;
    }
    menu_open(ui, owner, rect(x, y, 0, 0), true);
}
void ui_menu_open_rect(UI *ui, Id owner, Rect anchor) { menu_open(ui, owner, anchor, false); }
bool ui_menu_is_open(UI *ui, Id owner) {
    Overlay *o = ui_ov_find(ui, owner);
    return o && o->kind == OV_MENU && !o->close;
}

typedef struct { int *v, n; } Shown; // the items of one level, as indexes

static float unit(UI *ui) { return MAX(roundf(28 * MAX(1, ui->text_scale)), ui->s->touch ? 40 : 0); } // room for a finger
static bool long_hint(const MenuItem *it) { return it->hint && *it->hint && ((it->shortcut && *it->shortcut) || strlen(it->hint) > 28); }
static bool is_heading(const MenuItem *it) { return it->label && !it->id && !it->submenu_n && !it->disabled; }
static bool can_take(const MenuItem *it) { return it->label && !it->disabled && (it->id || it->submenu_n); }
static float head_w(UI *ui) { return roundf(280 * MAX(1, ui->text_scale)); } // a longer heading, a sentence at the foot, is broken into up to three lines
static float head_lh(UI *ui) { return roundf(17 * MAX(1, ui->text_scale)); }
static float head_h(UI *ui, const MenuItem *it) {
    if (text_width_l(ui->d, ui_type(ui, T_SMALL), it->label, -1) <= head_w(ui)) return 0; // one line
    return dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, head_w(ui), 0), head_lh(ui), 3, 0, it->label, -1);
}
static float item_h(UI *ui, const MenuItem *it) {
    const float more = it->label && is_heading(it) ? head_h(ui, it) : 0;
    return !it->label ? 11 : more > 0 ? more + 10 : long_hint(it) ? unit(ui) + 16 : is_heading(it) ? unit(ui) - 2 : unit(ui);
}
static bool matches(const MenuItem *it, const char *q) { return str_ifind(it->label, q) || (it->hint && str_ifind(it->hint, q)); }

static Shown shown_of(UI *ui, const MenuItem *items, int n, const MenuState *m, int level, bool filter) {
    // Submenu items may lie inside the first n: they are not on the top level
    int total = n;
    for (int i = 0; i < total; i++)
        if (items[i].label && items[i].submenu_n > 0 && items[i].submenu >= 0) total = MIN(MAX(total, items[i].submenu + items[i].submenu_n), 4096);
    Shown s = {arena_alloc(&ui->frame, (size_t)MAX(total, 1) * sizeof(int)), 0};
    if (level > 0) {
        for (int i = m->lv[level].first; i < m->lv[level].first + m->lv[level].n && i < total; i++) s.v[s.n++] = i;
        return s;
    }
    bool *sub = arena_alloc(&ui->frame, (size_t)MAX(total, 1));
    for (int i = 0; i < total; i++)
        for (int k = 0; items[i].label && k < items[i].submenu_n; k++)
            if (items[i].submenu + k < total && items[i].submenu >= 0) sub[items[i].submenu + k] = true;
    const char *q = filter && m->query.n ? m->query.p : NULL;
    for (int pass = 0; pass < (q ? 2 : 1); pass++) // names that begin with it come first
        for (int i = 0; i < total; i++) {
            if (!q) { if (!sub[i] && i < n) s.v[s.n++] = i; continue; }
            if (!can_take(&items[i]) || items[i].submenu_n || !matches(&items[i], q)) continue;
            if (str_istarts(items[i].label, q) == (pass == 0)) s.v[s.n++] = i;
        }
    return s;
}
static int row_of(Shown s, int item) {
    for (int i = 0; i < s.n; i++) if (s.v[i] == item) return i;
    return -1;
}
static int step(const MenuItem *items, Shown s, int item, int dir) {
    int at = row_of(s, item), i = at < 0 ? (dir > 0 ? -1 : s.n) : at;
    for (int k = 0; k < s.n; k++) {
        i = (i + dir + s.n) % s.n;
        if (can_take(&items[s.v[i]])) return s.v[i];
    }
    return -1;
}
static float content_h(UI *ui, const MenuItem *items, Shown s) {
    float h = 0;
    for (int i = 0; i < s.n; i++) h += item_h(ui, &items[s.v[i]]);
    return h;
}
static void reveal(UI *ui, const MenuItem *items, Shown s, MenuLevel *l, float view) {
    float y = 0;
    for (int i = 0; i < s.n; i++) {
        float h = item_h(ui, &items[s.v[i]]);
        if (s.v[i] == l->sel) {
            if (y - 24 < l->scroll) l->scroll = MAX(0, y - 24);
            if (y + h + 24 > l->scroll + view) l->scroll = y + h + 24 - view;
            return;
        }
        y += h;
    }
}
static void open_sub(MenuState *m, const MenuItem *items, int level, int item, bool keys) {
    if (level + 1 >= COUNT(m->lv) || !can_take(&items[item])) return;
    m->depth = level + 1;
    m->lv[level].sel = item;
    m->lv[level + 1] = (MenuLevel){.parent = item, .first = items[item].submenu, .n = items[item].submenu_n, .sel = -1};
    if (!keys) return;
    m->keys = level + 1;
    for (int i = 0; i < items[item].submenu_n && m->lv[level + 1].sel < 0; i++)
        if (can_take(&items[items[item].submenu + i])) m->lv[level + 1].sel = items[item].submenu + i;
}

// ── Keys ────────────────────────────────────────────────────────
// Everything typed belongs to the menu. Returns the chosen item, or -1
static int menu_keys(UI *ui, Overlay *o, const MenuItem *items, int n, bool searchable) {
    UIState *s = ui->s;
    MenuState *m = &s->menu;
    int chosen = -1;
    for (int i = 0; i < s->ev.n && chosen < 0; i++) {
        Event *e = &s->ev.v[i];
        if (e->type == EV_TEXT && e->text[0] && (u8)e->text[0] >= 32) {
            if (!searchable) {
                if (ui->now - m->typed > .9) m->query.n = 0;
                if (!m->query.n && e->text[0] == ' ') { e->text = ""; continue; }
            }
            m->typed = ui->now;
            if (m->query.n < 200) buf_str(&m->query, e->text);
            e->text = "";
            m->by_key = true;
            if (searchable) {
                m->depth = m->keys = 0;
                m->lv[0].scroll = 0;
                m->lv[0].sel = step(items, shown_of(ui, items, n, m, 0, true), -1, 1);
            } else {
                Shown v = shown_of(ui, items, n, m, m->keys, false);
                for (int k = 0; k < v.n; k++)
                    if (can_take(&items[v.v[k]]) && str_ifind(items[v.v[k]].label, m->query.p) == items[v.v[k]].label) { m->lv[m->keys].sel = v.v[k]; m->depth = m->keys; break; }
            }
            continue;
        }
        if (e->type != EV_KEY || !e->down || !e->key) continue;
        int key = e->key;
        if (e->mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) {
            key = e->mods == MOD_CTRL && (key == 'n' || key == 'j') ? KEY_DOWN : e->mods == MOD_CTRL && (key == 'p' || key == 'k') ? KEY_UP : 0;
        }
        if (key < 32 || key >= KEY_DELETE || key == KEY_SPACE) m->by_key = true;
        e->key = KEY_NONE; // its text is still to come
        MenuLevel *l = &m->lv[m->keys];
        Shown v = shown_of(ui, items, n, m, m->keys, searchable);
        switch (key) {
        case KEY_DOWN: case KEY_UP: l->sel = step(items, v, l->sel, key == KEY_DOWN ? 1 : -1); m->depth = m->keys; break;
        case KEY_TAB: l->sel = step(items, v, l->sel, e->mods & MOD_SHIFT ? -1 : 1); m->depth = m->keys; break;
        case KEY_HOME: l->sel = step(items, v, -1, 1); m->depth = m->keys; break;
        case KEY_END: l->sel = step(items, v, -1, -1); m->depth = m->keys; break;
        case KEY_PGDN: case KEY_PGUP:
            for (int k = 0; k < 8; k++) {
                int next = step(items, v, l->sel, key == KEY_PGDN ? 1 : -1);
                if (l->sel >= 0 && (row_of(v, next) > row_of(v, l->sel)) != (key == KEY_PGDN)) break; // no wrapping here
                l->sel = next;
            }
            m->depth = m->keys;
            break;
        case KEY_RIGHT: if (l->sel >= 0 && items[l->sel].submenu_n) open_sub(m, items, m->keys, l->sel, true); break;
        case KEY_LEFT: if (m->keys > 0) m->depth = --m->keys; break;
        case KEY_SPACE:
            if (searchable || (m->query.n && ui->now - m->typed < .9)) break;
            // fall through
        case KEY_ENTER:
            if (l->sel < 0) break;
            if (items[l->sel].submenu_n) open_sub(m, items, m->keys, l->sel, true);
            else if (can_take(&items[l->sel])) chosen = l->sel;
            break;
        case KEY_BACKSPACE:
            if (searchable && m->query.n) {
                m->query.n = (size_t)utf8_prev(m->query.p, (int)m->query.n);
                m->query.p[m->query.n] = 0;
                m->lv[0].scroll = 0;
                m->lv[0].sel = m->query.n ? step(items, shown_of(ui, items, n, m, 0, true), -1, 1) : -1;
            }
            break;
        case KEY_ESC:
            if (searchable && m->query.n) { m->query.n = 0; m->query.p[0] = 0; m->lv[0].sel = -1; }
            else if (m->keys > 0) m->depth = --m->keys;
            else o->dead = true;
            break;
        }
    }
    return chosen;
}

// ── Pointer ─────────────────────────────────────────────────────
static float cross(float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }
// On its way from the item towards the open submenu?
static bool heading_for(const MenuState *m, Rect sub, float x, float y) {
    bool right = sub.x + sub.w / 2 > m->ax;
    float ex = right ? sub.x + 2 : sub.x + sub.w - 2, ax = m->ax + (right ? -4 : 4);
    float a = cross(ax, m->ay, ex, sub.y - 8, x, y), b = cross(ax, m->ay, ex, sub.y + sub.h + 8, x, y);
    return right ? a >= 0 && b <= 0 && x >= ax && x <= ex : a <= 0 && b >= 0 && x <= ax && x >= ex;
}
static void menu_hover(UI *ui, const MenuItem *items, int level, int item) { // item -1: none that can be chosen
    MenuState *m = &ui->s->menu;
    bool moved = !ui_near(m->px, ui->mx) || !ui_near(m->py, ui->my);
    if (m->by_key && !moved) return; // a resting pointer does not argue with the keyboard
    if (moved) m->by_key = false;
    MenuLevel *l = &m->lv[level];
    bool sub_open = m->depth > level;
    if (sub_open && m->lv[level + 1].parent == item) { // on the parent of the open submenu
        l->sel = item;
        m->ax = ui->mx;
        m->ay = ui->my;
        m->held_back = 0;
        if (m->depth > level + 1) m->depth = level + 1;
        m->keys = level;
        return;
    }
    if (sub_open && heading_for(m, m->lv[level + 1].r, ui->mx, ui->my)) {
        if (!m->held_back || moved) { // as long as it keeps moving the neighbours wait
            if (!m->held_back) m->held_back = ui->now;
            m->rested = ui->now;
        }
        double left = HOLD_BACK - (ui->now - m->rested);
        if (left > 0 && ui->now - m->held_back < 1) { ui_repaint_in(ui, left + .005); return; }
    }
    m->held_back = 0;
    m->keys = level;
    if (l->sel != item || sub_open) {
        l->sel = item;
        m->depth = level;
        m->rested = ui->now;
    }
    if (item >= 0 && items[item].submenu_n && m->depth == level) {
        double left = SUB_DELAY - (ui->now - m->rested);
        if (left > 0) ui_repaint_in(ui, left + .005);
        else { open_sub(m, items, level, item, false); m->ax = ui->mx; m->ay = ui->my; ui_moving(ui); }
    }
}

// ── One level: measured, placed, drawn ──────────────────────────
static float level_width(UI *ui, const MenuItem *items, Shown v, bool *lead) {
    TextStyle body = ui_type(ui, T_BODY), small = ui_type(ui, T_SMALL);
    float w = 0, right = 0;
    *lead = false;
    for (int i = 0; i < v.n; i++) {
        const MenuItem *it = &items[v.v[i]];
        if (!it->label) continue;
        if (it->icon || it->checked || it->dot) *lead = true;
        w = MAX(w, is_heading(it) ? MIN(head_w(ui), text_width_l(ui->d, small, it->label, -1)) : text_width_l(ui->d, body, it->label, -1));
        if (long_hint(it)) w = MAX(w, MIN(300, text_width_l(ui->d, small, it->hint, -1)));
        float s = it->submenu_n ? 18 : 0;
        if (it->shortcut && *it->shortcut) s = text_width_l(ui->d, small, ui_key_text(ui, it->shortcut), -1);
        else if (it->hint && *it->hint && !long_hint(it)) s += text_width_l(ui->d, small, it->hint, -1);
        right = MAX(right, s);
    }
    return ceilf(2 * PAD + (*lead ? 34 : 10) + w + (right > 0 ? 28 + right : 0) + 12);
}
static void draw_item(UI *ui, const MenuItem *it, Rect r, bool sel, bool lead) {
    const Theme *t = ui->t;
    DrawList *d = ui->d;
    if (!it->label) { dl_rect(d, rect(r.x + 9, ui_snap(ui, r.y + r.h / 2), r.w - 18, 1), t->line, 0); return; }
    bool head = is_heading(it), two = long_hint(it);
    if (sel) dl_rect(d, r, it->danger ? with_alpha(t->danger, .14f) : with_alpha(t->text, t->dark ? .1f : .075f), 6);
    if (it->disabled) dl_push_alpha(d, .42f);
    Color c = it->danger ? t->danger : head ? t->text2 : t->text;
    float x = r.x + (lead && !head ? 34 : 10), line = two ? unit(ui) - 2 : r.h, cy = r.y + line / 2 + (two ? 1 : 0), end = r.x + r.w - 10;
    if (it->checked) dl_icon(d, IC_CHECK, r.x + 9, cy - 8, 16, c);
    else if (it->dot) dl_circle(d, r.x + 17, cy, 4.5f, it->dot);
    else if (it->icon) dl_icon(d, it->icon, r.x + 9, cy - 8, 16, it->danger ? c : t->text2);
    if (it->submenu_n) {
        dl_icon(d, IC_CHEVRON_RIGHT, end - 12, cy - 7, 14, t->text2);
        end -= 18;
    }
    const char *side = it->shortcut && *it->shortcut ? ui_key_text(ui, it->shortcut) : !two ? it->hint : NULL;
    if (side && *side) {
        float w = ceilf(text_width_l(d, ui_type(ui, T_SMALL), side, -1)) + 1;
        ui_text(ui, rect(end - w, r.y, w, line), T_SMALL, t->text2, 1, side);
        end -= w + 12;
    }
    const float more = head ? head_h(ui, it) : 0;
    if (more > 0) dl_paragraph(d, ui_type(ui, T_SMALL), rect(x, r.y + 5, head_w(ui), more), head_lh(ui), 3, c, it->label, -1);
    else ui_text(ui, rect(x, r.y + (two ? 1 : 0), MAX(0, end - x), line), head ? T_SMALL : T_BODY, c, -1, it->label);
    if (two) ui_text(ui, rect(x, r.y + line - 7, MAX(0, end - x), 18), T_SMALL, t->text2, -1, it->hint);
    if (it->disabled) dl_pop_alpha(d);
}
static void draw_search(UI *ui, Rect r, const MenuState *m) {
    const Theme *t = ui->t;
    dl_icon(ui->d, IC_SEARCH, r.x + 14, r.y + r.h / 2 - 8, 16, t->text2);
    Rect tr = rect(r.x + PAD + 34, r.y, r.w - PAD - 46, r.h);
    TextStyle st = ui_type(ui, T_BODY);
    float w = m->query.n ? text_width_l(ui->d, st, m->query.p, (int)m->query.n) : 0;
    ui_push_clip(ui, tr, 0);
    float x = tr.x + MIN(0, tr.w - w - 4);
    if (m->query.n) ui_text(ui, rect(x, tr.y, w + 8, tr.h), T_BODY, t->text, -1, m->query.p);
    else ui_text(ui, rect(tr.x + 4, tr.y, tr.w, tr.h), T_BODY, t->text3, -1, ui_tr("Type to filter"));
    dl_rect(ui->d, rect(ui_snap(ui, x + w + 1), r.y + r.h / 2 - 8, 1.5f, 16), t->accent_line, 0);
    ui_pop_clip(ui);
    dl_rect(ui->d, rect(r.x, r.y + r.h - 1, r.w, 1), t->line, 0);
}

int ui_menu(UI *ui, Id owner, const MenuItem *items, int n, bool searchable) {
    UIState *s = ui->s;
    MenuState *m = &s->menu;
    Overlay *o = ui_ov_find(ui, owner);
    if (!o || o->kind != OV_MENU || m->owner != owner) return 0;
    if (o->close || !items || n <= 0) { o->dead = true; ui_repaint(ui); return 0; }
    ui_ov_follow(ui, o);
    bool first = o->born == o->seen && o->nmore == 0 && !o->r.w;
    o->seen = s->frame;
    if (first && m->by_key) {
        Shown v = shown_of(ui, items, n, m, 0, false);
        for (int i = 0; m->one_of && i < v.n; i++) if (items[v.v[i]].checked && can_take(&items[v.v[i]])) { m->lv[0].sel = v.v[i]; break; }
        if (m->lv[0].sel < 0 && !searchable) m->lv[0].sel = step(items, v, -1, 1);
    }
    bool top = ui_ov_top(ui) == o;
    int old_sel = m->lv[m->keys].sel;
    int chosen = top && o->born < s->frame ? menu_keys(ui, o, items, n, searchable) : -1;
    bool sel_by_key = m->lv[m->keys].sel != old_sel || first;
    if (o->dead) { ui_repaint(ui); return 0; }

    dl_begin(o->d, ui->w, ui->h, dl_scale(s->base));
    ui_layer_enter(ui, owner, o->d, o);
    float in = ui->reduce_motion ? 1 : (float)CLAMP((ui->now - m->since) / .11, 0, 1);
    if (in < 1) ui_moving(ui);
    dl_push_alpha(ui->d, ui_ease(in));
    ui_push_id(ui, owner);

    o->node = 0;
    ui_node(ui, ui_sub(owner, 'N'), o->r.w > 0 ? o->r : rect(0, 0, 1, 1), "menu", "", "");
    o->node = ui_sub(owner, 'N');
    m->sel_node = 0;
    bool over_any = false;
    o->nmore = 0;
    for (int k = 0; k <= m->depth; k++) {
        MenuLevel *l = &m->lv[k];
        Shown v = shown_of(ui, items, n, m, k, searchable);
        bool lead;
        float w = MAX(l->w, MAX(level_width(ui, items, v, &lead), 160));
        float head = k == 0 && searchable ? 38 : 0;
        float all = content_h(ui, items, v), none = v.n ? 0 : 36, h = all + none + 2 * PAD + head;
        if (k == 0 && !o->at_point) w = MAX(w, MIN(o->anchor.w, 420));
        if (searchable && k == 0) { w = MAX(w, 240); h = MIN(h, 440); }
        l->w = w = MIN(w, MIN(460, ui->w - 16));
        Rect r;
        if (k == 0) {
            // Stays on the side where it opened, also when the filter makes it shorter
            float below = ui->h - 8 - (o->anchor.y + o->anchor.h + (o->at_point ? 0 : 4)), over = o->anchor.y - 8 - (o->at_point ? 0 : 4);
            if (first || !l->r.w) o->above = h > below && over > below;
            h = MIN(h, o->at_point ? ui->h - 16 : MAX(80, o->above ? over : below));
            float gap = o->at_point ? 0 : 4;
            r = rect(o->anchor.x, o->above ? o->anchor.y - gap - h : o->anchor.y + o->anchor.h + gap, w, h);
            if (r.x + w > ui->w - 8) r.x = o->at_point ? (r.x - w >= 8 ? r.x - w : ui->w - 8 - w) : o->anchor.x + o->anchor.w - w;
        } else {
            h = MIN(h, ui->h - 16);
            Rect p = m->lv[k - 1].r;
            float y = p.y + PAD + (k == 1 && searchable ? 38 : 0) - m->lv[k - 1].scroll;
            Shown pv = shown_of(ui, items, n, m, k - 1, searchable);
            for (int i = 0; i < pv.n && pv.v[i] != l->parent; i++) y += item_h(ui, &items[pv.v[i]]);
            r = rect(p.x + p.w - 3, y - PAD, w, h);
            if (r.x + w > ui->w - 8 && p.x - w + 3 >= 8) r.x = p.x - w + 3;
        }
        r.x = ui_snap(ui, CLAMP(r.x, 8, MAX(8, ui->w - 8 - w)));
        r.y = ui_snap(ui, CLAMP(r.y, 8, MAX(8, ui->h - 8 - h)));
        l->r = r;
        if (k == 0) o->r = r;
        else o->more[o->nmore++] = r;

        Rect list = rect(r.x, r.y + head + PAD, r.w, r.h - head - 2 * PAD);
        float max = MAX(0, all - list.h);
        if (first) { // begins where the chosen one is
            float y = 0;
            for (int i = 0; i < v.n; i++) {
                float ih = item_h(ui, &items[v.v[i]]);
                if (items[v.v[i]].checked) { l->scroll = y + ih / 2 - list.h / 2; break; }
                y += ih;
            }
        }
        if (!first && sel_by_key && k == m->keys && l->sel >= 0) reveal(ui, items, v, l, list.h);
        float dy;
        if (max > 0 && ui_wheel(ui, list, NULL, &dy)) { l->scroll += dy * ui->s->free_speed; m->by_key = false; }
        bool up = max > 0 && l->scroll > .5f, down = max > 0 && l->scroll < max - .5f, edge = false;
        if (max > 0 && inside(r, ui->mx, ui->my) && !m->by_key) { // resting on a chevron rolls the list
            float v0 = up && ui->my < list.y + 20 ? -1.f : down && ui->my > list.y + list.h - 20 ? 1.f : 0;
            if (v0 != 0) { l->scroll += v0 * 340 * (float)ui->dt; ui_moving(ui); edge = true; }
        }
        l->scroll = CLAMP(l->scroll, 0, max);
        up = max > 0 && l->scroll > .5f, down = max > 0 && l->scroll < max - .5f;

        // The deeper levels lie over this one
        bool mine = top && inside(r, ui->mx, ui->my);
        for (int q = k + 1; q <= m->depth; q++) mine = mine && !inside(m->lv[q].r, ui->mx, ui->my);
        if (mine) {
            over_any = true;
            int hit = -1;
            float y = list.y - l->scroll;
            for (int i = 0; i < v.n && !edge && inside(list, ui->mx, ui->my); i++) {
                float ih = item_h(ui, &items[v.v[i]]);
                if (ui->my >= y && ui->my < y + ih && can_take(&items[v.v[i]])) hit = v.v[i];
                y += ih;
            }
            bool pressing = false;
            for (int i = 0; i < s->ev.n; i++) pressing |= s->ev.v[i].type == EV_BUTTON;
            if (!s->finger || pressing) menu_hover(ui, items, k, hit);
            for (int i = 0; i < s->ev.n; i++) {
                Event *e = &s->ev.v[i];
                if (e->type != EV_BUTTON) continue;
                if (e->down) m->armed = true;
                else if (hit >= 0 && (m->armed || hypotf(ui->mx - m->open_x, ui->my - m->open_y) > 6)) {
                    if (items[hit].submenu_n) { if (m->depth == k) open_sub(m, items, k, hit, false); }
                    else chosen = hit;
                }
            }
        }

        ui_floating(ui, r, 10);
        if (head) {
            draw_search(ui, rect(r.x, r.y, r.w, head), m);
            ui_node(ui, owner, rect(r.x, r.y, r.w, head), "searchbox", ui_tr("Filter"), m->query.n ? m->query.p : "");
        }
        if (!v.n) ui_text(ui, rect(r.x + PAD + 10, list.y, r.w - 30, none), T_BODY, ui->t->text2, -1, ui_tr("Nothing matches"));
        ui_push_clip(ui, list, 0);
        float y = ui_snap(ui, list.y - l->scroll);
        for (int i = 0; i < v.n; i++) {
            const MenuItem *it = &items[v.v[i]];
            float ih = item_h(ui, it);
            Rect ir = rect(r.x + PAD, y, r.w - 2 * PAD, ih);
            y += ih;
            if (ir.y > list.y + list.h || ir.y + ih < list.y) continue;
            draw_item(ui, it, ir, l->sel == v.v[i], lead);
            if (!it->label) continue;
            Id node = ui_id(ui, "item%d", v.v[i]);
            ui_node(ui, node, ir, is_heading(it) ? "heading" : "menuitem", it->label, it->checked ? "checked" : it->disabled ? "disabled" : it->submenu_n ? "submenu" : "");
            if (it->shortcut && *it->shortcut && ui_access_wanted(ui)) ui_node_last(ui, node)->hint = ui_key_text(ui, it->shortcut);
            if (k == m->keys && l->sel == v.v[i]) m->sel_node = node;
            if (can_take(it) && ui_asked(ui, node, ASK_CLICK)) {
                if (it->submenu_n) open_sub(m, items, k, v.v[i], true);
                else chosen = v.v[i];
            }
        }
        ui_pop_clip(ui);
        for (int side = 0; side < 2; side++) {
            if (!(side ? down : up)) continue;
            Rect c = rect(r.x + 1, side ? list.y + list.h - 20 : list.y, r.w - 2, 20);
            dl_rect(ui->d, c, ui->t->raised, 0);
            dl_icon(ui->d, side ? IC_CHEVRON_DOWN : IC_CHEVRON_UP, r.x + r.w / 2 - 7, c.y + 3, 14, ui->t->text2);
        }
    }
    if (top && !over_any && !m->by_key && m->depth == m->keys) m->lv[m->keys].sel = -1;
    m->px = ui->mx;
    m->py = ui->my;
    ui_pop_id(ui);
    dl_pop_alpha(ui->d);
    ui_layer_leave(ui);
    o->keepable = true; // there are no pictures in it
    if (chosen < 0) return 0;
    o->dead = true;
    ui_repaint(ui);
    return items[chosen].id;
}
