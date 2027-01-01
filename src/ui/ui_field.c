// The text field: a surface, an icon, buttons at the end, and one Editor per
// field that does the editing. The caller's Buf is the truth; the editor
// follows it when it was changed from outside.
#include "ui/edit.h"
#include "ui/ui_impl.h"

typedef struct {
    Editor *e;
    u64 text;        // hash of the Buf as the editor knows it
    bool known, focused, shown;
    bool given;      // the text came from outside: the cursor goes to its end when the field has the keyboard
    float scroll;    // multiline
    u64 frame;       // when it was drawn last
    u64 use;         // the same field of a form that was opened for something else is another one, and so is one with other words in it
} Field;

static void field_drop(void *p) {
    Field *f = p;
    if (f->e) editor_free(f->e);
    if (f->shown) text_wipe();
    explicit_bzero(f, sizeof *f); // the hash of the text: whoever has it can try passwords
}
static u64 hash_of(const Buf *b) { return hash_bytes(b->p ? b->p : "", b->n, 7); }

int ui_field(UI *ui, Id id, Rect r, Buf *text, FieldOpt opt) {
    const Theme *t = ui->t;
    // That of a password goes with the first frame in which it is not there, and with it all that was typed
    Field *f = ui_state_ex(ui, ui_sub(id, 'F'), sizeof *f, opt.password ? 0 : 300, field_drop);
    if (opt.password) ui->s->secrets = ui->s->frame;
    if (!f->e) f->e = editor_new(false);
    if (!f->known || hash_of(text) != f->text) {
        editor_set_text(f->e, text->p ? text->p : "", (int)text->n);
        f->text = hash_of(text);
        f->known = f->given = true;
        f->use = ui->s->frame;
    } else if (f->frame + 1 < ui->s->frame) f->use = ui->s->frame;
    if (f->frame + 1 < ui->s->frame) f->focused = false; // it was away: this is another one with the same name
    f->frame = ui->s->frame;
    int res = 0;
    Type type = opt.type ? opt.type : T_BODY; // T_TINY is 0 and stands for "not said"
    bool focus = ui_has_focus(ui, id);

    // Ground
    Hit frame = ui_hit_ex(ui, ui_sub(id, 'g'), r, true);
    float on = ui_anim(ui, ui_sub(id, 'f'), focus, .12f), over = ui_anim(ui, ui_sub(id, 'o'), frame.hover && !focus, .12f);
    if (!opt.borderless) {
        dl_rect(ui->d, r, with_alpha(t->text, (t->dark ? .07f : .06f) + .025f * over - .02f * on), 6);
        if (on > 0) {
            dl_push_alpha(ui->d, on);
            ui_frame(ui, r, 6, 1.5f);
            dl_pop_alpha(ui->d);
        }
    }
    Rect in = opt.borderless ? r : inset(r, 10, 0);
    if (opt.icon) {
        dl_icon(ui->d, opt.icon, in.x - (opt.borderless ? 0 : 1), opt.multiline ? in.y + 8 : in.y + (in.h - 16) / 2, 16, focus ? t->text : t->text2);
        cut_left(&in, 23);
    }

    // Buttons at the end
    if (opt.clearable && text->n && !opt.multiline) {
        Rect b = cut_right(&in, 20);
        b = rect(b.x + (opt.borderless ? 0 : 4), r.y + (r.h - 20) / 2, 20, 20);
        Hit h = ui_hit_ex(ui, ui_sub(id, 'c'), b, true);
        float o = ui_anim(ui, ui_sub(id, 'c'), h.hover, .1f);
        dl_icon(ui->d, IC_CLOSE, b.x + 3, b.y + 3, 14, mix(t->text2, t->text, o));
        ui_node(ui, ui_sub(id, 'c'), b, "button", ui_tr("Clear"), opt.placeholder);
        if (h.clicked) {
            text->n = 0;
            if (text->p) text->p[0] = 0;
            editor_set_text(f->e, "", 0);
            f->text = hash_of(text);
            ui_focus(ui, id);
            res |= FIELD_CHANGED;
        }
        cut_right(&in, 4);
    }
    if (opt.password) {
        Rect b = cut_right(&in, 22);
        b = rect(b.x + (opt.borderless ? 0 : 5), r.y + (r.h - 24) / 2, 24, 24);
        if (ui_icon_button_ex(ui, ui_sub(id, 'e'), b, f->shown ? IC_EYE_OFF : IC_EYE, f->shown ? ui_tr("Hide password") : ui_tr("Show password"), BTN_SMALL, false) && !(f->shown = !f->shown)) text_wipe(); // hidden again: nobody keeps how it looked
        cut_right(&in, 4);
    }

    // Focus: a press anywhere on the surface counts
    if ((frame.pressed || (ui->s->pressed == id && ui->s->pressed_btn == BTN_LEFT)) && !focus) ui_set_focus(ui, id, false);
    if (frame.hover) ui_cursor(ui, CUR_TEXT);
    focus = ui_has_focus(ui, id);
    bool aimed = frame.pressed || ui->s->pressed == id; // the press says where the cursor goes, unless it was on something else
    if (focus && f->given && !aimed) editor_select(f->e, (int)text->n, (int)text->n);
    if (focus) f->given = false;
    if (focus && !f->focused && opt.select_all_on_focus && !aimed) editor_select(f->e, 0, (int)text->n);

    // Keys that mean something to the form, before the editor sees them
    if (focus && !ui_covered(ui)) {
        if (!opt.multiline && ui_key_raw(ui, KEY_ENTER, 0)) res |= FIELD_ENTER;
        if (opt.multiline && ui_key_raw(ui, KEY_ENTER, MOD_CTRL)) res |= FIELD_ENTER;
        if (ui_key(ui, KEY_ESC, 0)) {
            res |= FIELD_ESC;
            const Ctx *layer = ui->s->ctx.n ? &ui->s->ctx.v[ui->s->ctx.n - 1] : NULL;
            if (layer && layer->ov) layer->ov->esc_field = true;
        }
    }

    // The editor
    TextStyle st = ui_type(ui, type);
    float line = roundf(st.size * 1.45f);
    EditOpt eo = {.menu = true, .placeholder = opt.placeholder, .type = type, .single_line = !opt.multiline, .password = opt.password && !f->shown, .secret = opt.password, .line_height = line, .color = t->text};
    bool changed = false;
    const u64 around = ui_drop_for(ui, 0), what[] = {around, f->use};
    ui_drop_for(ui, hash_bytes(what, sizeof what, 6) | 1); // and the editor adds itself
    if (opt.multiline) {
        Rect view = inset(in, 0, opt.borderless ? 0 : 6);
        float need = MAX(editor_height(ui, f->e, in.w, eo), view.h);
        Scroll sc = ui_scroll_begin(ui, ui_sub(id, 'V'), view, need);
        editor_view(ui, id, f->e, rect(in.x, view.y - *sc.offset, in.w, need), eo, &changed);
        ui_scroll_end(ui, &sc);
    } else {
        Rect line_r = rect(in.x, ui_snap(ui, in.y + (in.h - line) / 2), in.w, line);
        ui_push_clip(ui, rect(in.x - 1, in.y, in.w + 2, in.h), 0);
        editor_view(ui, id, f->e, line_r, eo, &changed);
        ui_pop_clip(ui);
    }
    ui_drop_for(ui, around);
    ui_access(ui, id, r, "text", opt.placeholder ? opt.placeholder : "", opt.password ? "" : text->p);
    AccessNode *a = ui_node_last(ui, id);
    if (a && opt.password) { // its length may be known, nothing else
        size_t len = 0;
        for (size_t i = 0; i < text->n; i++) len += ((u8)text->p[i] & 0xC0) != 0x80;
        char *dots = arena_alloc(&ui->frame, len + 1);
        a->role = "password";
        a->value = memset(dots, '*', len);
    }
    if (changed) {
        text->n = 0;
        editor_text(f->e, text);
        if (!text->n && text->p) text->p[0] = 0;
        u64 now = hash_of(text);
        if (now != f->text) res |= FIELD_CHANGED;
        f->text = now;
    }
    focus = ui_has_focus(ui, id);
    if (f->focused && !focus) res |= FIELD_BLUR;
    f->focused = focus;
    return res;
}
