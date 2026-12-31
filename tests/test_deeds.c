// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sh*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// What is done to letters from the list: random stories of actions, Undo, Redo, and of what another computer does meanwhile, against a
// plain model of letters, mailboxes and marks. An action changes the letters that are shown as chosen, and no others; Undo brings back
// exactly those; what cannot be brought back is said. `test_deeds SEED` plays one story aloud, `test_deeds stories N FIRST` so many.
#include "app/shell.h"
#include "base/loop.h"
#include "mail/model.h"
#include "ui/ui_impl.h"
#include "steady.h"
#include "app_alone.h"
#include <sys/stat.h>

void script_run(const char *path) { (void)path; }
static int checks, failed;
static u32 seed;
static bool aloud;
static Buf story; // what has been done so far, for when it goes wrong
static int broken; // in this story
#define TELL(...) do { size_t from_ = story.n; buf_fmt(&story, __VA_ARGS__); if (aloud) printf("%s", story.p + from_); } while (0)
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define WRONG(...) do { failed++; if (!broken++) { printf("story %u:\n%s  WRONG: ", seed, story.p ? story.p : ""); printf(__VA_ARGS__); puts(""); } } while (0)

static u64 dice;
static int roll(int n) { // splitmix64
    u64 z = dice += 0x9E3779B97F4A7C15u;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9u, z = (z ^ z >> 27) * 0x94D049BB133111EBu;
    return (int)((z ^ z >> 31) % (u64)n);
}

// ── The plain model ─────────────────────────────────────────────
enum { LETTERS = 14, TALKS = 7, ACCOUNTS = 3, PLACES = 9 };
enum { INBOX, ARCHIVE, SENT, TRASH, SPAM, SNOOZED, WORK, HOME, LOOK }; // LOOK: only in the account that somebody shares, and only to be read
enum { READ = 1, STAR = 2, PIN = 4, JUNK = 8, MUTE = 16, LABEL_A = 32, LABEL_B = 64 };
#define B(x) (1u << (x))
#define KEPT (B(INBOX) | B(ARCHIVE) | B(SENT) | B(SNOOZED) | B(WORK) | B(HOME) | B(LOOK))
typedef struct { int id, talk, account, from; u32 in, marks; bool there; } Plain; // from: 0 oneself, else a sender
typedef struct { Plain v[LETTERS + 8]; int n; bool box[ACCOUNTS + 1][PLACES]; } World;
static World w;
static int box_ids[ACCOUNTS + 1][PLACES], label_ids[2], first_id;
static const u32 FLAG[] = {F_SEEN, F_STAR, F_PINNED, F_JUNK, F_MUTED};
static const char *const PLACE[] = {"Inbox", "Archive", "Sent", "Trash", "Spam", "Snoozed", "Work", "Home", "Look"};
static bool lent(int account) { return account == 3; }

static Plain now_of(const Plain *p) { // the letter as the program has it
    Plain is = *p;
    const Email *e = m.em[p->id]; // one that is deleted and could still come back is out of sight, and goes on being what it is
    is.in = is.marks = 0;
    is.there = email_live(p->id);
    if (!e) return is;
    for (int i = 0; i < e->boxes.n; i++) for (int k = 0; k < PLACES; k++) if (box_ids[p->account][k] == e->boxes.v[i]) is.in |= B(k);
    for (int i = 0; i < COUNT(FLAG); i++) if (e->flags & FLAG[i]) is.marks |= B(i);
    for (int i = 0; i < e->labels.n; i++) for (int k = 0; k < 2; k++) if (label_ids[k] == e->labels.v[i]) is.marks |= k ? LABEL_B : LABEL_A;
    return is;
}
static World world_now(void) { World x = w; for (int i = 0; i < x.n; i++) x.v[i] = now_of(&w.v[i]); return x; }
static const char *say(const Plain *p) {
    static char out[4][160];
    static int at;
    char *s = out[at++ & 3];
    int n = snprintf(s, 160, "%d (talk %d, account %d, from %d)%s", p->id - first_id, p->talk, p->account, p->from, p->there ? "" : " gone");
    for (int k = 0; k < PLACES; k++) if (p->in & B(k)) n += snprintf(s + n, 160 - (size_t)n, " %s", PLACE[k]);
    snprintf(s + n, 160 - (size_t)n, " marks %x", p->marks);
    return s;
}
static void same(const World *want, const char *what) { // the program against the plain model
    for (int i = 0; i < want->n; i++) {
        const Plain is = now_of(&want->v[i]), *p = &want->v[i];
        checks++;
        if (is.there != p->there || (p->there && (is.in != p->in || is.marks != p->marks))) { WRONG("%s: is %s, should be %s", what, say(&is), say(p)); return; }
    }
}

// ── What may be done, and what it does: the rules in plain words ─
static bool may(const Plain *a, const Plain *b) { // in somebody else's Look nothing may be changed
    return a->account != 3 || !(a->in & B(LOOK)) || (b->in & B(LOOK) && a->marks == b->marks && a->there == b->there);
}
typedef enum { D_READ, D_UNREAD, D_STAR, D_PIN, D_MUTE, D_ARCHIVE, D_DELETE, D_SPAM, D_INBOX, D_MOVE, D_LABEL, D_FOREVER, D_ALL_READ, D_BLOCK, D_COUNT } Deed_;
static const char *const DEED[] = {"read", "unread", "star", "pin", "mute", "archive", "delete", "spam", "to the inbox", "move", "label", "delete for good", "all read", "block"};
typedef struct { int box, label; bool search; } View_; // box: a place, or -1: all inboxes, -6: all mail. search: from:ana
static View_ view;
static int view_account;
static bool hidden(const Plain *p) { return p->in & (B(TRASH) | B(SPAM)) && !(p->in & KEPT); }
static bool shown(const Plain *p) { // it is what makes its conversation stand in the list
    if (!p->there) return false;
    if (view.box >= 0) return p->account == view_account && p->in & B(view.box);
    if (hidden(p)) return false;
    if (view.label) return p->marks & (view.label == 1 ? LABEL_A : LABEL_B);
    if (view.search) return p->from == 1;
    return view.box == -1 ? (p->in & B(INBOX)) != 0 : true;
}
static bool row_shown(const World *x, int talk) { for (int i = 0; i < x->n; i++) if (x->v[i].talk == talk && shown(&x->v[i])) return true; return false; }
static bool in_talk(const World *x, int i) { // it belongs to the conversation as one sees it here
    const Plain *p = &x->v[i];
    if (!p->there) return false;
    if (!hidden(p) || shown(p) || (view.box >= 0 && B(view.box) & (B(TRASH) | B(SPAM)))) return true;
    for (int k = 0; k < x->n; k++) if (x->v[k].talk == p->talk && x->v[k].there && !hidden(&x->v[k])) return false;
    return true;
}
static bool lies_here(const Plain *p) { return view.box >= 0 ? (p->account == view_account && p->in & B(view.box)) : !(p->in & (B(SENT) | B(TRASH))); }
static bool chosen_talk[TALKS];
static bool meant[LETTERS + 8]; // the letters that a deed is about
static void meant_by(const World *x, Deed_ d) {
    const bool all = d == D_READ || d == D_MUTE || d == D_LABEL, nowhere = view.box == -6;
    for (int t = 0; t < TALKS; t++) {
        bool any = false;
        for (int i = 0; i < x->n; i++) if (x->v[i].talk == t) meant[i] = chosen_talk[t] && in_talk(x, i) && (all || (d == D_DELETE && nowhere) || lies_here(&x->v[i])), any |= meant[i];
        for (int i = 0; i < x->n && !any; i++) if (x->v[i].talk == t) meant[i] = chosen_talk[t] && in_talk(x, i);
    }
}
static int newest(const World *x, const bool *of, int talk) { int best = -1; for (int i = 0; i < x->n; i++) if (of[i] && x->v[i].talk == talk) best = i; return best; } // they are in the order of their dates
static u32 elsewhere(const Plain *p, u32 here) { return p->in & KEPT & ~here; }
static u32 here_box(const Plain *p) { const int b = view.label || view.search ? -6 : view.box == -1 ? INBOX : view.box; return b >= 0 && p->in & B(b) ? B(b) : 0; }
static void put(Plain *p, int place) { p->in = B(place); if (place != SPAM) p->marks &= ~(u32)JUNK; }
static void take_out(Plain *p, u32 here, u32 to) { p->in = (p->in & ~here) | to; if (here == B(SPAM)) p->marks &= ~(u32)JUNK; }
static int to_place; // of D_MOVE
static void archived(const World *x, World *y) { // of each conversation what lies in the inbox, snoozed or in spam; else what lies in a mailbox of one's own; else all the rest
    const u32 lying = B(INBOX) | B(SNOOZED) | B(SPAM);
    for (int t = 0; t < TALKS; t++) {
        int step = 3;
        for (int i = 0; i < x->n; i++) if (meant[i] && x->v[i].talk == t) step = MIN(step, x->v[i].in & lying ? 0 : !(x->v[i].in & (B(SENT) | B(TRASH) | B(ARCHIVE))) ? 1 : !(x->v[i].in & B(ARCHIVE)) ? 2 : 3);
        for (int i = 0; i < x->n; i++) {
            Plain *p = &y->v[i];
            if (!meant[i] || p->talk != t || step == 3) continue;
            if (step == 0) { if (!(p->in & lying)) continue; p->in &= ~lying; if (!p->in) p->in = B(ARCHIVE); p->marks &= ~(u32)JUNK; continue; }
            if (step == 1 ? p->in & (B(SENT) | B(TRASH) | B(ARCHIVE)) : p->in & B(ARCHIVE)) continue;
            const u32 here = here_box(p);
            if (here && elsewhere(p, here)) take_out(p, here, B(ARCHIVE)); else p->in = B(ARCHIVE), p->marks &= ~(u32)JUNK;
        }
    }
}
static void deed(const World *x, World *y, Deed_ d) { // y begins as a copy of x
    int many = 0;
    bool any = false, others = false;
    for (int i = 0; i < x->n; i++) many += meant[i];
    const u32 mark = d == D_STAR ? STAR : d == D_PIN ? PIN : d == D_MUTE ? MUTE : 0;
    for (int i = 0; i < x->n; i++) if (meant[i]) any |= x->v[i].marks & mark, others |= !(x->v[i].in & B(SENT));
    if (d == D_ARCHIVE) archived(x, y);
    for (int i = 0; i < x->n; i++) {
        Plain *p = &y->v[i];
        const u32 here = here_box(p);
        if (!meant[i]) continue;
        switch (d) {
        case D_READ: p->marks |= READ; break;
        case D_STAR: case D_PIN: if (any) p->marks &= ~mark; else if (newest(x, meant, p->talk) == i) p->marks |= mark; break;
        case D_MUTE: if (any) p->marks &= ~(u32)MUTE; else { p->marks |= MUTE; if (p->in & B(INBOX)) p->in = (p->in & ~B(INBOX)) | B(ARCHIVE); } break;
        case D_DELETE:
            if (here && elsewhere(p, here)) take_out(p, here, 0);
            else if (!(p->in & B(TRASH)) || elsewhere(p, 0)) put(p, TRASH);
            break;
        case D_SPAM: if (!(many > 1 && !p->from) && !(p->in & B(SPAM) && p->marks & JUNK)) p->in = B(SPAM), p->marks |= JUNK; break;
        case D_INBOX: case D_MOVE: {
            const int to = d == D_INBOX ? INBOX : to_place;
            if ((others && p->in & B(SENT)) || p->in == B(to)) break;
            if (here && here != B(to) && elsewhere(p, here)) take_out(p, here, B(to)); else put(p, to);
            break;
        }
        case D_LABEL: p->marks |= LABEL_A; break;
        case D_FOREVER: if (here && p->in != here) take_out(p, here, 0); else p->there = false; break;
        default: break;
        }
    }
    for (int i = 0; i < x->n; i++) if (!may(&x->v[i], &y->v[i])) y->v[i] = x->v[i];
}
// Undo in plain words: of each letter that the deed changed only what it changed goes back. A letter that would lie nowhere stays as it is
static int nowhere_, gone_, moved_;
static bool dead[LETTERS + 8]; // nobody has it any more
static World back_from(const World *is, const World *before, const World *after) {
    World out = *is;
    for (int i = 0; i < before->n; i++) {
        const Plain *a = &after->v[i], *b = &before->v[i];
        Plain *p = &out.v[i];
        if (a->in == b->in && a->marks == b->marks && a->there == b->there) continue;
        if (dead[i]) { gone_++; continue; }
        if (a->there != b->there) p->there = b->there;
        // Somebody else has put it into another mailbox since: that was later, and there it stays, with what belongs to the place (1020)
        const bool on = p->in && a->in && a->in != b->in && !(a->in & ~b->in & p->in) && (a->in & ~b->in || !(a->in & p->in));
        const u32 junk = p->marks & (u32)JUNK;
        p->marks = (p->marks & ~(a->marks & ~b->marks)) | (b->marks & ~a->marks);
        if (on) p->marks = (p->marks & ~(u32)JUNK) | junk, moved_ += p->marks == is->v[i].marks; else p->in = (p->in & ~(a->in & ~b->in)) | (b->in & ~a->in);
        for (int k = 0; k < PLACES; k++) if (!is->box[p->account][k]) p->in &= ~B(k);
        if (p->there && !p->in) *p = is->v[i], nowhere_++;
    }
    return out;
}

// ── The program with the same letters in it ─────────────────────
static int arrivals;
static Email *letter(int account, int talk, int from, u32 in, u32 marks) {
    static const char *const who[] = {NULL, "ana@friends.example", "ads@shop.example", "beka@friends.example"};
    char jid[40], thread[40];
    snprintf(jid, sizeof jid, "s%u-%d", seed, ++arrivals), snprintf(thread, sizeof thread, "s%u-t%d", seed, talk);
    Email *e = model_email(account, jid, thread);
    e->subject = xstrdup(jid), e->preview = xstrdup("");
    vec_push(&e->from, ((Addr){NULL, xstrdup(from ? who[from] : account_get(account)->email)}));
    vec_push(&e->to, ((Addr){NULL, xstrdup("somebody@else.example")}));
    e->date = e->sent = clock_now() - 100000 + arrivals * 60 % 90000;
    for (int k = 0; k < PLACES; k++) if (in & B(k)) vec_push(&e->boxes, box_ids[account][k]);
    for (int i = 0; i < COUNT(FLAG); i++) if (marks & B(i)) e->flags |= FLAG[i];
    for (int k = 0; k < 2; k++) if (marks & (k ? LABEL_B : LABEL_A)) vec_push(&e->labels, label_ids[k]);
    e->body = BODY_READY;
    model_email_ready(e, false);
    w.v[w.n++] = (Plain){e->id, talk, account, from, in, marks, true};
    return e;
}
static void boxes_made(void) {
    static const Role roles[] = {ROLE_INBOX, ROLE_ARCHIVE, ROLE_SENT, ROLE_TRASH, ROLE_JUNK, ROLE_SNOOZED};
    for (int a = 1; a <= ACCOUNTS; a++)
        for (int k = 0; k < PLACES; k++) {
            if (k == LOOK ? a != 3 : a == 3 && k != INBOX && k != WORK && k != HOME) { w.box[a][k] = false; box_ids[a][k] = -1; continue; }
            char jid[40];
            snprintf(jid, sizeof jid, "%s-%d", PLACE[k], a);
            Mailbox *b = model_box(a, jid);
            set_str(&b->name, PLACE[k]);
            b->role = k < COUNT(roles) ? roles[k] : ROLE_NONE;
            if (k == LOOK) b->may_add = b->may_remove = b->may_seen = b->may_keywords = b->may_rename = b->may_delete = false;
            box_ids[a][k] = b->id, w.box[a][k] = true;
        }
    model_changed(CH_BOXES | CH_ACCOUNTS);
}
static void clean(void) { // nothing of the story before
    act_commit(), act_reset(), clear_selection();
    while (blocked_count()) act_block(blocked_at(0), false);
    act_reset();
    for (int i = 1; i < m.n_em; i++) if (m.em[i]) model_email_gone(m.em[i]->account, m.em[i]->jid);
    ui_toasts_clear(app.ui);
}
static void frame(void) { ui_begin(app.ui), ui_end(app.ui); } // nothing is drawn: only the memory of the frame before is let go
static const char *toast(void) { return app.ui->s->toasts.n ? app.ui->s->toasts.v[app.ui->s->toasts.n - 1].text : ""; }
static bool said(const char *s) { for (int i = 0; i < app.ui->s->toasts.n; i++) if (!app.ui->s->toasts.v[i].leaving && strstr(app.ui->s->toasts.v[i].text, s)) return true; return false; }

// ── Stories ─────────────────────────────────────────────────────
typedef struct { World before, after; const char *name; Deed_ what; } Step; // of one action: what Undo goes back to
static Step done_[64];
static int n_done, n_undone; // those that can be done again stand after those that are done
static void look_at(void) { // another list
    const int which = roll(8);
    view = (View_){.box = which < 3 ? -1 : which < 5 ? -6 : roll(PLACES)};
    view_account = 1 + roll(ACCOUNTS);
    if (view.box >= 0 && !w.box[view_account][view.box]) view.box = -1;
    if (which == 3) view.label = 1 + roll(2);
    if (which == 4) view.search = roll(2);
    if (app.search[0]) search_close();
    if (view.label) go_label(label_ids[view.label - 1]); else go_box(view.box >= 0 ? box_ids[view_account][view.box] : view.box);
    if (view.search) do_search("from:ana");
    TELL("  looks at %s%s%s of %d\n", view.box >= 0 ? PLACE[view.box] : view.box == -1 ? "all inboxes" : "all mail", view.label ? ", a label" : "", view.search ? ", from:ana" : "", view_account);
}
static int talk_of(int thread) { for (int i = 0; i < w.n; i++) if (m.em[w.v[i].id] && m.em[w.v[i].id]->thread == thread) return w.v[i].talk; return -1; }
static bool rows_right(void) {
    const World x = world_now();
    const List l = mail_list(&app.query);
    bool in[TALKS] = {0};
    for (int i = 0; i < l.n; i++) { const int t = talk_of(l.v[i]); if (t < 0) { WRONG("a row of nobody"); return false; } in[t] = true; }
    checks++;
    for (int t = 0; t < TALKS; t++) if (in[t] != row_shown(&x, t)) { WRONG("the list %s conversation %d", in[t] ? "shows" : "lacks", t); return false; }
    return l.n;
}
static bool choose(void) {
    clear_selection();
    memset(chosen_talk, 0, sizeof chosen_talk);
    if (!rows_right()) return false;
    const List l = mail_list(&app.query);
    const int want = roll(4);
    if (!want) app.cursor = l.v[roll(l.n)], app.thread = 0, chosen_talk[talk_of(app.cursor)] = true;
    for (int i = 0; i < want; i++) {
        const int row = l.v[roll(l.n)];
        bool twice = false;
        for (int k = 0; k < app.selected.n; k++) twice |= app.selected.v[k] == row;
        if (!twice) list_select_toggle(row), app.cursor = row, chosen_talk[talk_of(row)] = true;
    }
    return true;
}
static bool changed(const World *a, const World *b) {
    for (int i = 0; i < a->n; i++) if (a->v[i].in != b->v[i].in || a->v[i].marks != b->v[i].marks || a->v[i].there != b->v[i].there) return true;
    return false;
}
static void remember(const World *before, Deed_ d) {
    if (n_done == COUNT(done_)) memmove(done_, done_ + 1, sizeof *done_ * (COUNT(done_) - 1)), n_done--;
    done_[n_done++] = (Step){*before, world_now(), act_last(), d};
    n_undone = 0;
}
static void act(void) {
    Deed_ d = (Deed_)roll(D_COUNT);
    if (!choose()) return;
    const World x = world_now();
    World y = x;
    const char *before = act_last();
    if (d == D_ALL_READ) {
        // exactly what the list shows
        for (int i = 0; i < x.n; i++) if (shown(&x.v[i]) && row_shown(&x, x.v[i].talk)) y.v[i].marks |= READ;
        for (int i = 0; i < x.n; i++) if (!may(&x.v[i], &y.v[i])) y.v[i] = x.v[i];
        TELL("  marks all as read\n");
        cmd_run(CMD_MARK_ALL_READ);
    } else if (d == D_BLOCK) {
        if (blocked_count()) return;
        for (int i = 0; i < x.n; i++) if (x.v[i].there && x.v[i].from == 2 && x.v[i].in & B(INBOX) && !lent(x.v[i].account)) y.v[i].in = B(SPAM), y.v[i].marks |= JUNK;
        TELL("  blocks ads@shop.example\n");
        act_block("ads@shop.example", true);
    } else {
        meant_by(&x, d);
        int first = 0;
        bool rubbish = false, strange = false;
        for (int i = 0; i < x.n; i++) if (meant[i]) first = first ? first : x.v[i].account, rubbish |= (x.v[i].in & B(TRASH)) != 0, strange |= lent(x.v[i].account);
        if (!first) return;
        if (strange && (d == D_ARCHIVE || d == D_DELETE || d == D_SPAM || d == D_FOREVER || d == D_MUTE)) return; // where a mailbox of the owner's is wanting: tests/test_model.c, lent_mail
        if (d == D_DELETE && rubbish) d = D_FOREVER; // that one asks: here it is about what comes after the question
        TELL("  %s:", DEED[d]);
        for (int t = 0; t < TALKS; t++) if (chosen_talk[t]) TELL(" %d", t);
        TELL("\n");
        int v[LETTERS + 8], n = 0;
        for (int i = 0; i < x.n; i++) if (meant[i]) v[n++] = x.v[i].id;
        if (d == D_SPAM && view.box == SPAM) return;
        if (d == D_INBOX && (view.box == SPAM || view.box == SENT)) return;
        if (d == D_ARCHIVE && view.box == ARCHIVE) return;
        if (d == D_UNREAD) { // of each conversation one letter that lies here, and from somebody else if there is one
            cmd_run(CMD_UNREAD);
            for (int t = 0; t < TALKS; t++) {
                if (!chosen_talk[t]) continue;
                int one = -1, worth = -1, count = 0;
                for (int i = 0; i < x.n; i++) {
                    if (!meant[i] || x.v[i].talk != t) continue;
                    const int is = (lies_here(&x.v[i]) ? 4 : 0) + (x.v[i].in & B(SENT) ? 0 : 2) + (x.v[i].from ? 1 : 0);
                    if (is >= worth) one = i, worth = is;
                    count++;
                }
                if (count && one >= 0) y.v[one].marks &= ~(u32)READ;
                if (one >= 0 && !may(&x.v[one], &y.v[one])) y.v[one] = x.v[one];
            }
        } else if (d == D_MOVE) { // into a mailbox of the account of the first letter. What goes over from another one is tests/test_model.c, other_account
            to_place = WORK + roll(2);
            const int account = email_get(v[0])->account;
            if (!w.box[account][to_place]) return;
            for (int i = 0; i < x.n; i++) meant[i] &= x.v[i].account == account;
            deed(&x, &y, d);
            int k = 0;
            for (int i = 0; i < n; i++) if (email_get(v[i])->account == account) v[k++] = v[i];
            act_move_from(v, k, box_ids[account][to_place], mailbox_meant());
        } else if (d == D_LABEL) deed(&x, &y, d), act_label(v, n, label_ids[0], true);
        else if (d == D_FOREVER) deed(&x, &y, d), act_destroy(v, n, mailbox_meant());
        else {
            static const Cmd cmds[D_COUNT] = {[D_READ] = CMD_READ, [D_STAR] = CMD_STAR, [D_PIN] = CMD_PIN, [D_MUTE] = CMD_MUTE, [D_ARCHIVE] = CMD_ARCHIVE, [D_DELETE] = CMD_TRASH, [D_SPAM] = CMD_SPAM, [D_INBOX] = CMD_TO_INBOX};
            deed(&x, &y, d);
            const bool on = cmd_enabled(cmds[d]);
            if (!on) y = x;
            cmd_run(cmds[d]);
        }
    }
    same(&y, DEED[d]);
    if (act_last() != before) remember(&x, d);
    else { checks++; if (changed(&x, &y)) WRONG("no way back from it"); }
}
static bool differs(const World *a, const World *b, int i) { return a->v[i].in != b->v[i].in || a->v[i].marks != b->v[i].marks || a->v[i].there != b->v[i].there; }
static void undo_or_redo(bool back) {
    if (back ? !n_done : !n_undone) return;
    if (back && act_stuck(NULL)) { act_reset(), n_done = n_undone = 0; TELL("  Undo is not allowed\n"); return; }
    for (int i = 0; i < w.n; i++) dead[i] = !m.em[w.v[i].id];
    World want = world_now();
    int steps = 0, back_ = 0;
    nowhere_ = gone_ = moved_ = 0;
    ui_toasts_clear(app.ui);
    cmd_run(back ? CMD_UNDO : CMD_REDO);
    // The same thing done several times in a few seconds is taken back with one key
    do {
        const Step s = back ? done_[n_done - 1] : done_[n_done];
        const int lost = gone_ + nowhere_ + moved_;
        int of = 0;
        checks++;
        if (steps && s.what != done_[n_done].what) { WRONG("more was taken back than what was done last"); return; }
        want = back ? back_from(&want, &s.before, &s.after) : back_from(&want, &s.after, &s.before);
        for (int i = 0; i < s.before.n; i++) of += differs(&s.before, &s.after, i);
        const bool none = of && gone_ + nowhere_ + moved_ - lost == of && s.what != D_BLOCK; // it is dropped, and cannot be done again either
        steps++, back_ += !none;
        if (back) { if (none) memmove(done_ + n_done - 1, done_ + n_done, sizeof *done_ * (size_t)n_undone), n_done--; else n_done--, n_undone++; }
        else if (none) memmove(done_ + n_done, done_ + n_done + 1, sizeof *done_ * (size_t)--n_undone);
        else done_[n_done].name = act_last(), n_done++, n_undone--;
    } while (back && n_done && act_last() != done_[n_done - 1].name);
    TELL("  %s of %d (%d gone, %d would lie nowhere)\n", back ? "Undo" : "Redo", steps, gone_, nowhere_);
    same(&want, back ? "Undo" : "Redo");
    checks += 3;
    if (gone_ && !said("no longer there")) WRONG("%d letters are gone, and it says \"%s\"", gone_, toast());
    if (nowhere_ && !said("in no mailbox")) WRONG("%d letters stay, and it says \"%s\"", nowhere_, toast());
    if (moved_ && !said("moved meanwhile")) WRONG("%d letters stay where they were moved, and it says \"%s\"", moved_, toast());
    if ((said("Undone") || said("Redone")) != (back_ > 0)) WRONG("%d of %d actions came back, and it says \"%s\"", back_, steps, toast());
}
static void somebody_else(void) { // the sync tells what another computer did
    const int what = roll(10), i = roll(w.n);
    const Plain p = now_of(&w.v[i]);
    Email *e = p.there ? m.em[p.id] : NULL;
    if (what < 3 && e) {
        const int to = roll(PLACES);
        if (!w.box[p.account][to]) return;
        TELL("  elsewhere: %d is moved to %s\n", p.id - first_id, PLACE[to]);
        email_begin(e, false); e->boxes.n = 0; vec_push(&e->boxes, box_ids[p.account][to]); email_end(e, false);
    } else if (what < 5 && e) {
        const u32 f = FLAG[roll(3)];
        TELL("  elsewhere: a mark of %d\n", p.id - first_id);
        email_begin(e, false); e->flags ^= f; email_end(e, false);
    } else if (what < 6 && m.em[p.id]) { // also one that is deleted here, with the time for Undo still running
        TELL("  elsewhere: %d is deleted for good\n", p.id - first_id);
        model_email_gone(p.account, m.em[p.id]->jid);
    } else if (what < 8 && w.n < COUNT(w.v)) {
        const Plain *q = &w.v[i];
        TELL("  a new letter in talk %d\n", q->talk);
        for (int s = 0; s < n_done + n_undone; s++) { // it was in none of the worlds before
            World *x[] = {&done_[s].before, &done_[s].after};
            for (int k = 0; k < 2; k++) x[k]->v[w.n] = (Plain){0}; // n stays: nothing is known of it there
        }
        letter(q->account, q->talk, 3, B(INBOX), 0);
    } else if (what == 8) {
        const int a = 1 + roll(ACCOUNTS), k = WORK + roll(2);
        if (!w.box[a][k] || roll(3)) return;
        TELL("  elsewhere: the mailbox %s of %d is deleted, with what lay only there\n", PLACE[k], a);
        for (int n = 0; n < w.n; n++) { Email *x = m.em[w.v[n].id]; if (x && x->account == a && x->boxes.n == 1 && x->boxes.v[0] == box_ids[a][k]) model_email_gone(a, x->jid); }
        w.box[a][k] = false;
        char *jid = xstrdup(box_get(box_ids[a][k])->jid);
        model_box_gone(a, jid);
        model_changed(CH_BOXES);
        free(jid);
        if (view.box == k && view_account == a) look_at();
    } else if (what == 9) {
        TELL("  twelve seconds pass\n");
        bool held = false;
        for (int s = 0; s < n_done; s++) for (int k = 0; k < done_[s].before.n; k++) held |= done_[s].before.v[k].there && !done_[s].after.v[k].there;
        act_commit();
        if (!held) return;
        int k = 0; // what was deleted for good has no way back any more
        for (int s = 0; s < n_done; s++) {
            bool sent = false;
            for (int l = 0; l < done_[s].before.n; l++) sent |= done_[s].before.v[l].there && !done_[s].after.v[l].there;
            if (!sent) done_[k++] = done_[s];
        }
        memmove(done_ + k, done_ + n_done, sizeof *done_ * (size_t)n_undone);
        n_done = k;
    }
}
static void numbers(void) { // what stands in the sidebar
    int unread = 0;
    for (int i = 0; i < w.n; i++) { const Plain p = now_of(&w.v[i]); unread += p.there && p.in & B(INBOX) && !hidden(&p) && !(p.marks & READ); }
    checks++;
    if (smart_unread(SMART_ALL_INBOXES) != unread) WRONG("All inboxes says %d, and %d are unread", smart_unread(SMART_ALL_INBOXES), unread);
}
static void tell_one(u32 of) {
    clean();
    seed = of, dice = of, broken = 0, story.n = 0;
    w = (World){0}, n_done = n_undone = 0, arrivals = 0;
    boxes_made();
    first_id = m.n_em;
    int account[TALKS];
    for (int t = 0; t < TALKS; t++) account[t] = 1 + roll(ACCOUNTS);
    for (int i = 0; i < LETTERS; i++) {
        const int t = roll(TALKS), a = account[t], from = roll(4);
        u32 in = 0;
        while (!in) { const int k = !from && a != 3 && roll(3) ? SENT : roll(PLACES); if (w.box[a][k] && k != SNOOZED) in = B(k); }
        if (!roll(4)) { const int k = roll(2) ? WORK : HOME; if (w.box[a][k]) in |= B(k); }
        letter(a, t, from, in, (u32)roll(8) | (in & B(SPAM) ? JUNK : 0) | (roll(4) ? 0 : LABEL_A) | (roll(4) ? 0 : LABEL_B));
        TELL("  %s\n", say(&w.v[i]));
    }
    look_at();
    for (int i = 0; i < 14 && !broken; i++) {
        const int what = roll(20);
        if (what < 9) act(); else if (what < 13) undo_or_redo(true); else if (what < 15) undo_or_redo(false); else if (what < 18) somebody_else(); else look_at();
        if (!broken) numbers();
        frame();
    }
}

int main(int argc, char **argv) {
    char dir[] = "/tmp/fosta-deeds-XXXXXX", gone[80];
    if (!mkdtemp(dir)) return 2;
    static const char *const vars[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"}; // nothing of the person's is touched
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    unsetenv("WAYLAND_DISPLAY");
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop_init();
    settings_load();
    if (!plat_init(true)) return 2;
    font_init();
    app.demo = true, cfg.threads = true;
    mail_init(true);
    app.win = win_open("Test", 1280, 800, 380, 480, NULL, NULL);
    app.ui = ui_new(app.win);
    for (int i = 0; i < label_count();) label_delete(label_at(0)->id);
    model_account(3, "boss@office.example")->parent = 1;
    clean();
    for (int i = 1; i < m.n_box; i++) if (box_get(i)) box_drop(i); // the made-up ones: here each has its own
    label_ids[0] = label_create("Money", 0), label_ids[1] = label_create("Travel", 0);
    clean();
    const double from = now_s();
    if (argc == 2) aloud = true, tell_one((u32)atoi(argv[1]));
    else for (int i = 0, n = argc > 2 ? atoi(argv[2]) : 3000, one = argc > 3 ? atoi(argv[3]) : 1; i < n && failed < 5; i++) tell_one((u32)(one + i));
    const double took = now_s() - from;
    clean();
    mail_shutdown();
    snprintf(gone, sizeof gone, "rm -rf '%s'", dir);
    if (system(gone)) return 2;
    printf("deeds: %d checks, %d failed, %.1f s\n", checks, failed, took);
    return failed > 0;
}
