// The small card that opens where an address was clicked, in any view.
#include "app/contacts.h"
#include "app/calendar.h"
#include "sys/sys.h"

static struct { bool open; char email[256], name[256]; Rect anchor; } c;

void contact_card_open(const char *email, const char *name, Rect anchor) {
    if (!email || !*email || !app.ui) return;
    snprintf(c.email, sizeof c.email, "%s", email);
    snprintf(c.name, sizeof c.name, "%s", name ? name : "");
    c.anchor = anchor;
    c.open = true;
    ui_popup_open(app.ui, fixed_id("contact-card"), anchor);
    ui_repaint(app.ui);
}
static bool wide_button(UI *ui, Rect *in, const char *key, Icon ic, const char *label) {
    Rect r = cut_top(in, 34);
    return ui_button(ui, ui_id(ui, "card-%s", key), rect(r.x - 6, r.y, r.w + 12, 34), ic, label, BTN_QUIET | BTN_LEFT_ALIGN);
}
void view_contact_card(void) {
    UI *ui = app.ui;
    static double drawn; // the shell and the pickers both see to it that this runs
    if (!c.open || !ui || drawn == ui->now) return;
    drawn = ui->now;
    Id id = fixed_id("contact-card");
    if (!ui_popup_is_open(ui, id)) { c.open = false; return; }
    const Theme *t = ui->t;
    const Contact *k = contact_by_email(c.email);
    const char *name = person_name(c.email, c.name);
    bool named = !str_ieq(name, c.email), blocked = is_blocked(c.email);
    const char *phone = k && k->phones.n ? k->phones.v[0].value : NULL;
    // An address that hides behind another name than ours for it
    bool other_name = k && k->name && *c.name && !str_ieq(c.name, k->name) && !str_ieq(c.name, c.email);
    float h = 16 + 80 + 14 + 36 + 12 + 34 * (float)(3 + (phone != NULL)) + 10;
    Rect body;
    if (!ui_popup_begin(ui, id, 328, h, &body)) return;
    Rect in = inset(body, 16, 16);
    Addr a = {(char *)name, c.email};
    stamp_view(rect(in.x + in.w - 64, in.y, 64, 77), &a, 0, 0);
    float tw = in.w - 64 - 16;
    TextStyle st = ui_type(ui, T_HEAD);
    float nh = dl_paragraph(ui->d, st, rect(in.x, in.y, tw, 0), 21, 2, t->text, name, (int)strlen(name));
    ui_access(ui, ID("card-name"), rect(in.x, in.y, tw, nh), "heading", name, NULL);
    float y = in.y + nh + 2;
    if (named) {
        Id mid = ID("card-email");
        Rect r = rect(in.x, y, tw, ui_line(ui, 20));
        Hit m = ui_hit(ui, mid, r);
        ui_text(ui, r, T_BODY, m.hover ? t->text : t->text2, -1, c.email);
        ui_tooltip(ui, mid, r, tr("Copy the address"));
        ui_access(ui, mid, r, "button", c.email, NULL);
        if (m.hover) ui_cursor(ui, CUR_POINTER);
        if (m.clicked) clip_set(&(ClipItem){"text/plain;charset=utf-8", c.email, strlen(c.email)}, 1), ui_toast(ui, tr("Copied"), NULL, NULL, NULL);
        y += ui_line(ui, 20);
    }
    const char *third = blocked ? tr("Blocked") : other_name ? arena_printf(&ui->frame, tr("signs as %s"), c.name) : k && k->company && *k->company ? k->company : NULL;
    if (third) ui_text(ui, rect(in.x, y, tw, ui_line(ui, 20)), T_BODY, blocked ? t->danger : t->text2, -1, third);
    cut_top(&in, 80 + 14);
    int act = 0;
    enum { A_WRITE = 1, A_MAIL, A_OPEN, A_ADD, A_BLOCK, A_CALL };
    Rect b = cut_top(&in, 36);
    if (ui_button(ui, ID("card-write"), cut_left(&b, ui_button_width(ui, IC_COMPOSE, tr("Write"), BTN_PRIMARY)), IC_COMPOSE, tr("Write"), BTN_PRIMARY)) act = A_WRITE;
    cut_top(&in, 12);
    if (phone) {
        phone_icon(ui, in.x + 5, in.y + 9, t->text);
        in.x += 22, in.w -= 22; // room for our own icon
        if (wide_button(ui, &in, "call", IC_NONE, arena_printf(&ui->frame, tr("Call %s"), phone))) act = A_CALL;
        in.x -= 22, in.w += 22;
    }
    if (wide_button(ui, &in, "mail", IC_SEARCH, tr("See all letters"))) act = A_MAIL;
    if (k) { if (wide_button(ui, &in, "open", IC_CONTACTS, tr("Open contact"))) act = A_OPEN; }
    else if (contacts_kept() && wide_button(ui, &in, "add", IC_PLUS, tr("Add to contacts"))) act = A_ADD;
    if (wide_button(ui, &in, "block", IC_BLOCK, tr(blocked ? "Unblock" : "Block"))) act = A_BLOCK;
    ui_popup_end(ui);
    if (!act) return;
    ui_popup_close(ui, id);
    c.open = false;
    switch (act) {
    case A_WRITE: write_to(named ? name : "", c.email); break;
    case A_MAIL: see_all_mail(c.email); break;
    case A_OPEN: contacts_show(k->id); break;
    case A_ADD: contact_editor_open(0, c.email, c.name); break;
    case A_BLOCK: act_block(c.email, !blocked); toast_undo(); break;
    case A_CALL: {
        char uri[64] = "tel:";
        phone_plain(phone, uri + 4, sizeof uri - 4);
        open_uri(uri, NULL);
        break;
    }
    }
}
