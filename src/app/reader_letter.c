// One letter on its sheet: subject, sender, the stamp with its postmark,
// notices, invitation, text and files.
#include "app/reader.h"
#include "app/shell.h"
#include "app/calendar.h"
#include "app/compose.h"
#include <time.h>
#include <math.h>

#define FILE_H 64.0f
#define FILE_GAP 12.0f

float letter_pad(float w) { return w < 480 ? 20 : w < 640 ? 24 : 32; }
static float stamp_size(float w) { return w < 480 ? 70 : 100; } // its width; stamps stand upright, 5 to 6
static float stamp_height(float w) { return stamp_size(w) * 1.2f; }
static float stamp_inset(float w) { return w < 480 ? 16 : 24; }

// ── Words ───────────────────────────────────────────────────────
void subject_text(const Email *e, char *out, int n) {
    snprintf(out, (size_t)n, "%s", e && e->subject && *e->subject ? e->subject : tr("No subject"));
}

const char *address_fit(UI *ui, TextStyle st, const char *s, float w) {
    enum { MOST = 200 }; // bytes at either end that are looked at
    int n = (int)strlen(s);
    if (text_width_l(ui->d, st, s, n > 2 * MOST ? 2 * MOST : n) <= w && n <= 2 * MOST) return s;
    float room = w - text_width_l(ui->d, st, "…", -1);
    int tail = n, head = 0;
    for (int at = n; at > 0 && n - at < MOST; tail = at) if (text_width_l(ui->d, st, s + (at = utf8_prev(s, at)), -1) > room * 0.72f) break;
    room -= text_width_l(ui->d, st, s + tail, -1);
    for (int at = 0; at < tail && at < MOST; head = at) if ((at = utf8_after(s, tail, at)) <= head || text_width_l(ui->d, st, s, at) > room) break;
    return arena_printf(&ui->frame, "%.*s…%s", head, s, s + tail);
}
const char *name_fit(UI *ui, TextStyle st, const char *name, float w) { return strchr(name, '@') && !strchr(name, ' ') ? address_fit(ui, st, name, w) : name; }

static const char *who_name(const Addr *a) { return person_name(a->email, a->name); }
const char *sender_name(const Email *e) {
    if (!e->from.n) return tr("Unknown sender");
    const Addr *a = &e->from.v[0];
    if (letter_forged(e)) return a->name && *a->name ? a->name : a->email; // what he calls himself, not whom we know by this address
    return who_name(a);
}

// Who gets an answer to e, when these are the lines of it: "Nino Beridze", "Ana and 1 more". He who wrote goes by his name, and
// so does whom we know. Where Reply-To leads elsewhere, to a list say, the address stands there: what a letter calls it proves nothing (651)
const char *answer_words(const Email *e, const Addrs *to, const Addrs *cc, const Addrs *bcc, char out[400]) {
    const Addrs *all[] = {to, cc, bcc};
    const Addr *first = NULL;
    int n = 0;
    for (int i = 0; i < COUNT(all); i++) { if (!first && all[i]->n) first = &all[i]->v[0]; n += all[i]->n; }
    if (!first) { *out = 0; return out; }
    bool elsewhere = false;
    for (int i = 0; e && i < e->reply_to.n; i++) elsewhere |= str_ieq(e->reply_to.v[i].email, first->email);
    const bool wrote = e && e->from.n && str_ieq(e->from.v[0].email, first->email);
    const char *name = wrote ? sender_name(e) : person_name(first->email, elsewhere ? NULL : first->name);
    char cut[300];
    snprintf(cut, sizeof cut, "%s", name);
    cut[strlen(name) < sizeof cut ? strlen(name) : (size_t)utf8_prev(cut, sizeof cut - 1)] = 0; // whole characters
    if (n > 1) snprintf(out, 400, tr("%s and %d more"), cut, n - 1); else snprintf(out, 400, "%s", cut);
    return out;
}

// The first name is enough between people who know each other
static void first_name(const Addr *a, char *out, int n) {
    if (reader_is_me(a->email)) { snprintf(out, (size_t)n, "%s", tr("me")); return; }
    const char *name = who_name(a);
    const char *space = strchr(name, ' ');
    bool two = space && !strchr(space + 1, ' ') && !strpbrk(name, "@,.0123456789");
    snprintf(out, (size_t)n, "%.*s", two ? (int)(space - name) : (int)strlen(name), name);
}

void recipients_short(const Email *e, char *out, int n) {
    char name[3][128];
    int all = e->to.n + e->cc.n + e->bcc.n, k = 0;
    for (int pass = 0; pass < 2; pass++) // me first
        for (int i = 0; i < all && k < 3; i++) {
            const Addr *a = i < e->to.n ? &e->to.v[i] : i < e->to.n + e->cc.n ? &e->cc.v[i - e->to.n] : &e->bcc.v[i - e->to.n - e->cc.n];
            if (reader_is_me(a->email) == (pass == 0)) first_name(a, name[k++], sizeof name[0]);
        }
    if (!all) snprintf(out, (size_t)n, "%s", tr("to nobody"));
    else if (all == 1) snprintf(out, (size_t)n, tr("to %s"), name[0]);
    else if (all == 2) snprintf(out, (size_t)n, tr("to %s and %s"), name[0], name[1]);
    else if (all == 3) snprintf(out, (size_t)n, tr("to %s, %s and %s"), name[0], name[1], name[2]);
    else snprintf(out, (size_t)n, tr("to %s, %s and %d others"), name[0], name[1], all - 2);
}

static const char *kind_name(const Attachment *a) {
    const char *t = a->type ? a->type : "", *dot = a->name ? strrchr(a->name, '.') : NULL;
    if (str_istarts(t, "image/")) return tr("Picture");
    if (str_istarts(t, "audio/")) return tr("Sound");
    if (str_istarts(t, "video/")) return tr("Video");
    if (str_ieq(t, "application/pdf")) return "PDF";
    if (str_ieq(t, "message/rfc822") || str_ieq(t, "application/vnd.ms-outlook")) return tr("Letter");
    if (str_ieq(t, "text/calendar")) return tr("Event");
    if (str_istarts(t, "text/vcard") || str_istarts(t, "text/x-vcard")) return tr("Contact");
    if (str_ifind(t, "spreadsheet") || str_ifind(t, "excel") || str_ieq(t, "text/csv")) return tr("Spreadsheet");
    if (str_ifind(t, "presentation") || str_ifind(t, "powerpoint")) return tr("Slides");
    if (str_ifind(t, "word") || str_ifind(t, "opendocument.text")) return tr("Document");
    if (str_ifind(t, "zip") || str_ifind(t, "tar") || str_ifind(t, "7z") || str_ifind(t, "rar")) return tr("Archive file");
    if (str_istarts(t, "text/")) return tr("Text");
    if (dot && dot[1] && strlen(dot) <= 6) return tr("File");
    return tr("File");
}

static Color kind_ink(const Attachment *a, bool dark) {
    Icon ic = file_icon(a->type, a->name);
    Color c = ic == IC_FILE_PDF ? 0xFFC8385A : ic == IC_FILE_SHEET ? 0xFF23806B : ic == IC_FILE_IMAGE ? 0xFF7B4A8E : ic == IC_FILE_ZIP ? 0xFFB9791F :
              ic == IC_FILE_TEXT ? 0xFF2C5F93 : ic == IC_FILE_AUDIO || ic == IC_FILE_VIDEO ? 0xFFA94F35 : ic == IC_FILE_CODE ? 0xFF5E7A32 : 0xFF50677F;
    return dark ? mix(c, 0xFFFFFFFF, 0.42f) : c;
}

// ── Subject and labels ──────────────────────────────────────────
// The narrowest width that needs no more lines: no single word left on the last one
static float balanced(TextStyle st, float w, float widest, float line, const char *s) {
    float h = dl_paragraph(NULL, st, rect(0, 0, w, 0), line, 5, 0, s, -1);
    if (h < line * 1.5f) return w;
    float lo = CLAMP(widest, w * 0.5f, w), hi = w;
    for (int i = 0; i < 6; i++) {
        float mid = (lo + hi) / 2;
        if (dl_paragraph(NULL, st, rect(0, 0, mid, 0), line, 6, 0, s, -1) > h) lo = mid; else hi = mid;
    }
    return ceilf(hi);
}

static float widest_word(TextStyle st, const char *s) { // of what a line cannot be broken in
    float w = 0;
    for (int n = (int)strlen(s), i = 0, to; i < n; i = to) {
        to = CLAMP(text_next_break(s, n, i), i + 1, n);
        int ink = to;
        while (ink > i && s[ink - 1] == ' ') ink--;
        w = MAX(w, text_width(st, s + i, ink - i));
    }
    return ceilf(w) + 1;
}
// Large text beside the stamp in a narrow window: smaller, but no smaller than at 100 %, before a word is broken (493)
static TextStyle subject_type(UI *ui, float w, const char *s, float *widest) {
    const TextStyle st = ui_type(ui, w >= 400 ? T_HERO : T_TITLE);
    const float least = MIN(ui_type(ui, T_HEAD).size, 20);
    for (TextStyle t = st; t.size >= least; t.size -= .5f, t.track = st.track * t.size / st.size) if ((*widest = widest_word(t, s)) <= w) return t;
    *widest = 0; // an address without an end is broken anyway
    return st;
}

float subject_block(UI *ui, const Letter *l, Rect r, bool draw) {
    const Email *e = email_get(l->email);
    if (!e) return 0;
    char subject[1024];
    subject_text(e, subject, sizeof subject);
    float widest;
    TextStyle st = subject_type(ui, r.w, subject, &widest);
    float line = roundf(st.size * 1.25f), bw = balanced(st, r.w, widest, line, subject);
    float h = dl_paragraph(draw ? ui->d : NULL, st, rect(r.x, r.y, bw, 1000), line, 5, ui->t->text, subject, -1);
    if (draw) ui_access(ui, ID("subject"), rect(r.x, r.y, r.w, h), "heading", subject, NULL);

    const Thread *t = thread_get(e->thread);
    int shown[24], n = 0;
    for (int i = 0; t && i < t->emails.n; i++) {
        const Email *m = email_get(t->emails.v[i]);
        for (int k = 0; m && k < m->labels.n; k++) {
            bool have = false;
            for (int j = 0; j < n; j++) have |= shown[j] == m->labels.v[k];
            if (!have && n < COUNT(shown) && label_get(m->labels.v[k])) shown[n++] = m->labels.v[k];
        }
    }
    if (!n) return h;
    float x = r.x, y = r.y + h + 12;
    for (int i = 0; i < n; i++) {
        const Label *lb = label_get(shown[i]);
        float w = text_width_l(ui->d, ui_type(ui, T_SMALL), lb->name, -1) + 24;
        if (x > r.x && x + w > r.x + r.w) { x = r.x; y += 32; }
        if (draw) {
            Hit hit = {0};
            w = ui_chip(ui, ID("label %d", lb->id), x, y, IC_NONE, lb->name, 0xFF000000 | lb->color, false, &hit, NULL);
            if (hit.clicked) pick_label(rect(x, y, w, 24));
        }
        x += w + 8;
    }
    return y + 24 - r.y;
}

// ── Addresses, written out ──────────────────────────────────────
// The names of what folds out: as wide as the longest, but never most of a narrow sheet
static float label_col(UI *ui, float w) {
    const char *all[] = {tr("From"), tr("Answers to"), tr("To"), tr("Copy|cc"), tr("Hidden copy"), tr("Sent on"), tr("Origin")};
    float need = 0;
    for (int i = 0; i < COUNT(all); i++) need = MAX(need, text_width_l(ui->d, ui_type(ui, T_BODY), all[i], -1));
    return ceilf(CLAMP(need + 12, 88, MAX(88, w * .5f)));
}
#define LABEL_W label_col(ui, w)
#define ROW_H ui_line(ui, 24)
#define ADDR_MAX 60

// Like a link: a name under the pointer has a line below it, for its colour alone tells too little
static void name_line(UI *ui, float x, float baseline, float w, float room) { dl_rect(ui->d, rect(x, roundf(baseline + 2), MIN(w, room), 1), with_alpha(ui->t->link, .8f), 0); }
static void address(UI *ui, Letter *l, Id id, const Addr *a, Rect r, const char *shown) { // two lines tall: the address below the name
    Hit h = ui_hit(ui, id, r);
    if (h.hover) ui_cursor(ui, CUR_POINTER);
    TextStyle st = ui_type(ui, T_BODY);
    bool named = !str_eq(shown, a->email), below = named && r.h > ROW_H * 1.5f;
    float w = MIN(text_width_l(ui->d, st, shown, -1), r.w), base = r.y + roundf(ROW_H / 2 + 5 * ui->text_scale);
    dl_label(ui->d, st, rect(r.x, r.y, w + 1, ROW_H), -1, h.hover ? ui->t->link : ui->t->text, name_fit(ui, st, shown, w + 1), -1);
    if (h.hover) name_line(ui, r.x, base, text_width_l(ui->d, st, shown, -1), w);
    if (below) dl_label(ui->d, st, rect(r.x, r.y + ROW_H, r.w, ROW_H), -1, ui->t->text2, address_fit(ui, st, a->email, r.w), -1);
    else if (named) dl_label(ui->d, st, rect(r.x + w + 6, r.y, r.w - w - 5, ROW_H), -1, ui->t->text2, address_fit(ui, st, a->email, r.w - w - 5), -1);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, -4, 0), 6);
    ui_access(ui, id, r, "button", shown, a->email);
    if (h.clicked) contact_card_open(a->email, a->name, r);
    if (h.right_clicked) reader_menu(l, MENU_ADDR, a->email, a->name, 0);
}

static float address_row(UI *ui, Letter *l, const char *label, const Addrs *v, float x, float y, float w, bool draw) {
    if (!v->n) return 0;
    TextStyle st = ui_type(ui, T_BODY);
    const float label_w = LABEL_W, left = x + label_w;
    float ax = left, top = y;
    if (draw) ui_text(ui, rect(x, y, label_w, ROW_H), T_BODY, ui->t->text2, -1, label);
    for (int i = 0; i < MIN(v->n, ADDR_MAX); i++) {
        const Addr *a = &v->v[i];
        const char *name = who_name(a);
        float aw = text_width_l(ui->d, st, name, -1);
        if (!str_eq(name, a->email)) aw += 6 + text_width_l(ui->d, st, a->email, -1);
        if (ax > left && ax + aw > x + w) { ax = left; y += ROW_H; }
        bool two = left + aw > x + w && !str_eq(name, a->email);
        Rect r = rect(ax, y, MIN(aw, x + w - ax), two ? 2 * ROW_H : ROW_H);
        if (draw) {
            dl_push_clip(ui->d, rect(ax - 4, y, r.w + 8, r.h), 0);
            address(ui, l, ID("addr %s %d", label, i), a, r, name);
            dl_pop_clip(ui->d);
        }
        ax += aw + 20;
        if (two) y += ROW_H;
    }
    y += ROW_H;
    if (v->n > ADDR_MAX) {
        if (draw) ui_textf(ui, rect(left, y, w - label_w, ROW_H), T_BODY, ui->t->text2, -1, tr("and %d more"), v->n - ADDR_MAX);
        y += ROW_H;
    }
    return y - top;
}

static const char *checks_text(UI *ui, const Email *e) {
    if (e->dmarc == 2 || (e->spf == 2 && e->dkim == 2)) return tr("Failed: this may come from someone else");
    if (e->dmarc == 1 || e->dkim == 1) return arena_printf(&ui->frame, tr("Really sent by %s"), strrchr(e->from.v[0].email, '@') ? strrchr(e->from.v[0].email, '@') + 1 : "");
    if (e->spf == 1) return tr("Sent from a server of this address");
    if (!e->judged) return tr("Not checked by your mail server"); // that is no fault of the sender
    return tr("The sender gave no proof");
}

static float details_block(UI *ui, Letter *l, const Email *e, float x, float y, float w, bool draw) {
    float top = y;
    y += address_row(ui, l, tr("From"), &e->from, x, y, w, draw);
    y += address_row(ui, l, tr("Answers to"), &e->reply_to, x, y, w, draw);
    y += address_row(ui, l, tr("To"), &e->to, x, y, w, draw);
    y += address_row(ui, l, tr("Copy|cc"), &e->cc, x, y, w, draw);
    y += address_row(ui, l, tr("Hidden copy"), &e->bcc, x, y, w, draw);
    char when[80], ago[60];
    time_exact(when, sizeof when, e->sent ? e->sent : e->date);
    time_relative(ago, sizeof ago, e->sent ? e->sent : e->date);
    // In as many lines as it takes: what the checks say of the origin may be a warning
    const char *sent = outbox_for(e->id).id ? tr("Not sent yet") : arena_printf(&ui->frame, "%s (%s)", when, ago), *from = e->from.n ? checks_text(ui, e) : "";
    TextStyle st = ui_type(ui, T_BODY);
    const float label_w = LABEL_W, in = w - label_w;
    if (draw) ui_text(ui, rect(x, y, label_w, ROW_H), T_BODY, ui->t->text2, -1, tr("Sent on"));
    float tall = dl_paragraph(draw ? ui->d : NULL, st, rect(x + label_w, y + 2, in, 0), 20, 0, ui->t->text, sent, -1) + 4; // not inside of MAX: it would be drawn twice
    y += MAX(ROW_H, tall);
    if (draw) ui_text(ui, rect(x, y, label_w, ROW_H), T_BODY, ui->t->text2, -1, tr("Origin"));
    tall = dl_paragraph(draw ? ui->d : NULL, st, rect(x + label_w, y + 2, in, 0), 20, 0, e->dmarc == 2 ? ui->t->danger : ui->t->text, from, -1) + 4;
    y += MAX(ROW_H, tall);
    if (draw && ui_link(ui, ID("headers"), text_width_l(ui->d, st, tr("Checks, headers and source"), -1) <= in ? x + label_w : x, y + roundf(ROW_H / 2 + 5 * ui->text_scale), T_BODY, tr("Checks, headers and source"))) reader_details(l, 0);
    return y + ROW_H - top;
}

// ── Notices: one line each, above the text ──────────────────────
typedef enum { NA_NONE, NA_LOST_AGAIN, NA_INVITE_AGAIN, NA_PICS_ONCE, NA_PICS_ALWAYS, NA_WARN_HIDE, NA_DETAILS, NA_RECEIPT_YES, NA_RECEIPT_NO, NA_DRAFT, NA_NOT_SPAM, NA_RETRY_SEC,
               NA_SEC_DETAILS, NA_OUTSIDE, NA_TAKE_BACK, NA_SEND_AGAIN, NA_LET_BE, NA_UNLOCK, NA_SETUP, NA_ANSWER_HIDE, NA_ANSWER_COPY, NA_UNSUB } NoticeAct;
typedef enum { NF_NONE, NF_PASS, NF_CODE } NoticeField;
// title: a line in bold above the text; verdict: what a screen reader adds to it
typedef struct { Icon icon; Color tone; const char *text; const char *act[3]; NoticeAct id[3]; bool wash, busy; NoticeField field; const char *title, *verdict; } Notice;
#define NOTICES 12

// What the seal is worth has to be clear without colour: the bad ones have a
// title, a sign and a ground of their own, a good one is a quiet line
static int seal_notices(UI *ui, const Letter *l, Notice *out) {
    const Theme *t = ui->t;
    const CryptoResult *s = l->sec;
    const char *who = *s->signer ? s->signer : tr("someone unknown"), *why = tr(s->error);
    bool enc = s->encrypted;
    if (enc && !s->decrypted) {
        bool pass = seal_wants_pass(s);
        out[0] = (Notice){IC_LOCK, pass ? t->link : t->warn, *s->error ? why : tr("This message could not be opened."), .wash = true, .busy = l->unlocking,
                          .title = l->wrapped ? tr("A part of this letter is encrypted") : pass ? tr("This letter is locked") : tr("This letter cannot be opened"), .verdict = tr("Encrypted, not opened")};
        if (pass) out[0].field = NF_PASS, out[0].act[0] = tr("Unlock"), out[0].id[0] = NA_UNLOCK;
        else if (!l->source.n || l->sec_lost) out[0].act[0] = tr("Try again"), out[0].id[0] = NA_RETRY_SEC;
        return 1;
    }
    if (s->sig == SIG_GOOD && s->list.to) { // one of the lists ends while the letter lies open
        const i64 left = smime_list_left(&s->list);
        if (left > 0) ui_repaint_in(ui, (double)left + 1); else smime_look_again(l->sec);
    }
    Notice *o = out;
    switch (seal_of(s)) {
    case SEAL_GOOD:
        *o = (Notice){enc ? IC_LOCK : IC_SHIELD_CHECK, t->ok, arena_printf(&ui->frame, enc ? tr("Encrypted, and signed by %s") : tr("Signed by %s"), who), .verdict = tr("The signature is good")};
        break;
    case SEAL_CHECKING: // as it began (crypto 1): never good first and then not
        *o = (Notice){IC_LOCK, t->text2, enc ? tr("Encrypted. Checking the signature") : tr("Checking the signature"), .busy = true, .verdict = tr("The signature is being checked")};
        break;
    case SEAL_BROKEN:
        *o = (Notice){IC_BLOCK, t->danger, *s->error ? why : tr("The signature does not match this letter."), .wash = true,
                      .title = tr("The signature is broken"), .verdict = tr("Warning: the signature is broken")};
        break;
    case SEAL_STRANGER:
        *o = (Notice){IC_WARNING, t->danger, why, .wash = true, .title = tr("Signed by someone other than the sender"), .verdict = tr("Warning: signed by someone else")};
        break;
    case SEAL_DOUBTFUL:
        *o = (Notice){IC_WARNING, t->warn, *s->error ? why : arena_printf(&ui->frame, tr("Signed by %s, but nothing proves it."), who), .wash = true,
                      .title = tr("The signature proves nothing"), .verdict = tr("Warning: the signature proves nothing")};
        break;
    case SEAL_UNCHECKED:
        *o = (Notice){enc ? IC_LOCK : IC_SHIELD, t->text2,
                      s->sig == SIG_GOOD ? arena_printf(&ui->frame, tr("%s. Whether the certificate was withdrawn could not be checked."), arena_printf(&ui->frame, enc ? tr("Encrypted, and signed by %s") : tr("Signed by %s"), who)) :
                      s->sig == SIG_UNTRUSTED ? why : s->sig == SIG_EXPIRED ? arena_printf(&ui->frame, tr("Signed by %s, but the signature or its key has expired"), who) :
                      enc ? tr("Encrypted, and signed with a key you do not have") : tr("Signed with a key you do not have"), .verdict = tr("The signature could not be checked")};
        break;
    case SEAL_NONE:
        if (enc) { *o = (Notice){IC_LOCK, t->text2, tr("Encrypted. The sender did not sign it."), .verdict = tr("Encrypted, not signed")}; break; }
        if (!*s->error) return 0;
        *o = (Notice){IC_WARNING, t->warn, why, {tr("Try again")}, {NA_RETRY_SEC}};
        return 1;
    }
    o->act[0] = tr("Details");
    o->id[0] = NA_SEC_DETAILS;
    if (!*s->error || (s->sig != SIG_GOOD && s->sig != SIG_NONE) || seal_of(s) == SEAL_CHECKING) return 1;
    out[1] = (Notice){IC_INFO, t->text2, why}; // a good seal, with text around it that it does not cover
    return 2;
}

static int waiting_id(int email) { int id = outbox_for(email).id; return id ? id : outbox_copies(email).id; }
static bool lies_scheduled(const Email *e) {
    for (int i = 0; i < e->boxes.n; i++) { const Mailbox *b = box_get(e->boxes.v[i]); if (b && b->role == ROLE_SCHEDULED) return true; }
    return false;
}
static int notices(UI *ui, const Letter *l, Notice *out) {
    const Theme *t = ui->t;
    const Email *e = email_get(l->email);
    int n = 0;
    if (!e) return 0;
    if (e->flags & F_DRAFT)
        out[n++] = (Notice){IC_DRAFT, t->text2, tr("This letter is not finished and has not been sent."), {tr("Continue writing")}, {NA_DRAFT}};
    OutItem o = outbox_for(l->email), copy = outbox_copies(l->email); // sent by us, and still here
    if (copy.doubt) o = copy; // To and Cc have it
    if (o.id && o.doubt) { // sent once more it could come twice: so that is the last choice
        const char *title = letter_stuck(&o);
        out[n++] = (Notice){IC_WARNING, t->warn, o.error ? o.error : "", {o.rests ? NULL : tr("Let it be"), o.rests ? NULL : !o.begun ? tr("Take back") : o.again ? tr("Send again") : NULL, !o.begun && o.again ? tr("Send again") : NULL},
                            {NA_LET_BE, o.begun ? NA_SEND_AGAIN : NA_TAKE_BACK, NA_SEND_AGAIN}, .wash = true, .title = title, .verdict = title};
    } else if (o.id && o.state == 2)
        out[n++] = (Notice){IC_WARNING, t->danger, o.error && *o.error ? o.error : tr("The reason is not known. Try again, or take the letter back and look at it."),
                            {o.rests ? NULL : o.again ? tr("Try again") : tr("Take back"), o.again ? tr("Take back") : NULL}, {o.again ? NA_SEND_AGAIN : NA_TAKE_BACK, NA_TAKE_BACK}, .wash = true, .title = tr("Could not be sent"), .verdict = tr("Could not be sent")};
    else if (o.id) {
        char when[80] = "";
        bool late = o.state == 1 && e->send_at && o.when < time(NULL) - 120; // Fosta was closed, or there was no connection
        if (o.state == 3 || late) time_words(when, sizeof when, o.when);
        out[n++] = (Notice){o.state == 3 ? IC_CLOCK : IC_SEND, t->text2, o.state == 3 ? arena_printf(&ui->frame, tr("Goes out %s"), when) : late ? arena_printf(&ui->frame, tr("It was to go out %s. It goes as soon as it can."), when) : o.offline ? tr("Waits for the connection")
                            : o.state == 1 ? tr("On its way") : tr("Leaves in a moment"), {o.state == 1 && !o.offline ? NULL : tr("Take back")}, {NA_TAKE_BACK}}; // no wheel that turns: it may take as long as the server likes
    } else if (!(e->flags & F_DRAFT) && lies_scheduled(e) && (!e->send_at || e->send_at > time(NULL))) { // another computer has put it there, or has taken back its order
        char when[80];
        time_words(when, sizeof when, e->send_at);
        out[n++] = (Notice){e->send_at ? IC_CLOCK : IC_INFO, t->text2, e->send_at ? arena_printf(&ui->frame, tr("Goes out %s"), when) : tr("No time is set for this letter. As far as Fosta can see it will not be sent.")};
    }
    if (e->flags & F_JUNK)
        out[n++] = (Notice){IC_SPAM, t->warn, tr("This letter was taken for spam, so pictures from the internet stay off."), {tr("Not spam")}, {NA_NOT_SPAM}, .wash = true};
    if (l->warning != WARN_NONE && !l->warn_hidden) {
        bool grave = l->warning >= WARN_LINKS;
        out[n++] = (Notice){grave ? IC_WARNING : IC_INFO, grave ? (l->warning == WARN_LINKS ? t->warn : t->danger) : t->text2, l->warn_text,
                            {grave ? tr("Details") : NULL, grave ? tr("Hide") : NULL}, {NA_DETAILS, NA_WARN_HIDE}, .wash = grave};
    }
    if (l->crypto == 1 && !l->winmail) out[n++] = (Notice){IC_LOCK, t->text2, tr("Checking the signature"), .busy = true};
    else if (l->sec) {
        n += seal_notices(ui, l, out + n);
        if (l->wrapped && l->inner)
            out[n++] = (Notice){IC_INFO, t->text2, l->outside ? tr("This is what stands around the protected part. Nothing proves who wrote it.")
                                                              : tr("Something was added to this letter outside the protected part. It is not shown here."),
                                {l->outside ? tr("Back to the letter") : tr("Show it")}, {NA_OUTSIDE}};
        else if (!l->sec->encrypted && e->flags & F_INSIDE && !outbox_for(e->id).id)
            out[n++] = (Notice){IC_LOCK, t->text2, tr("Something in this letter is encrypted, so your reply will be encrypted too."), .verdict = tr("Encrypted, not opened")};
    }
    if (l->setup == 2 || l->setup == 3)
        out[n++] = (Notice){IC_KEY, t->link, *l->setup_error ? tr(l->setup_error) : *l->setup_begin ? arena_printf(&ui->frame, tr("Type the code that the other program shows. It begins with %s."), l->setup_begin)
                                                                                 : tr("Type the code that the other program shows."),
                            {tr("Take the key")}, {NA_SETUP}, .wash = true, .busy = l->setup == 3, .field = NF_CODE, .title = tr("This letter brings your key from another program")};
    if (l->setup == 4) out[n++] = (Notice){IC_KEY, t->ok, tr("Your key is here now. Letters to it can be opened.")};
    if (l->lost == LOST_WORDS) out[n++] = (Notice){IC_INFO, t->text2, tr("Shown as plain text, without its look and pictures."), {tr("Try again")}, {NA_LOST_AGAIN}};
    const Email *in = letter_mail(l);
    if (in && in->cut) out[n++] = (Notice){IC_WARNING, t->warn, tr("This letter is very long, and only its beginning could be loaded. Save it as a file to read all of it.")};
    bool dates = false;
    for (int i = 0; in && in != e && in->flags & F_INVITE && i < in->files.n && !dates; i++) dates = in->files.v[i].type && str_istarts(in->files.v[i].type, "text/calendar") && file_shown(in, i);
    if (dates) out[n++] = (Notice){IC_CALENDAR, t->text2, tr("There is an invitation or a date in this letter. Open its file below to see it.")};
    if (l->invite_why && !dates) out[n++] = (Notice){IC_CALENDAR, t->text2, l->invite_why, {tr("Try again")}, {NA_INVITE_AGAIN}};
    bool outlook = false; // from Outlook, and it has not been opened (winmail_open)
    for (int i = 0; in && l->crypto != 1 && i < in->files.n; i++) outlook |= mail_held(in->files.v[i].type, in->files.v[i].name, NULL, 0) == HOLDS_TNEF;
    if (outlook && l->winmail && l->inner) out[n++] = (Notice){IC_WARNING, t->warn, tr("Not everything in the file winmail.dat could be read. A meeting or a file may be missing here. Ask the sender to send it another way.")};
    else if (outlook && !dates && !l->invite && !l->invite_why) out[n++] = (Notice){IC_INFO, t->text2, tr("The file winmail.dat could not be read. An invitation or other files may be in it. Ask the sender to send them another way.")};
    int blocked = l->doc ? l->blocked : 0;
    const char *spy = !l->tracker_n ? NULL : l->trackers[0] ? arena_printf(&ui->frame, tr("A tracker from %s was kept out."), l->trackers) : tr("A tracker was kept out.");
    if (blocked && letter_sealed(l))
        out[n++] = (Notice){IC_IMAGE, t->text2, tr("Pictures from the web stay off in encrypted letters: loading one could give the text away.")};
    else if (blocked && cfg.images != 2 && !(e->flags & F_JUNK))
        out[n++] = (Notice){IC_IMAGE, t->text2, spy ? arena_printf(&ui->frame, tr("Pictures are off, so the sender cannot see that you read this. %s"), spy)
                                                    : tr("Pictures are off, so the sender cannot see that you read this."),
                            {tr("Show pictures"), e->from.n && sender_allowed(e->from.v[0].email) ? NULL : tr("Always for this sender")}, {NA_PICS_ONCE, NA_PICS_ALWAYS}}; // chosen already: only this letter is not sure to be his
    else if (spy) out[n++] = (Notice){IC_EYE_OFF, t->text2, spy};
    const char *other = e->flags & F_MDN_ASKED || l->receipt ? letter_receipt_to(l) : NULL; // somebody else than the sender: never told without being named first
    if ((e->flags & F_MDN_ASKED) && (cfg.receipts == 0 || (cfg.receipts == 1 && other)) && !l->receipt && e->from.n && !reader_is_me(e->from.v[0].email))
        out[n++] = (Notice){IC_READ, t->text2, other ? arena_printf(&ui->frame, tr("The sender wants %s to be told when you have read this."), other)
                                                     : arena_printf(&ui->frame, tr("%s asks to be told when you have read this."), who_name(&e->from.v[0])),
                            {tr("Tell"), tr("Do not tell")}, {NA_RECEIPT_YES, NA_RECEIPT_NO}};
    if (l->receipt == 1) out[n++] = (Notice){IC_CHECK, t->ok, arena_printf(&ui->frame, tr("%s will be told that you have read this."), other ? other : sender_name(e))};
    if (l->unsub == 1) out[n++] = (Notice){IC_UNSUBSCRIBE, t->text2, tr("Unsubscribing"), .busy = true};
    if (l->unsub == 2) out[n++] = (Notice){IC_CHECK, t->ok, *l->unsub_text ? l->unsub_text : tr("Unsubscribed. A few more letters may still come in the next days.")};
    if (l->unsub == 3) out[n++] = (Notice){IC_WARNING, t->warn, *l->unsub_text ? l->unsub_text : tr("Unsubscribing did not work. You can block the sender instead."), {tr("Try again")}, {NA_UNSUB}};
    if (l->asked == 1) out[n++] = (Notice){IC_SPARK, t->text2, l->asked_summary ? tr("Summarising") : tr("Translating"), .busy = true};
    if (l->asked == 2) out[n++] = (Notice){l->asked_summary ? IC_SPARK : IC_TRANSLATE, t->link, l->answer.p ? l->answer.p : "", {tr("Copy"), tr("Hide")}, {NA_ANSWER_COPY, NA_ANSWER_HIDE}, .wash = true};
    if (l->asked == 3) out[n++] = (Notice){IC_WARNING, t->warn, tr("The command did not give an answer. Check it in the settings, under Reading."), {tr("Hide")}, {NA_ANSWER_HIDE}};
    return MIN(n, NOTICES);
}

static void tell_read(Letter *l, bool yes) {
    l->receipt = yes ? 1 : 2;
    act_read_receipt(l->email, yes);
}

static void notice_do(Letter *l, NoticeAct a) {
    switch (a) {
    case NA_NONE: break;
    case NA_LOST_AGAIN: letter_again(l); break;
    case NA_INVITE_AGAIN: event_again(l->email); break;
    case NA_PICS_ONCE: letter_allow_pictures(l, false); break;
    case NA_PICS_ALWAYS: letter_allow_pictures(l, true); break;
    case NA_WARN_HIDE: l->warn_hidden = true; break;
    case NA_DETAILS: reader_details(l, 0); break;
    case NA_RECEIPT_YES: tell_read(l, true); break;
    case NA_RECEIPT_NO: tell_read(l, false); break;
    case NA_DRAFT: {
        Draft d = {0};
        if (draft_from_email(l->email, &d)) compose_open(&d);
        else if (email_get(l->email) && email_get(l->email)->cut) shell_error(tr("This draft is very long and could not be loaded whole. It stays as it is."));
        break;
    }
    case NA_NOT_SPAM: {
        const char *before = act_last();
        act_left_alone();
        act_junk(&l->email, 1, false);
        deed_said(before);
        break;
    }
    case NA_RETRY_SEC: letter_unlock(l, l->pass.n ? l->pass.p : NULL); break;
    case NA_SETUP: letter_setup(l); break;
    case NA_SEC_DETAILS: reader_details(l, 0); break;
    case NA_SEND_AGAIN: outbox_retry(waiting_id(l->email)); break;
    case NA_LET_BE: outbox_let_be(waiting_id(l->email)); break;
    case NA_TAKE_BACK: sent_take_back(outbox_for(l->email).id); break;
    case NA_OUTSIDE: letter_outside(l, !l->outside); break;
    case NA_UNLOCK: letter_unlock(l, l->pass.p ? l->pass.p : ""); break;
    case NA_ANSWER_HIDE: l->asked = 0; break;
    case NA_ANSWER_COPY: {
        const char *s = l->answer.p ? l->answer.p : "";
        clip_set(&(ClipItem){"text/plain;charset=utf-8", s, strlen(s)}, 1);
        ui_toast(app.ui, tr("Copied"), NULL, NULL, NULL);
        break;
    }
    case NA_UNSUB: l->unsub = 0; letter_unsubscribe(l); break;
    }
}

// Its actions stand to the right of the text, or below where there is no room
static float notice_row(UI *ui, Letter *l, const Notice *n, int index, float x, float y, float w, bool draw) {
    const Theme *t = ui->t;
    TextStyle st = ui_type(ui, T_BODY);
    float aw = 0;
    for (int i = 0; i < COUNT(n->act) && n->act[i]; i++) aw += ui_button_width(ui, IC_NONE, n->act[i], BTN_QUIET | BTN_SMALL) + 4;
    float side = n->wash ? 12 : 0, text_x = x + side + 24, text_w = w - side * 2 - 24;
    float fw = n->field ? MIN(280, text_w - aw - 12) : 0;
    bool below = aw && !n->field && text_w - aw - 16 < 260;
    if (!below && aw && !n->field) text_w -= aw + 16;
    float head = n->title ? ui_line(ui, 22) : 0, th = head + dl_paragraph(NULL, st, rect(0, 0, text_w, 1e5f), 20, 0, 0, n->text, -1), v = n->wash ? 10 : 4;
    float least = below ? text_x - 10 : 0, ends = x + w - side + 14; // buttons that have no room beside each other either (455)
    int lines = below;
    for (float at = least, i = 0; below && (int)i < COUNT(n->act) && n->act[(int)i]; i++) {
        float bw = ui_button_width(ui, IC_NONE, n->act[(int)i], BTN_QUIET | BTN_SMALL);
        if (at > least && at + bw > ends) at = least, lines++;
        at += bw + 4;
    }
    float h = v * 2 + th + (n->field ? 40 : 0) + 32 * (float)lines;
    if (!draw) return h;

    if (n->wash) dl_rect(ui->d, rect(x, y, w, h), with_alpha(n->tone, t->dark ? 0.14f : 0.10f), 6);
    if (n->busy) ui_spinner(ui, x + side + 8, y + v + 10, 7, t->text2);
    else dl_icon(ui->d, n->icon, x + side, y + v + 2, 16, n->tone);
    if (n->title) ui_text(ui, rect(text_x, y + v, text_w, ui_line(ui, 20)), T_BODY_BOLD, t->text, -1, n->title);
    dl_paragraph(ui->d, st, rect(text_x, y + v + head, text_w, th), 20, 0, n->wash ? t->text : t->text2, n->text, -1);
    ui_access(ui, ID("notice %d", index), rect(x, y, w, h), "status", n->text, n->verdict ? n->verdict : n->title);
    float ay = n->field ? y + v + th + 10 : below ? y + h - v - 28 - 32 * (float)(lines - 1) : y + v - 4, ax = n->field ? text_x + fw + 8 : below ? text_x - 10 : x + w - aw - side + 14; // the words line up, not the space around them
    if (n->field) {
        Rect f = rect(text_x, y + v + th + 8, fw, 32);
        bool code = n->field == NF_CODE;
        FieldOpt opt = {.placeholder = code ? tr("Code") : tr("Passphrase"), .password = !code};
        if (ui_field(ui, code ? ID("code") : ID("pass"), f, code ? &l->code : &l->pass, opt) & FIELD_ENTER) notice_do(l, n->id[0]);
    }
    for (int i = 0; i < COUNT(n->act) && n->act[i]; i++) {
        float bw = ui_button_width(ui, IC_NONE, n->act[i], BTN_QUIET | BTN_SMALL);
        if (below && ax > least && ax + bw > ends) ax = least, ay += 32;
        if (ui_button(ui, ID("notice %d %d", index, i), rect(ax, ay, bw, 28), IC_NONE, n->act[i], BTN_QUIET | BTN_SMALL | (n->busy && n->id[i] != NA_SEC_DETAILS ? BTN_DISABLED : 0))) notice_do(l, n->id[i]);
        ax += bw + 4;
    }
    return h;
}

static float notices_block(UI *ui, Letter *l, float x, float y, float w, bool draw) {
    Notice n[NOTICES + 8];
    int count = notices(ui, l, n);
    float top = y;
    for (int i = 0; i < count; i++) y += notice_row(ui, l, &n[i], i, x, y, w, draw) + 8;
    return y - top;
}

// ── Invitation ──────────────────────────────────────────────────

// ── Files ───────────────────────────────────────────────────────
static int file_columns(float w) { return MAX(1, (int)((w + FILE_GAP) / (232 + FILE_GAP))); }

static float files_tall(const Email *e, float w) {
    int n = e ? file_count(e) : 0;
    if (!n) return 0;
    int rows = (n + file_columns(w) - 1) / file_columns(w);
    return 24 + 1 + 16 + 24 + 12 + (float)rows * (FILE_H + FILE_GAP) - FILE_GAP;
}

// The end of a name says what it is: cut in the middle
static void middle_label(UI *ui, TextStyle st, Rect r, Color c, const char *s) {
    if (text_width_l(ui->d, st, s, -1) <= r.w) { dl_label(ui->d, st, r, -1, c, s, -1); return; }
    int n = (int)strlen(s), tail = n;
    for (int k = 0; k < 8 && tail > 0; k++) tail = utf8_prev(s, tail);
    float tw = text_width_l(ui->d, st, s + tail, -1), dots = text_width_l(ui->d, st, "…", -1);
    int head = 0;
    for (int next; head < tail && (next = utf8_after(s, tail, head)) > head; head = next)
        if (text_width_l(ui->d, st, s, next) > r.w - tw - dots) break;
    dl_label(ui->d, st, r, -1, c, arena_printf(&ui->frame, "%.*s…%s", head, s, s + tail), -1);
}

static void file_card(UI *ui, Letter *l, const Attachment *a, int i, Rect r) {
    const Theme *t = ui->t;
    Id id = ID("file %d", i);
    Hit h = ui_hit(ui, id, r);
    float hot = ui_anim(ui, ID("file hot %d", i), h.hover || h.focused ? 1 : 0, 0.12f);
    dl_rect(ui->d, r, t->hover, 10);
    if (hot > 0) dl_rect(ui->d, r, with_alpha(t->hover, hot), 10);
    if (h.held) dl_rect(ui->d, r, t->press, 10);
    if (h.hover) ui_cursor(ui, CUR_POINTER);

    Rect pic = rect(r.x + 8, r.y + 8, 48, 48);
    letter_thumb(l, i);
    const Image *im = i < l->thumbs.n ? l->thumbs.v[i] : NULL;
    if (im && im->w > 0 && im->h > 0) {
        float s = MAX(pic.w / (float)im->w, pic.h / (float)im->h), w = (float)im->w * s, ph = (float)im->h * s;
        dl_push_clip(ui->d, pic, 6);
        dl_image(ui->d, im, 0, rect(pic.x + (pic.w - w) / 2, pic.y + (pic.h - ph) / 2, w, ph), 0, 1);
        dl_pop_clip(ui->d);
    } else {
        Color ink = kind_ink(a, t->dark);
        dl_rect(ui->d, pic, with_alpha(ink, 0.16f), 6);
        dl_icon(ui->d, file_icon(a->type, a->name), pic.x + 12, pic.y + 12, 24, ink);
    }
    char name[256], size[32];
    file_safe_name(name, sizeof name, a->name);
    size_text(size, sizeof size, a->size);
    bool tools = h.hover || ui_focus_visible(ui, id) || ui_focus_within(ui, r);
    float tx = pic.x + pic.w + 12, tw = r.x + r.w - 12 - tx - (tools ? 32 : 0);
    middle_label(ui, ui_type(ui, T_BODY_MED), rect(tx, r.y + (r.h - ui_line(ui, 20) - ui_line(ui, 18)) / 2, tw, ui_line(ui, 20)), t->text, name);
    ui_textf(ui, rect(tx, r.y + (r.h + ui_line(ui, 20) - ui_line(ui, 18)) / 2, tw, ui_line(ui, 18)), T_SMALL, t->text2, -1, "%s, %s", kind_name(a), size);
    ui_access(ui, id, r, "button", name, size);
    if (tools && ui_icon_button(ui, ID("save %d", i), rect(r.x + r.w - 40, r.y + 16, 32, 32), IC_DOWNLOAD, tr("Save"), BTN_QUIET)) file_save(l->email, i);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 10);
    if (h.clicked) preview_open(l->email, i);
    if (h.right_clicked) reader_menu(l, MENU_FILE, name, NULL, i);
    // The compositor carries it from here: into this window's composer or to another program
    static Id carried;
    if (h.dragging && carried != id) { carried = id; file_drag(l->email, i); }
    if (!h.held && !h.dragging && carried == id) carried = 0;
}

static void files_block(UI *ui, Letter *l, const Email *e, float x, float y, float w) {
    const Theme *t = ui->t;
    int count = file_count(e), cols = file_columns(w), k = 0;
    if (!count) return;
    u64 bytes = 0;
    for (int i = 0; i < e->files.n; i++) if (file_shown(e, i)) bytes += e->files.v[i].size;
    char size[32];
    size_text(size, sizeof size, bytes);
    y += 24;
    ui_separator(ui, rect(x, y, w, 1));
    y += 17;
    if (count == 1) ui_text(ui, rect(x, y, w, 24), T_BODY_MED, t->text, -1, tr("1 file"));
    else ui_textf(ui, rect(x, y, w, 24), T_BODY_MED, t->text, -1, tr("%d files, %s"), count, size);
    if (count > 1) {
        float bw = ui_button_width(ui, IC_DOWNLOAD, tr("Save all"), BTN_QUIET | BTN_SMALL);
        if (ui_button(ui, ID("save all"), rect(x + w - bw + 10, y - 2, bw, 28), IC_DOWNLOAD, tr("Save all"), BTN_QUIET | BTN_SMALL)) file_save_all(l->email);
    }
    y += 36;
    // A few files keep the width of a card, many fill the line
    float cw = count < cols ? MIN(280, (w - FILE_GAP * (float)(cols - 1)) / (float)cols) : (w - FILE_GAP * (float)(cols - 1)) / (float)cols;
    if (cols == 1) cw = MIN(w, 320);
    for (int i = 0; i < e->files.n; i++) {
        if (!file_shown(e, i)) continue;
        file_card(ui, l, &e->files.v[i], i, rect(x + (float)(k % cols) * (cw + FILE_GAP), y + (float)(k / cols) * (FILE_H + FILE_GAP), cw, FILE_H));
        k++;
    }
}

// ── Measuring ───────────────────────────────────────────────────
static float measure72(UI *ui, const Letter *l) {
    static const char sample[] = "The post office on the corner opens at nine and closes at five in winter";
    return ceilf(text_width_l(ui->d, l->opt.body, sample, -1)) * reader_zoom();
}

static float body_pad(const Letter *l) { return l->bleeds || l->lost ? 0 : l->opt.keep_colors && app.ui->t->dark ? 16 : 0; }

float doc_fit(Doc *d, float want, float avail, float zoom, u64 key, u64 *known, float *scale) {
    float parts[3] = {avail, zoom, want};
    enum { FIT_WANT = 1, FIT_LESS, FIT_DONE, FIT_STEPS = 3 }; // the box has one layout at a time and may need a while for it: then it goes on from here
    key = hash_bytes(parts, sizeof parts, key) & ~(u64)FIT_STEPS;
    if ((*known & ~(u64)FIT_STEPS) != key || !(*known & FIT_STEPS)) *known = key | FIT_WANT, *scale = 1;
    if ((*known & FIT_STEPS) == FIT_WANT) {
        float h = doc_layout(d, want, zoom), need = doc_width(d);
        if (doc_waits(d)) return h;
        bool wide = need > want + 1 && need > avail + 1;
        if (wide) *scale = MAX(0.4f, avail / need);
        *known = key | (wide ? FIT_LESS : FIT_DONE);
    }
    if ((*known & FIT_STEPS) == FIT_LESS) {
        float h = doc_layout(d, avail, zoom * *scale), left = doc_width(d); // text wraps differently when smaller: once more if it still sticks out
        if (doc_waits(d)) return h;
        if (left > avail + 1) *scale *= MAX(0.6f, avail / left);
        *known = key | FIT_DONE;
    }
    return doc_layout(d, *scale < 1 ? avail : want, zoom * *scale);
}

int letter_empty(Doc *d, const char *text) {
    if (!html_hollow("", text)) return 0; // nothing better there
    Buf words = {0};
    bool more = doc_blocked_images(d) || doc_has_quote(d);
    if (!more) doc_plain(d, &words);
    buf_str(&words, "");
    more |= html_hollow("", words.p); // it has words
    buf_free(&words);
    return doc_waits(d) || doc_lost(d) ? -1 : !more;
}

static float body_layout(UI *ui, Letter *l, float avail) {
    const Email *e = letter_mail(l);
    if (!e || e->body == BODY_NONE || e->body == BODY_LOADING) return 120;
    if (e->body == BODY_FAILED) return 104;
    if (l->crypto == 1) return 120;
    if (letter_locked(l)) return 0;
    if (l->lost == LOST_SAID) return l->body_h = lost_height(ui, l->why, avail, true);
    if (l->lost && l->words) return l->body_h = plain_height(ui, l->words, l->words_w = MIN(avail, measure72(ui, l)));
    if (!l->doc) return 40;
    float zoom = reader_zoom(), pad = body_pad(l);
    avail -= 2 * pad;
    l->body_h = doc_fit(l->doc, l->designed ? avail : MIN(avail, measure72(ui, l)), avail, zoom, l->doc_key ^ l->type_key, &l->fit_key, &l->body_scale);
    if (l->learnt == 2 && e->html && !l->hollow && !l->pics) { // a style can hide every word, and only now that is known (356)
        int empty = letter_empty(l->doc, e->text);
        if (empty >= 0) l->learnt = 3;
        if (empty > 0) {
            l->hollow = true;
            // So that an answer quotes what is shown (363). It is kept for good: not where another width might show something
            if (e == email_get(l->email) && !strcasestr(e->html, "@media")) email_hollow_found(l->email);
            letter_prepare(ui, l);
            return body_layout(ui, l, avail + 2 * pad);
        }
    }
    l->reading = l->body_h <= 0 && doc_waits(l->doc);
    if (!l->reading) l->reading_since = 0;
    else if (!l->reading_since) l->reading_since = ui->now;
    return l->reading ? 120 : l->body_h + 2 * pad;
}

static float text_width_of_head(float w) { return w - letter_pad(w) - stamp_inset(w) - stamp_size(w) * 1.4f; }
// The name first, and in full: it is what one looks for. The address is always there, for it shows a false name: beside it when at least its
// end with the whole domain has room, else on a line of its own (430)
typedef struct { float name_w, name_h, line_h, tools; bool below; float tall; } HeadRows;
static HeadRows head_rows(UI *ui, const Email *e, float sheet_w) {
    TextStyle st = ui_type(ui, T_HEAD), small = ui_type(ui, T_SMALL);
    const char *name = sender_name(e), *mail = e->from.n ? e->from.v[0].email : "", *domain = strrchr(mail, '@');
    HeadRows h = {.tools = sheet_w < 480 ? 0 : 104, .name_h = MAX(22, ceilf(st.size * 1.3f)), .line_h = MAX(20, ceilf(small.size * 1.4f))};
    float all = text_width_of_head(sheet_w) - h.tools;
    h.name_w = MIN(text_width_l(ui->d, st, name, -1) + 1, all);
    if (*mail && !str_eq(name, mail)) {
        float left = all - h.name_w - 8, room = (left - text_width_l(ui->d, small, "…", -1)) * 0.7f; // address_fit gives the end that much
        h.below = text_width_l(ui->d, small, mail, -1) > left && text_width_l(ui->d, small, domain ? domain : mail, -1) > room;
    }
    h.tall = h.name_h + (float)(2 + h.below) * h.line_h + 2;
    return h;
}

float letter_measure(UI *ui, Letter *l, float w, bool subject) {
    const Email *e = email_get(l->email), *b = letter_mail(l);
    if (!e || !b) return 0;
    float pad = letter_pad(w), inner = w - 2 * pad, tw = text_width_of_head(w);
    LetterSize s = {0};
    s.subject = subject ? subject_block(ui, l, rect(0, 0, tw, 0), false) + 16 : 0;
    float rows = head_rows(ui, e, w).tall;
    s.head = MAX(s.subject + rows, stamp_inset(w) + stamp_height(w) - pad + 8);
    s.details = l->details ? 12 + details_block(ui, l, e, 0, 0, inner, false) : 0;
    s.notices = notices_block(ui, l, 0, 0, inner, false);
    if (s.notices) s.notices += 12; // 20 above the notices, 24 to the text
    if (letter_card(l)) s.invite = event_card_height(l->invite, letter_said(l), MIN(inner, 520)) + 24;
    // Lines of text that end before the stamp begins need not wait for its lower edge
    bool beside = l->doc && !l->designed && !l->opt.keep_colors && !s.details && !s.notices && !s.invite && MIN(inner, measure72(ui, l)) <= tw;
    if (beside) s.head = s.subject + rows;
    s.body_y = pad + s.head + s.details + 20 + (beside ? 4 : 0) + s.notices + s.invite;
    s.body = body_layout(ui, l, l->bleeds ? w : inner);
    if (beside) s.body = MAX(s.body, stamp_inset(w) + stamp_height(w) + 8 - s.body_y);
    s.files = files_tall(b, inner);
    s.total = ceilf(s.body_y + s.body + s.files + (l->bleeds && s.files <= 0 ? 0 : pad));
    l->size = s;
    return s.total;
}

Rect letter_body(const Letter *l, Rect sheet) {
    if (l->bleeds) return rect(sheet.x, roundf(sheet.y + l->size.body_y), sheet.w, l->body_h);
    float pad = letter_pad(sheet.w), own = body_pad(l);
    return rect(sheet.x + pad + own, roundf(sheet.y + l->size.body_y + own), sheet.w - 2 * pad - 2 * own, l->body_h);
}

// ── The stamp ───────────────────────────────────────────────────
#define LAND_S 0.26 // how long the postmark takes to come down

void letter_stamp(UI *ui, Rect r, const Email *e, float cancel) {
    static const Addr nobody = {"", ""};
    if (!letter_forged(e)) { stamp_view(r, e->from.n ? &e->from.v[0] : &nobody, cancel, e->sent ? e->sent : e->date); return; }
    // The place for it, as printed on an envelope
    Color line = with_alpha(ui->t->text, ui->t->dark ? .26f : .30f);
    float step = r.w < 40 ? 4 : 6;
    for (int k = 0; k < 2; k++) {
        float y = k ? r.y + r.h - .5f : r.y + .5f, x = k ? r.x + r.w - .5f : r.x + .5f;
        for (float p = step / 4; p < r.w - 1; p += step) dl_line(ui->d, r.x + p, y, r.x + MIN(p + step / 2, r.w), y, 1, line);
        for (float p = step / 4; p < r.h - 1; p += step) dl_line(ui->d, x, r.y + p, x, r.y + MIN(p + step / 2, r.h), 1, line);
    }
}

static void stamp(UI *ui, Letter *l, const Email *e, Rect r, Rect view) {
    static const Addr nobody = {"", ""};
    const Addr *who = e->from.n ? &e->from.v[0] : &nobody;
    if (letter_forged(e)) { // nothing vouches for him, and nothing lands
        letter_stamp(ui, r, e, 0);
        ui_access(ui, ID("stamp"), r, "image", tr("No stamp: it is not proven who sent this"), NULL);
        l->was_seen = true, l->land_wanted = false;
        return;
    }
    bool seen = e->flags & F_SEEN && !(e->flags & F_DRAFT) && !outbox_for(e->id).id && !lies_scheduled(e); // the post has not had it yet
    float cancel = seen ? 1 : 0, press = 0;
    if (seen && !l->was_seen) {
        l->was_seen = true;
        l->land_wanted = !ui->reduce_motion;
        l->land_at = 0;
    } else if (!seen) l->was_seen = l->land_wanted = false;
    if (l->land_wanted) {
        // A letter further down gets its postmark when it comes into sight
        bool visible = r.y + r.h * 0.4f > view.y && r.y + r.h * 0.6f < view.y + view.h;
        if (!l->land_at && visible) l->land_at = ui->now;
        double k = l->land_at ? (ui->now - l->land_at) / LAND_S : 0;
        if (k >= 1) l->land_wanted = false;
        else {
            // Falls faster and faster, hits, and the paper gives a little
            float hit = 0.58f, p = (float)k / hit;
            cancel = p < 1 ? p * p : 1;
            if (p >= 1) press = sinf(((float)k - hit) / (1 - hit) * (float)M_PI);
            if (l->land_at) ui_repaint(ui); // out of sight it waits: scrolling draws a frame by itself
        }
    }
    if (press > 0) dl_push_zoom(ui->d, r.x + r.w / 2, r.y + r.h / 2, 1 - 0.045f * press);
    letter_stamp(ui, r, e, cancel);
    if (press > 0) dl_pop_zoom(ui->d);
    Id id = ID("stamp");
    Hit h = ui_hit(ui, id, r);
    if (h.hover) ui_cursor(ui, CUR_POINTER);
    if (e->from.n) {
        char when[80];
        time_long(when, sizeof when, e->sent ? e->sent : e->date);
        ui_access(ui, id, r, "image", arena_printf(&ui->frame, tr("Stamp of %s"), who_name(who)), when);
        if (h.clicked) contact_card_open(who->email, who->name, r);
        if (h.right_clicked) reader_menu(l, MENU_ADDR, who->email, who->name, 0);
    }
}

// ── The head ────────────────────────────────────────────────────
static void letter_tools(UI *ui, Letter *l, const Email *e, Rect sheet, float right, float y) {
    bool star = e->flags & F_STAR, over = ui_hover(ui, ID("sheet"), sheet) || ui_focus_within(ui, sheet);
    if (!over && !star) return;
    if (over && !(e->flags & F_DRAFT) && ui_icon_button(ui, ID("reply"), rect(right - 96, y, 32, 32), IC_REPLY, tr("Reply to this letter"), BTN_QUIET)) {
        reader_answer(l->email, false, false, false, NULL);
    }
    if (over && ui_icon_button(ui, ID("more"), rect(right - 64, y, 32, 32), IC_MORE, tr("More for this letter"), BTN_QUIET)) reader_menu(l, MENU_LETTER, NULL, NULL, 0);
    float x = right - 32; // the star keeps its place, the others come and go beside it
    if (ui_icon_button(ui, ID("star"), rect(x, y, 32, 32), star ? IC_STAR_FILL : IC_STAR, star ? tr("Remove star") : tr("Star"), BTN_QUIET | (letter_may(CMD_STAR, l->email) ? 0 : BTN_DISABLED)))
        act_flag(&l->email, 1, F_STAR, !star);
    if (star) ui_star(ui, x + 7, y + 7, 18);
}

// "Always tell": not to strangers who are after something, not to lists, and to nobody but the sender
static bool seen_by_us(const Letter *l, const Email *e) {
    return cfg.receipts == 1 && e->headers && !letter_receipt_to(l) && !l->receipt && !l->lost && e->flags & F_MDN_ASKED && e->flags & F_SEEN && l->checked && l->warning < WARN_LINKS && l->crypto != 1 && (!l->sec || seal_of(l->sec) < SEAL_DOUBTFUL) &&
           !(e->flags & (F_JUNK | F_BULK)) && e->from.n && !reader_is_me(e->from.v[0].email);
}

static void head(UI *ui, Letter *l, const Email *e, Rect r, Rect view, bool subject) {
    const Theme *t = ui->t;
    float pad = letter_pad(r.w), x = r.x + pad, y = r.y + pad, w = text_width_of_head(r.w), size = stamp_size(r.w), in = stamp_inset(r.w);
    if (subject) subject_block(ui, l, rect(x, y - 4, w, 0), true);
    y += l->size.subject;

    static const Addr nobody = {"", ""};
    const Addr *from = e->from.n ? &e->from.v[0] : &nobody;
    const char *name = sender_name(e);
    TextStyle st = ui_type(ui, T_HEAD), small = ui_type(ui, T_SMALL);
    HeadRows rows = head_rows(ui, e, r.w);
    float tools = rows.tools, all = w - tools, nw = rows.name_w;
    Rect nr = rect(x, y - 2, nw, rows.name_h + 2);
    Id id = ID("from");
    Hit h = ui_hit(ui, id, nr);
    dl_label(ui->d, st, nr, -1, h.hover ? t->link : t->text, name_fit(ui, st, name, nw), -1);
    if (h.hover) ui_cursor(ui, CUR_POINTER), name_line(ui, x, y + 15, text_width_l(ui->d, st, name, -1), nw);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(nr, -4, -1), 6);
    ui_access(ui, id, nr, "button", name, from->email);
    if (h.clicked) contact_card_open(from->email, from->name, nr);
    if (h.right_clicked) reader_menu(l, MENU_ADDR, from->email, from->name, 0);
    // The address itself, when the name hides it
    Rect ar = rows.below ? rect(x, y + rows.name_h, all, rows.line_h) : rect(x + nw + 8, y - 1, all - nw - 8, rows.name_h + 2);
    if (e->from.n && !str_eq(name, from->email)) dl_label(ui->d, small, ar, -1, t->text2, address_fit(ui, small, from->email, ar.w), -1);
    float ty = y + rows.name_h + (rows.below ? rows.line_h : 0);

    bool details = l->details; // as measured: a click below counts from the next frame on
    char to[400], when[100];
    recipients_short(e, to, sizeof to);
    float tow = MIN(text_width_l(ui->d, small, to, -1), w - 20);
    Rect tr_ = rect(x, ty, tow + 20, rows.line_h);
    ty += rows.line_h;
    id = ID("to");
    h = ui_hit(ui, id, tr_);
    dl_label(ui->d, small, rect(x, tr_.y, tow + 1, tr_.h), -1, h.hover ? t->text : t->text2, to, -1);
    dl_icon(ui->d, l->details ? IC_CHEVRON_UP : IC_CHEVRON_DOWN, x + tow + 4, tr_.y + roundf((tr_.h - 14) / 2), 14, h.hover ? t->text : t->text2);
    if (h.hover) ui_cursor(ui, CUR_POINTER);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(tr_, -4, 0), 6);
    ui_tooltip(ui, id, tr_, l->details ? tr("Hide the details") : tr("Show the details"));
    ui_access(ui, id, tr_, "button", to, NULL);
    if (h.clicked) { l->details = !l->details; ui_repaint(ui); }
    time_long(when, sizeof when, e->sent ? e->sent : e->date);
    if (text_width_l(ui->d, small, when, -1) > w) time_exact(when, sizeof when, e->sent ? e->sent : e->date); // the weekday goes, not the time (370)
    if (outbox_for(e->id).id || lies_scheduled(e)) when[0] = 0; // it has no date of sending yet
    if (e->flags & F_DRAFT) ui_text(ui, rect(x, ty, w, rows.line_h), T_SMALL, t->danger, -1, tr("Draft"));
    else {
        float dw = dl_label(ui->d, small, rect(x, ty, w, rows.line_h), -1, t->text2, when, -1);
        if (e->list_unsub && l->unsub == 0 && l->warning < WARN_LINKS && !(e->flags & F_JUNK) && (!l->sec || seal_of(l->sec) < SEAL_DOUBTFUL) && dw + 24 + text_width_l(ui->d, small, tr("Unsubscribe"), -1) < w && ui_link(ui, ID("unsubscribe"), x + dw + 16, ty + roundf(rows.line_h * 0.7f), T_SMALL, tr("Unsubscribe"))) letter_unsubscribe(l);
    }
    if (seen_by_us(l, e)) { l->receipt = 3; act_read_receipt(l->email, true); }
    stamp(ui, l, e, rect(r.x + r.w - in - size, r.y + in, size, stamp_height(r.w)), view);
    if (tools > 0) letter_tools(ui, l, e, r, x + w, y - 6);

    if (details) details_block(ui, l, e, x, r.y + pad + l->size.head + 12, r.w - 2 * pad, true);
}

// ── The text ────────────────────────────────────────────────────
static void picture_open(Letter *l, const char *src) {
    if (!str_istarts(src, "cid:")) return;
    const Email *e = letter_mail(l);
    for (int i = 0; e && i < e->files.n; i++) {
        const char *c = e->files.v[i].cid;
        if (c && *c == '<') c++;
        if (c && strcspn(c, ">") == strlen(src + 4) && !strncasecmp(c, src + 4, strlen(src + 4))) { preview_open(l->email, i); return; }
    }
}

// Words of a link for the ear: one line, or what the picture shows
static const char *spoken(UI *ui, const DocHit *h) {
    char s[160];
    int k = 0;
    for (const char *c = h->text ? h->text : ""; *c && (k < 150 || (k < 158 && ((u8)*c & 0xC0) == 0x80)); c++) if ((u8)*c > ' ') s[k++] = *c; else if (k && s[k - 1] != ' ') s[k++] = ' ';
    while (k && s[k - 1] == ' ') k--;
    return k ? arena_printf(&ui->frame, "%.*s", k, s) : h->alt && *h->alt ? h->alt : h->href;
}

static bool quote_button(UI *ui, Rect at, bool folded) {
    Id id = ID("quoted");
    Rect r = rect(at.x - 6, at.y - 2, 48 * reader_zoom(), at.h + 4);
    Hit h = ui_hit(ui, id, r);
    if (h.hover) ui_cursor(ui, CUR_POINTER);
    const char *name = folded ? tr("Show quoted text") : tr("Hide quoted text");
    ui_access(ui, id, r, "button", name, NULL);
    ui_tooltip(ui, id, r, name);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, 3, 3), 10);
    return h.clicked;
}

// The places in the text that Tab goes to: the links, and between them the button for what is quoted. The pointer needs
// none of this: a link takes presses only while the keyboard or a screen reader is on it, so that text can be selected from there
static void body_stops(UI *ui, Letter *l, Rect r, Rect view) {
    Rect k;
    bool folded, button = doc_quote_button(l->doc, &folded, &k), turn = false;
    Rect fold = rect(r.x + k.x, r.y + k.y, k.w, k.h);
    for (int i = 0; doc_link_place(l->doc, i, &k); i++) {
        if (button && r.y + k.y > fold.y) { turn = quote_button(ui, fold, folded); button = false; }
        Rect at = rect(r.x + k.x, r.y + k.y, k.w, k.h);
        if (k.w <= 0 || at.y > view.y + 2 * view.h || at.y + at.h < view.y - view.h) continue;
        Id id = ID("link %d", i);
        ui_focusable(ui, id, at);
        bool here = ui_has_focus(ui, id) && ui_focus_visible(ui, id);
        if (!here && (at.y > view.y + view.h || at.y + at.h < view.y)) continue;
        DocHit h;
        if (!doc_link(l->doc, i, &h) || !h.href) continue;
        const char *name = spoken(ui, &h);
        ui_access(ui, id, at, "link", name, h.href);
        if (!here && !ui_access_wanted(ui)) continue;
        Hit hit = ui_hit(ui, id, at);
        if (hit.hover) ui_cursor(ui, CUR_POINTER);
        if (here || hit.hover) reader_status(h.href, h.deceptive);
        if (here) ui_focus_ring(ui, inset(at, 0, 1), 4);
        if (hit.right_clicked) reader_menu(l, MENU_LINK, h.href, h.text, h.deceptive);
        if (hit.clicked) reader_follow(&h);
    }
    if (button) turn = quote_button(ui, fold, folded);
    if (!turn) return;
    // Only now: with this the letter has no places any more until it is laid out for the next frame
    doc_toggle_quote(l->doc);
    l->dug = false;
    l->turned++;
    ui_repaint(ui);
}

// The words, for those who hear them
static void body_spoken(UI *ui, Letter *l, Id id, Rect area) {
    if (!ui_access_wanted(ui)) return;
    bool folded = false;
    Rect at;
    doc_quote_button(l->doc, &folded, &at);
    u64 key = l->doc_key * 2 + folded + 1;
    if (key != l->plain_key) {
        l->plain.n = 0;
        doc_plain(l->doc, &l->plain);
        buf_add(&l->plain, "", 0);
        if (!doc_waits(l->doc)) l->plain_key = key;
    }
    const Email *e = email_get(l->email);
    char subject[400];
    subject_text(e, subject, sizeof subject);
    ui_access(ui, id, area, "document", subject, l->plain.p);
    ui_access_caret(ui, id, 0, 0, 0, TEXT_MULTILINE | TEXT_READONLY);
}

static void body(UI *ui, Letter *l, Rect r, Rect view) {
    const Theme *t = ui->t;
    const Email *e = letter_mail(l);
    bool reads = l->doc && l->reading && !l->lost;
    if (reads && ui->now - l->reading_since < 0.3) { ui_repaint_in(ui, 0.3 - (ui->now - l->reading_since)); return; } // mostly it is here before anybody could read that
    if (!e || e->body == BODY_NONE || e->body == BODY_LOADING || (l->crypto == 1 && e->body == BODY_READY) || reads) {
        ui_spinner(ui, r.x + 10, r.y + 14, 8, t->text3);
        ui_text(ui, rect(r.x + 28, r.y + 4, r.w - 28, 20), T_BODY, t->text2, -1, tr("Loading the letter"));
        return;
    }
    if (e->body == BODY_FAILED) {
        bool on = mail_online();
        ui_text(ui, rect(r.x, r.y, r.w, 24), T_BODY_BOLD, t->text, -1, tr("The text of this letter could not be loaded"));
        ui_text(ui, rect(r.x, r.y + 24, r.w, 20), T_BODY, t->text2, -1, on ? tr("The server did not answer. Try again in a moment.") : tr("You are offline. It will load when you are back online."));
        float bw = ui_button_width(ui, IC_REFRESH, tr("Try again"), 0);
        if (ui_button(ui, ID("retry"), rect(r.x, r.y + 56, bw, 32), IC_REFRESH, tr("Try again"), 0)) mail_want_body(l->email);
        return;
    }
    if (l->lost && !letter_locked(l)) {
        if (l->lost == LOST_WORDS && l->words) { plain_view(ui, ID("plain"), l->words, rect(r.x, r.y, l->words_w, r.h), true); return; }
        LostSay say = lost_view(ui, r, l->why, true, false);
        if (say == LOST_PLAIN) letter_bare(l);
        if (say == LOST_AGAIN) letter_again(l);
        if (say) { reader_focus(); ui_repaint(ui); }
        return;
    }
    if (!l->doc) return;
    if (body_pad(l) > 0) dl_rect(ui->d, inset(r, -16, -16), 0xFFFFFFFF, 6);
    Rect area = rect_and(l->bleeds ? r : inset(r, -8, 0), view);
    if (area.w <= 0 || area.h <= 0) return;
    Id id = ID("text");
    Hit h = ui_hit(ui, id, area);
    float x = ui->mx - r.x, y = ui->my - r.y;
    DocHit at = {0};
    bool on = h.hover && doc_hit(l->doc, x, y, &at);
    body_spoken(ui, l, id, area);
    if (h.hover || h.held) ui_track(ui);
    if (h.hover) ui_cursor(ui, on && !h.dragging && at.href ? CUR_POINTER : CUR_TEXT);
    if (on && at.href && !h.held) reader_status(at.href, at.deceptive);

    if (h.pressed) {
        reader_focus();
        reader_select_only(l);
        l->moved = h.clicks > 1;
        doc_select_start(l->doc, x, y, h.clicks);
    } else if (h.held && (fabsf(h.drag_dx) > 3 || fabsf(h.drag_dy) > 3 || h.dragging)) {
        l->moved = true;
        doc_select_to(l->doc, x, y);
        float over = ui->my < view.y + 8 ? ui->my - view.y - 8 : ui->my > view.y + view.h - 8 ? ui->my - view.y - view.h + 8 : 0;
        if (over != 0) { reader_auto_scroll(over * (float)ui->dt * 12); ui_repaint(ui); }
    }
    if ((h.clicked || h.dropped) && l->moved && doc_has_selection(l->doc)) {
        reader_marked(l);
    } else if (h.clicked && !l->moved) {
        doc_select_clear(l->doc);
        if (on && at.href) reader_follow(&at);
        else if (on && at.image_src) picture_open(l, at.image_src);
    }
    if (h.right_clicked) {
        reader_focus();
        if (on && at.href) reader_menu(l, MENU_LINK, at.href, at.text, at.deceptive);
        else if (doc_has_selection(l->doc)) reader_menu(l, MENU_TEXT, NULL, NULL, 0);
        else if (on && at.image_src) reader_menu(l, MENU_IMAGE, at.image_src, at.alt, 0);
        else reader_menu(l, MENU_LETTER, NULL, NULL, 0);
    }
    if (l->bleeds) dl_push_clip(ui->d, rect(r.x, r.y - 12, r.w, r.h + 12), l->size.files > 0 ? 0 : 10); // the lower corners of the sheet
    else dl_push_clip(ui->d, rect_and(inset(r, -8, -4), view), 0);
    if (l->bleeds && l->opt.keep_colors && t->dark) dl_rect(ui->d, r, 0xFFFFFFFF, 0);
    doc_draw(l->doc, ui->d, r.x, r.y, rect_and(r, view));
    dl_pop_clip(ui->d);
    body_stops(ui, l, r, view);
}

// ── The sheet ───────────────────────────────────────────────────
void letter_draw(UI *ui, Letter *l, Rect r, Rect view, bool subject) {
    const Email *e = email_get(l->email), *b = letter_mail(l);
    if (!e || !b) return;
    const Theme *t = ui->t;
    dl_rect(ui->d, r, t->sheet, 10);
    if (!t->dark) dl_border(ui->d, r, t->line, 10, 1);
    ui_access(ui, ID("sheet"), r, "article", sender_name(e), e->preview);
    float pad = letter_pad(r.w), x = r.x + pad, w = r.w - 2 * pad, y = r.y + pad + l->size.head + l->size.details + 20;
    head(ui, l, e, r, view, subject);
    if (l->size.notices > 0) notices_block(ui, l, x, y, w, true);
    y += l->size.notices;
    if (letter_card(l)) view_event_card(l->invite, letter_said(l), rect(x, y, MIN(w, 520), l->size.invite - 24));
    body(ui, l, letter_body(l, r), view);
    if (l->bleeds && !t->dark) dl_border(ui->d, r, t->line, 10, 1);
    files_block(ui, l, b, x, r.y + l->size.body_y + l->size.body, w);
}

void letter_draw_folded(UI *ui, Letter *l, Rect r, bool first, bool last) {
    const Theme *t = ui->t;
    const Email *e = email_get(l->email);
    if (!e) return;
    static const Addr nobody = {"", ""};
    const Addr *from = e->from.n ? &e->from.v[0] : &nobody;
    float pad = letter_pad(r.w), round[4] = {first ? 10 : 0, first ? 10 : 0, last ? 10 : 0, last ? 10 : 0};
    Id id = ID("folded");
    Hit h = ui_hit(ui, id, r);
    dl_rect4(ui->d, r, mix(t->ink, t->sheet, t->dark ? 0.55f : 0.6f), round);
    if (h.hover) { dl_rect4(ui->d, r, t->hover, round); ui_cursor(ui, CUR_POINTER); }
    if (!last) dl_rect(ui->d, rect(r.x + pad, r.y + r.h - 1, r.w - 2 * pad, 1), t->line, 0);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, 2, 2), 8);

    bool narrow = r.w < 480, unread = !(e->flags & F_SEEN), waits = outbox_for(e->id).id || lies_scheduled(e);
    char when[60], name[160];
    snprintf(name, sizeof name, "%s", reader_is_me(from->email) ? tr("Me") : sender_name(e));
    time_short(when, sizeof when, e->date);
    if (waits) snprintf(when, sizeof when, "%s", tr("Not sent yet"));
    float size = 25, right = r.x + r.w - stamp_inset(r.w), mid = r.y + r.h / 2;
    letter_stamp(ui, rect(right - size, mid - 15, size, 30), e, e->flags & F_DRAFT || unread || waits ? 0 : 1);
    right -= size + 16;
    float dw = text_width_l(ui->d, ui_type(ui, T_SMALL), when, -1);
    ui_text(ui, rect(right - dw - 1, r.y, dw + 2, r.h), T_SMALL, t->text2, -1, when);
    right -= dw + 16;
    if (file_count(e)) { dl_icon(ui->d, IC_ATTACH, right - 14, mid - 7, 14, t->text2); right -= 22; }
    if (e->flags & F_STAR) { ui_star(ui, right - 14, mid - 7, 14); right -= 22; }
    float x = r.x + pad, nw = narrow ? 104 : 152;
    Type face = unread ? T_BODY_BOLD : T_BODY_MED;
    ui_text(ui, rect(x, r.y, nw - 12, r.h), face, t->text, -1, name_fit(ui, ui_type(ui, face), name, nw - 12));
    if (e->flags & F_DRAFT) {
        float w = text_width_l(ui->d, ui_type(ui, T_BODY), tr("Draft"), -1);
        ui_text(ui, rect(x + nw, r.y, w + 2, r.h), T_BODY, t->danger, -1, tr("Draft"));
        nw += w + 8;
    }
    if (right - x - nw > 40) ui_text(ui, rect(x + nw, r.y, right - x - nw, r.h), T_BODY, t->text2, -1, e->preview ? e->preview : "");
    ui_access(ui, id, r, "button", name, e->preview);
    if (h.clicked) reader_fold(l, true);
}
