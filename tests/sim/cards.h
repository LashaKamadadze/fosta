// ── Contacts and events ─────────────────────────────────────────
// A part of person.c, which includes it. SIM_CARDS=1, SIM_EVENTS=1. Some lie in two accounts; the person makes, changes, moves and deletes them, undoes and redoes that, answers invitations and ends the
// program, under all the faults, and another computer writes into the same ones at the server, deletes them, takes them into the other account, or puts one of its own there under the same uid. Each has a
// name that nobody changes. The person writes the notes, the other computer the telephone number (the place) and a property that Fosta does not show: so it is known whose word went under. The rules:
// at no moment is one in neither account that the person has not deleted, nor does a word of the other computer go with what is deleted (things_gone); no order writes over one (things_written); at rest each is
// where he wants it, once, with his last words, and the program shows what the servers have; what he did is there after a start; no order waits for ever; and an organiser hears each answer once, the last one last
enum { THINGS_MAX = 6, ANSWERS = 30 };
typedef struct { bool is; int far, note, day; int one; bool off; } State; // where it is, which of his notes stands there, and by how many days it was put off; of a series: the notes of the second day, and the third is deleted
typedef struct {
    char name[20];
    int kind;                  // S_CARD or S_EVENT
    bool series, meeting;      // meeting: beka asks us to it
    State want, before, after; // for Undo, for Redo
    int q;                     // what the other computer has written there last
    int notes;                 // so many he has written
    bool theirs_gone, theirs_moved, q_free; // the other computer has deleted it, or has taken it into the other account; its last word has gone with what the person deleted
    bool deleted;              // the person has deleted it once
    bool loose, twin;          // loose: as with letters, a power cut or a full disk, or it was refused, and that was said: any of his versions may hold. twin: the other computer has put one of its own under this uid beside it
    i64 at, full_to, made_at;
    bool both;                 // he was told that it may lie in both accounts
    bool doubt;                // he was told that an answer may not have arrived
    int answers, arrived, last_arrived; int heard[ANSWERS]; // so many answers he gave; beka has got
} Piece;
struct Things {
    Piece v[THINGS_MAX];
    int n, steps, step, kind, told_n;
    double pace, nosy;         // nosy: so often the other computer writes something in the middle of a request of ours
    bool moves_too, deletes_too, twins_too;
    bool told;
    u32 acting;
    i64 alive;
    char done[80];
};
#define T (W->person->things)
static Server *server_at(int far) { return far ? W->far : W->server; }
static const char *name_in(const J *j, int kind) { const char *s = kind == S_CARD ? js_s(js_get(j, "name"), "full") : js_s(j, "title"); return s ? s : ""; }
static Piece *piece_named(const char *name) { for (int i = 0; T && i < T->n; i++) if (str_eq(T->v[i].name, name)) return &T->v[i]; return NULL; }
static int q_in(const J *j, int kind, bool hidden) { // what of the other computer's stands there
    if (hidden) return (int)js_n(j, "example.org:theirs", 0);
    const J *in = js_get(j, kind == S_CARD ? "phones" : "locations"); // the names of the entries do not last
    const char *s = in && in->kid ? js_s(in->kid, kind == S_CARD ? "number" : "name") : NULL;
    return s && strrchr(s, ' ') ? atoi(strrchr(s, ' ') + 1) : 0;
}
static const char *note_in(const J *j, int kind) { if (kind != S_CARD) return js_s(j, "description"); const J *all = js_get(j, "notes"); return all && all->kid ? js_s(all->kid, "note") : NULL; }
static int after_word(const char *s, const char *word) { const char *p = s ? strstr(s, word) : NULL; return p ? atoi(p + strlen(word)) : 0; }
enum { DAY0 = 1799488800 }; // 8 January 2027, 10:00, in the time zone of all of them, which is UTC
static i64 begins(const State *s) { return DAY0 + (i64)s->day * 86400; }
static const char *day_key(i64 at) { static char t[4][24]; static int k; char *s = t[k = (k + 1) % 4]; time_iso(s, at); s[19] = 0; return s; }
static Thing *live(int far, const Piece *x) { Server *s = server_at(far); for (int i = 0; i < s->things.n; i++) if (s->things.v[i].kind == x->kind && !s->things.v[i].gone && str_eq(name_in(thing_read(&s->things.v[i]), x->kind), x->name)) return &s->things.v[i]; return NULL; }

static void piece_json(const Piece *x, Buf *b, const char *in) { // as another computer would have made it
    if (x->kind == S_CARD) buf_fmt(b, "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"urn:uuid:5a1e-%s\",\"name\":{\"full\":\"%s\"},\"emails\":{\"e1\":{\"address\":\"nino%c@example.net\"}},\"phones\":{\"p1\":{\"number\":\"+995 555 0\"}},\"example.org:theirs\":0,"
                                      "\"prodId\":\"-//Other//EN\",\"notes\":{\"n1\":{\"note\":\"note %d.\"}},\"addressBookIds\":{\"%s\":true}}", x->name + 5, x->name, x->name[5], x->want.note, in);
    else {
        buf_fmt(b, "{\"@type\":\"Event\",\"uid\":\"5a1e-%s\",\"title\":\"%s\",\"start\":\"%s\",\"timeZone\":\"Etc/UTC\",\"duration\":\"PT1H\",\"locations\":{\"l1\":{\"@type\":\"Location\",\"name\":\"Room 0\"}},\"example.org:theirs\":0,\"description\":\"note %d.\",\"calendarIds\":{\"%s\":true}",
                x->name + 5, x->name, day_key(begins(&x->want)), x->want.note, in);
        const bool new_ = (x->want.far ? W->far : W->server)->style;
        if (x->series) buf_str(b, new_ ? ",\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5}" : ",\"recurrenceRules\":[{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5}]");
        const char *me = x->want.far ? "dato" : "ana";
        if (x->meeting && new_) buf_fmt(b, ",\"organizerCalendarAddress\":\"mailto:beka@example.org\",\"participants\":{\"g1\":{\"@type\":\"Participant\",\"name\":\"Beka Test\",\"calendarAddress\":\"mailto:beka@example.org\",\"roles\":{\"owner\":true,\"attendee\":true},\"participationStatus\":\"accepted\"},"
                                            "\"g2\":{\"@type\":\"Participant\",\"name\":\"Me\",\"calendarAddress\":\"mailto:%s@example.org\",\"roles\":{\"attendee\":true},\"participationStatus\":\"needs-action\",\"expectReply\":true}}", me);
        else if (x->meeting) buf_fmt(b, ",\"replyTo\":{\"imip\":\"mailto:beka@example.org\"},\"participants\":{\"g1\":{\"@type\":\"Participant\",\"name\":\"Beka Test\",\"sendTo\":{\"imip\":\"mailto:beka@example.org\"},\"roles\":{\"owner\":true,\"attendee\":true},\"participationStatus\":\"accepted\"},"
                                            "\"g2\":{\"@type\":\"Participant\",\"name\":\"Me\",\"sendTo\":{\"imip\":\"mailto:%s@example.org\"},\"roles\":{\"attendee\":true},\"participationStatus\":\"needs-action\",\"expectReply\":true}}", me);
        buf_ch(b, '}');
    }
}
void things_new(void) {
    Things *t = T = w_alloc(sizeof *t);
    P->letters = 0;
    server_far(false);
    W->far->style = dice(R_SERVER, 2);
    for (int f = 0; f < 2; f++) {
        Server *s = server_at(f);
        server_things(s);
        s->alters = dice(R_SERVER, 8);
        s->one_uid = !dice(R_SERVER, 3), s->no_uid = !dice(R_SERVER, 5);
        s->remembers = dice(R_SERVER, 3) ? 0 : (i64)(between(R_SERVER, 1, 60) * 1e9);
    }
    t->kind = W->all_events && (!W->all_cards || dice(R_PERSON, 2)) ? S_EVENT : S_CARD;
    t->steps = 1 + dice(R_PERSON, 12);
    static const double paces[] = {0, .05, .5, 3, 20};
    t->pace = paces[dice(R_PERSON, COUNT(paces))];
    t->nosy = dice(R_PERSON, 2) ? 0 : between(R_PERSON, .02, .3);
    t->moves_too = !dice(R_PERSON, 4), t->deletes_too = !dice(R_PERSON, 3), t->twins_too = !dice(R_PERSON, 5);
    const int first = 1 + dice(R_PERSON, 3);
    for (int i = 0; i < first; i++) {
        Piece *x = &t->v[t->n++];
        Buf b = {0};
        x->kind = t->kind;
        snprintf(x->name, sizeof x->name, x->kind == S_CARD ? "Nino %c" : "Meet %c", 'A' + i);
        x->want = (State){.is = true, .far = !dice(R_PERSON, 4), .note = x->notes = 1, .day = x->kind == S_EVENT ? i : 0};
        if (x->kind == S_EVENT) x->series = !dice(R_PERSON, 2), x->meeting = !dice(R_PERSON, 4);
        Server *s = server_at(x->want.far);
        piece_json(x, &b, x->kind == S_CARD ? "l1" : "c1");
        thing_new(s, x->kind, b.p);
        buf_free(&b);
    }
    for (int f = 0; f < 2; f++) for (int i = 0; i < 3; i++) { // some letters, by which a mailbox is known again
        Buf b = {0};
        buf_fmt(&b, "From: Beka Test <beka@example.org>\r\nTo: me@example.org\r\nSubject: News %d\r\nDate: Tue, 29 Dec 2026 0%d:15:00 +0000\r\nMessage-ID: <news%d%d@example.org>\r\nContent-Type: text/plain; charset=utf-8\r\n\r\nHello, this is letter %d.\r\n", i, i, f, i, i);
        server_letter(f, b.p, b.n, 0);
        buf_free(&b);
    }
}

// ── The other computer ──────────────────────────────────────────
void things_other(bool now) {
    if (!T || (now && (W->quiet_faults || T->nosy <= 0 || W->armed_at < 0 || !chance(R_SERVER, T->nosy)))) return;
    if (W->quiet_faults) return;
    if (!now) js_reset(); // else the request is still being read
    Piece *x = &T->v[dice(R_SERVER, T->n)];
    const int far = live(0, x) ? 0 : 1, what = dice(R_SERVER, 10);
    Thing *t = live(far, x);
    Server *s = server_at(far);
    if (!t) return;
    char p[300];
    if (what < 7 || (x->meeting && what < 9)) {
        x->q++;
        snprintf(p, sizeof p, x->kind == S_CARD ? js_get(js_get(thing_read(t), "phones"), "p1") ? "{\"phones/p1/number\":\"+995 555 %d\",\"example.org:theirs\":%d}" : "{\"phones\":{\"p1\":{\"number\":\"+995 555 %d\"}},\"example.org:theirs\":%d}" : js_get(js_get(thing_read(t), "locations"), "l1") ? "{\"locations/l1/name\":\"Room %d\",\"example.org:theirs\":%d}" : "{\"locations\":{\"l1\":{\"@type\":\"Location\",\"name\":\"Room %d\"}},\"example.org:theirs\":%d}", x->q, x->q);
        say("other: writes %d into \"%s\" %s", x->q, x->name, far ? "far" : "ana");
        thing_patch(s, t, p);
    } else if (what < 8 && T->deletes_too && !x->meeting) {
        say("other: deletes \"%s\" %s", x->name, far ? "far" : "ana");
        x->theirs_gone = x->q_free = true;
        thing_end(s, t);
    } else if (what < 9 && T->moves_too && !live(!far, x) && server_at(!far)->style == s->style) {
        say("other: takes \"%s\" from %s into the other account", x->name, far ? "far" : "ana");
        x->theirs_moved = true;
        char *json = w_dup(t->json);
        thing_end(s, t);
        thing_new(server_at(!far), x->kind, json);
        w_free(json);
    } else if (T->twins_too && !x->twin && !x->theirs_moved && !live(!far, x) && server_at(!far)->style == s->style) {
        const char *uid = js_s(thing_read(t), "uid");
        Buf b = {0};
        say("other: puts one of its own into %s, under the uid of \"%s\"", far ? "ana" : "far", x->name);
        x->twin = true;
        if (x->kind == S_CARD) buf_fmt(&b, "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"%s\",\"name\":{\"full\":\"Theirs %c\"},\"addressBookIds\":{\"l1\":true}}", uid, x->name[5]);
        else buf_fmt(&b, "{\"@type\":\"Event\",\"uid\":\"%s\",\"title\":\"Theirs %c\",\"start\":\"2027-01-20T12:00:00\",\"timeZone\":\"Etc/UTC\",\"duration\":\"PT1H\",\"calendarIds\":{\"c1\":true}}", uid, x->name[5]);
        thing_new(server_at(!far), x->kind, b.p);
        buf_free(&b);
    }
}
void things_gone(const Server *s, const Thing *t) { // the program has had it deleted
    if (!T || (t->kind != S_CARD && t->kind != S_EVENT)) return;
    const J *j = thing_read(t);
    Piece *x = piece_named(name_in(j, t->kind));
    say("server: the program deletes \"%s\" %s", name_in(j, t->kind), s == W->far ? "far" : "ana");
    if (!x) { wrong("what somebody else has put there is deleted by the program: \"%s\"", name_in(j, t->kind)); return; }
    const Thing *other = live(0, x) ? live(0, x) : live(1, x);
    const int q = MAX(q_in(j, t->kind, false), q_in(j, t->kind, true));
    if (other) { const int there = q_in(thing_read(other), t->kind, false), hid = q_in(thing_read(other), t->kind, true); if (there < q || hid < q) { if (x->deleted) x->q_free = true; else say("what another computer has written into \"%s\" is deleted with the old one: it wrote %d, and the one that stays has %d. Its order still has to be done", x->name, q, MIN(there, hid)); } } // the answer to that very request has it: lost is what is nowhere at rest
    else if (x->made_at) say("it is in neither account now, and its order still has to be done"); // he has made it here: as long as that waits it has all of it. Lost is what is nowhere at rest
    else if (!x->deleted && !x->theirs_gone) wrong("\"%s\" is in neither account any more, and nobody has deleted it", x->name);
    else x->q_free = true;
}
void things_written(const Server *s, const Thing *t, const J *old) {
    (void)s;
    if (!T || !old || (t->kind != S_CARD && t->kind != S_EVENT)) return;
    const J *j = thing_read(t);
    if (!str_eq(name_in(j, t->kind), name_in(old, t->kind))) { wrong("\"%s\" is written over, and is \"%s\" now", name_in(old, t->kind), name_in(j, t->kind)); return; }
    // Of one that moves what has come into the old one since goes after it: that is newer than what was there, and no more than was ever written
    const Piece *of = piece_named(name_in(j, t->kind));
    for (int h = 0; h < 2; h++) if (q_in(j, t->kind, h) != q_in(old, t->kind, h) && !(of && q_in(j, t->kind, h) > q_in(old, t->kind, h) && q_in(j, t->kind, h) <= of->q)) wrong("an order of the program has changed what another computer wrote into \"%s\": %d was there, now %d", name_in(j, t->kind), q_in(old, t->kind, h), q_in(j, t->kind, h));
}

// ── What is there, and what is shown ────────────────────────────
typedef struct { State s; int q, n, hidden; } Found; // the first one, and how many; hidden: q as it stands where nobody here sees it
static State state_in(const J *j, const Piece *x, int far) {
    State s = {.is = true, .far = far, .note = after_word(note_in(j, x->kind), "note ")};
    if (x->kind != S_EVENT) return s;
    const char *start = js_s(j, "start");
    char z[32];
    snprintf(z, sizeof z, "%.19sZ", start ? start : "");
    const i64 at = time_parse_iso(z);
    s.day = (int)((at - DAY0) / 86400);
    const J *days = js_get(j, "recurrenceOverrides");
    s.one = after_word(js_s(js_get(days, day_key(at + 7 * 86400)), "description"), "one ");
    s.off = js_true(js_get(days, day_key(at + 14 * 86400)), "excluded");
    return s;
}
static Found on_servers(const Piece *x) {
    Found f = {0};
    for (int a = 0; a < 2; a++) for (int i = 0; i < server_at(a)->things.n; i++) {
        const Thing *t = &server_at(a)->things.v[i];
        const J *j = t->kind == x->kind && !t->gone ? thing_read(t) : NULL;
        if (!j || !str_eq(name_in(j, x->kind), x->name)) continue;
        if (!f.n++) f.s = state_in(j, x, a), f.q = q_in(j, x->kind, false), f.hidden = q_in(j, x->kind, true);
    }
    return f;
}
static int event_last; // ids go up
static CalEvent *event_shown(const Piece *x, int nth) { // the nth of its name that is no single day
    for (int i = 1, none = 0; none < 300; i++) {
        CalEvent *e = event_get(i);
        none = e || i < event_last ? 0 : none + 1;
        if (e) event_last = MAX(event_last, i);
        if (e && !e->recurrence && str_eq(e->title, x->name) && !nth--) return e;
    }
    return NULL;
}
static Contact *card_shown_(const Piece *x, int nth) { for (int i = 0; i < contact_count(); i++) if (str_eq(contact_at(i)->name, x->name) && !nth--) return contact_at(i); return NULL; }
static Found on_screen(const Piece *x) {
    Found f = {0};
    if (x->kind == S_CARD) {
        const Contact *c = card_shown_(x, 0);
        while (c && card_shown_(x, f.n)) f.n++;
        if (c) f.s = (State){.is = true, .far = !acc_at(0) || c->account != acc_at(0)->id, .note = after_word(c->notes, "note ")}, f.q = c->phones.n && c->phones.v[0].value && strrchr(c->phones.v[0].value, ' ') ? atoi(strrchr(c->phones.v[0].value, ' ') + 1) : 0;
        return f;
    }
    const CalEvent *e = event_shown(x, 0);
    while (e && event_shown(x, f.n)) f.n++;
    if (!e) return f;
    const Calendar *in = cal_get(e->calendar);
    f.s = (State){.is = true, .far = !in || !acc_at(0) || in->account != acc_at(0)->id, .note = after_word(e->notes, "note "), .day = (int)((e->start - DAY0) / 86400)};
    f.q = after_word(e->place, "Room ");
    for (int i = 0; i < e->exdates.n; i++) f.s.off |= e->exdates.v[i] == e->start + 14 * 86400;
    for (int i = 1; x->series && i <= event_last; i++) { const CalEvent *d = event_get(i); if (d && d->recurrence == e->start + 7 * 86400 && d->calendar == e->calendar && str_eq(d->title, x->name)) f.s.one = after_word(d->notes, "one "); }
    return f;
}
static bool state_eq(const State *a, const State *b) { return a->is == b->is && (!a->is || (a->far == b->far && a->note == b->note && a->day == b->day && a->one == b->one && a->off == b->off)); }
static const char *state_text(const Found *f) { static char t[4][100]; static int k; char *s = t[k = (k + 1) % 4]; if (!f->n) return "nowhere"; snprintf(s, 100, "%dx %s note %d day %d one %d%s q %d", f->n, f->s.far ? "far" : "ana", f->s.note, f->s.day, f->s.one, f->s.off ? " off" : "", f->q); return s; }
static const char *want_is(const Piece *x) { const Found f = {.s = x->want, .q = x->q, .n = x->want.is}; return state_text(&f); }

// ── What he does ────────────────────────────────────────────────
static const char *things_untrue(const char *text) { // as untrue(), for what is said of contacts and events. "": nothing is known of it here
    bool elsewhere = false, twin = false, wrote = false;
    for (int i = 0; i < T->n; i++) elsewhere |= T->v[i].theirs_gone || T->v[i].theirs_moved || T->v[i].deleted, twin |= T->v[i].twin || T->v[i].theirs_moved, wrote |= T->v[i].q > 0;
    if (strstr(text, "This is no longer on the server")) return elsewhere ? NULL : "it is there, and nobody has deleted it";
    if (strstr(text, "with UID already exists")) return twin ? NULL : "there is no other one of that kind: it refused the program its own second one";
    if (strstr(text, "before Fosta closed did not reach the server")) return W->life > 1 ? NULL : "Fosta has not closed yet";
    if (strstr(text, "Something you changed did not reach the server")) return elsewhere ? NULL : "nothing was deleted elsewhere";
    if (strstr(text, "before it was moved, so it stays as well")) return wrote ? NULL : "nobody has written into it";
    if (strstr(text, "cannot say whether a copy of it was left here")) return NULL;
    if (strstr(text, "is still the same mailbox")) return "it is, and has all the letters that it had";
    if (strstr(text, "may not have arrived") || strstr(text, "Your earlier answer may have gone out already")) { // of an answer: the program has not had the whole answer to one that was to go
        for (int i = 0; i < T->n; i++) if (strstr(text, T->v[i].name)) { T->v[i].doubt = true; return T->v[i].answers ? NULL : "no answer was given"; }
        return "";
    }
    if (strstr(text, "is changing this event at the same time")) return wrote ? NULL : "nobody is";
    return "";
}
static void things_told(const char *what) {
    say("person: an account says: %s", what);
    if (strstr(what, "so it stays as well") || strstr(what, "a copy of it was left here")) for (int i = 0; i < T->n; i++) if (strstr(what, T->v[i].name)) T->v[i].both = true;
} // every sentence of an account
void __real_model_op_failed(const Op *o, const char *why);
void __wrap_model_op_failed(const Op *o, const char *why) { // an order is over, and did not do what he wanted: that is said of the one that it was about, and excuses no other
    if (!T) { __real_model_op_failed(o, why); return; }
    Piece *x = NULL;
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", o->temp);
    const char *jid = o->n ? o->jids[0] : ref;
    const size_t n = strcspn(jid, "/");
    for (int i = 0; i < contact_count() && !x; i++) if (contact_at(i)->account == o->account && str_eq(contact_at(i)->jid, jid)) x = piece_named(contact_at(i)->name);
    for (int i = 1; i <= event_last && !x; i++) { const CalEvent *e = event_get(i); const Calendar *in = e ? cal_get(e->calendar) : NULL; if (in && in->account == o->account && e->jid && !strncmp(e->jid, jid, n) && (!e->jid[n] || e->jid[n] == '/')) x = piece_named(e->title); }
    say("person: an order is refused, and it is said: %s, about \"%s\"", why, x ? x->name : "?");
    T->told = true;
    if (strstr(why, "so it stays as well")) for (int i = 0; i < T->n; i++) if (strstr(why, T->v[i].name)) T->v[i].both = true;
    if (x) x->loose = true; else T->told_n++;
    __real_model_op_failed(o, why);
}
static bool things_up(bool line);
static void goes_on_things(double seconds) {
    for (double end = now_s() + seconds; now_s() < end && !app_run.quitting;) { lives(MIN(.1, MAX(end - now_s(), .001))); T->alive = W->now; }
}
static bool things_up(bool line) {
    for (int f = 0; f < 2; f++) {
        const Account *a = acc_at(f);
        if (!a || !a->loaded || (line && (a->state != ACC_OK || a->sync < 1)) || !a->can_contacts || !a->can_calendar) return false;
        bool dates = false, book = false;
        for (int i = 0; i < cal_count(); i++) dates |= cal_at(i)->account == a->id;
        for (int i = 0; i < book_count(); i++) book |= book_at(i)->account == a->id;
        if (!dates || !book) return false;
    }
    return true;
}
static bool uncertain(const Piece *x) { return x->loose || x->theirs_gone || x->theirs_moved; }
static void names_said(const Piece *x) { // for the log
    for (int k = 0; W->loud && (x->kind == S_CARD ? card_shown_(x, k) != NULL : event_shown(x, k) != NULL); k++) { const CalEvent *e = x->kind == S_CARD ? NULL : event_shown(x, k); say("\"%s\" is called %s here, in %s", x->name, e ? e->jid : card_shown_(x, k)->jid, (e ? cal_get(e->calendar) ? cal_get(e->calendar)->account : 0 : card_shown_(x, k)->account) == acc_at(0)->id ? "ana" : "far"); }
}
static const char *done_late(void) { return W->met[F_REQ_LATE] + W->met[F_REQ_SILENT] + W->met[F_REQ_HALF] + W->met[F_REQ_GONE] && !(W->server->style && W->far->style) ? " (one of the servers does not look at ifInState, and something was done late)" : ""; }
static bool as_wanted(const Piece *x, const Found *f) { return f->n == x->want.is && (!f->n || state_eq(&f->s, &x->want)); }
static void things_check(const char *when) {
    for (int i = 0; i < T->n && !app_run.quitting; i++) {
        Piece *x = &T->v[i];
        Found f = on_screen(x);
        if (uncertain(x) || as_wanted(x, &f)) continue;
        if (T->told_n) { T->told_n--, x->loose = true; continue; }
        const Found at_first = f;
        names_said(x);
        const i64 since = W->now;
        int line = 0; // how long does it stand so? While there is no line it may be longer
        for (int k = 0; k < 600 && line < 60 && !app_run.quitting; k++) { goes_on_things(1); f = on_screen(x); if (uncertain(x) || as_wanted(x, &f)) break; line = things_up(true) ? line + 1 : 0; }
        if (uncertain(x) || app_run.quitting) continue;
        wrong("%s \"%s\" is shown as %s%s, and is to be %s%s, after: %s", when, x->name, state_text(&at_first), as_wanted(x, &f) ? W->now - since < 20 * SECOND ? " for a moment" : " for more than 20 seconds" : " for good", want_is(x), at_first.n > 1 ? done_late() : "", T->done);
        return;
    }
}
static int calendar_of(int far) { for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == acc_at(far)->id) return cal_at(i)->id; return 0; }
static void text_is(char **s, const char *word, int n) { char t[40]; snprintf(t, sizeof t, "%s%d.", word, n); free(*s); *s = xstrdup(t); }
static bool things_act(void) { // false: nothing could be done
    static const char *named; static bool can_redo; static bool mine[THINGS_MAX]; // of the last thing, for Undo; not over a restart
    Things *t = T;
    const int i = dice(R_PERSON, t->n), what = dice(R_PERSON, 26);
    Piece *x = &t->v[i];
    const char *last = act_last();
    State want = x->want;
    const Contact *c = x->kind == S_CARD ? card_shown_(x, 0) : NULL;
    const CalEvent *e = x->kind == S_EVENT ? event_shown(x, 0) : NULL;
    bool made = false;
    if (what >= 11 && what < 19 && last && (what < 17 ? last == named : can_redo) && !t->told) {
        const bool back = what < 17;
        snprintf(t->done, sizeof t->done, "%s %.50s", back ? "undo" : "redo", last);
        if (!back) snprintf(t->done, sizeof t->done, "redo");
        say("person: %s", t->done);
        for (int k = 0; k < t->n; k++) if (mine[k]) t->acting |= 1u << k, t->v[k].deleted |= !(back ? t->v[k].before : t->v[k].after).is;
        if (back) act_undo(NULL, 0); else act_redo(NULL, 0);
        for (int k = 0; k < t->n; k++) if (mine[k]) { Piece *y = &t->v[k]; if (back) y->after = y->want, y->want = y->before; else y->before = y->want, y->want = y->after; y->at = W->now, y->full_to = disk_full() ? W->disk.full_until : 0; }
        named = back ? NULL : act_last(), can_redo = back;
        t->acting = 0;
        return true;
    }
    if (what >= 19 && what < 22) { // a new one
        if (t->n == THINGS_MAX) return false;
        x = &t->v[t->n];
        *x = (Piece){.kind = t->kind, .made_at = W->now};
        snprintf(x->name, sizeof x->name, x->kind == S_CARD ? "Nino %c" : "Meet %c", 'A' + t->n);
        want = (State){.is = true, .far = dice(R_PERSON, 2), .note = ++x->notes, .day = t->kind == S_EVENT ? t->n : 0};
        x->series = x->kind == S_EVENT && !dice(R_PERSON, 2);
        t->n++, made = true;
    } else if (!x->want.is || uncertain(x) || (x->kind == S_CARD ? !c : !e)) return false;
    const int k = (int)(x - t->v);
    if (x->meeting) { // he answers, and nothing else
        if (x->answers + 1 >= ANSWERS) return false;
        char word[40];
        snprintf(word, sizeof word, "answer %d.", ++x->answers);
        snprintf(t->done, sizeof t->done, "%s \"%s\"", word, x->name);
        say("person: %s", t->done);
        t->acting = 1u << k;
        if (!event_answer(e->id, 1 + dice(R_PERSON, 3), word)) say("person: nobody is told"), x->answers--;
        x->at = W->now, x->full_to = disk_full() ? W->disk.full_until : 0, t->acting = 0;
        return true;
    }
    i64 day = 0;
    enum { NOTE, MOVE, DELETE, PUT_OFF, ONE, OFF } how = made || what < 4 ? NOTE : what < 8 ? MOVE : what < 11 ? DELETE : x->kind == S_CARD ? NOTE : what < 23 || !x->series ? PUT_OFF : what == 23 ? OFF : ONE;
    if ((how == OFF && want.off) || ((how == PUT_OFF || how == MOVE) && x->series && false)) how = NOTE;
    if (how == NOTE && !made) want.note = ++x->notes;
    if (how == MOVE) want.far = !want.far;
    if (how == DELETE) want = (State){0};
    if (how == PUT_OFF) want.day += 1 + dice(R_PERSON, 3);
    if (how == ONE) want.one = ++x->notes, day = e->start + 7 * 86400;
    if (how == OFF) want.off = true, day = e->start + 14 * 86400;
    static const char *const HOW[] = {"note", "move", "delete", "put off", "change one day of", "delete one day of"};
    snprintf(t->done, sizeof t->done, "%s \"%s\"", made ? "make" : HOW[how], x->name);
    say("person: %s, note %d", t->done, want.note);
    t->acting = 1u << k;
    if (how == DELETE) x->deleted = true;
    act_group_begin();
    if (x->kind == S_CARD) {
        Contact n = {0};
        if (how == DELETE) contact_delete(c->id);
        else if (made) {
            n = (Contact){.account = acc_at(want.far)->id, .name = xstrdup(x->name)};
            text_is(&n.notes, "note ", want.note);
            contact_save(&n);
            free(n.name), free(n.notes);
        } else {
            n = *c; // what he leaves as it is stays the model's own
            n.account = acc_at(want.far)->id, n.notes = NULL;
            text_is(&n.notes, "note ", want.note);
            contact_save(&n);
            free(n.notes);
        }
    } else {
        if (how == DELETE) event_delete(e->id, 0, 0);
        else if (how == OFF) event_delete(e->id, 1, day);
        else {
            CalEvent *n = made ? xcalloc(1, sizeof *n) : NULL;
            const CalEvent *of = e;
            for (int id = 1; how == ONE && id <= event_last; id++) { const CalEvent *d = event_get(id); if (d && d->recurrence == day && d->calendar == e->calendar && str_eq(d->title, x->name)) of = d; }
            if (made) { n->title = xstrdup(x->name); n->busy = true; n->zone = xstrdup("Etc/UTC"); if (x->series) n->rrule = xstrdup("FREQ=WEEKLY;COUNT=5"); } else n = event_copy(of);
            if (how == ONE) { n->start = day, n->end = day + 3600; text_is(&n->notes, "one ", want.one); }
            else { n->calendar = calendar_of(want.far), n->start = begins(&want), n->end = n->start + 3600; text_is(&n->notes, "note ", want.note); }
            event_save(n, how == ONE ? 1 : 0, how == ONE ? day : how == PUT_OFF && x->series ? e->start : 0); // all of a series go along, with what is deleted or different among them
            event_free(n);
        }
    }
    act_group_end(t->done);
    for (int y = 0; y < t->n; y++) mine[y] = y == k;
    x->before = x->want, x->want = want;
    x->at = W->now, x->full_to = disk_full() ? W->disk.full_until : 0;
    named = act_last(), can_redo = false, t->acting = 0;
    return true;
}
void things_delivered(const Parted *g) { // an answer that beka gets
    Buf words = {0};
    mail_words(&g->raw, &words);
    buf_ch(&words, 0);
    for (int i = 0; i < T->n; i++) {
        Piece *x = &T->v[i];
        const int no = strstr(words.p, x->name) ? after_word(words.p, "answer ") : 0;
        if (!no) continue;
        say("beka: gets answer %d to \"%s\"", no, x->name);
        if (x->heard[MIN(no, ANSWERS - 1)]++) wrong("the organiser of \"%s\" hears the same answer twice", x->name);
        x->arrived++, x->last_arrived = no;
    }
    buf_free(&words);
}
static void things_judge(void) {
    js_reset();
    for (int f = 0; f < 2; f++) for (int i = 0; i < server_at(f)->things.n; i++) { // what others have put there is shown, and nothing that nobody knows is there
        const Thing *t = &server_at(f)->things.v[i];
        if (t->gone || (t->kind != S_CARD && t->kind != S_EVENT)) continue;
        const char *name = name_in(thing_read(t), t->kind);
        if (!piece_named(name) && !str_starts(name, "Theirs ")) { wrong("something lies on the server that nobody has made: %s", t->json); return; }
        if (str_starts(name, "Theirs ")) {
            bool is = false;
            for (int k = 0; t->kind == S_CARD && k < contact_count(); k++) is |= str_eq(contact_at(k)->name, name);
            for (int k = 1; t->kind == S_EVENT && k < event_last + 300; k++) is |= event_get(k) && str_eq(event_get(k)->title, name);
            if (!is) wrong("what another computer has put there is not shown: \"%s\"", name);
        }
    }
    for (int i = 0; i < T->n; i++) {
        Piece *x = &T->v[i];
        const Found has = on_servers(x), is = on_screen(x);
        names_said(x);
        say("at rest: \"%s\" wanted %s, on the servers %s, shown %s%s%s%s", x->name, want_is(x), state_text(&has), state_text(&is), x->loose ? ", loose" : "", x->theirs_gone ? ", they deleted it" : "", x->theirs_moved ? ", they moved it" : "");
        const char *late = done_late();
        if (has.n > 1 && x->both) {} // told, and both are shown
        else if (has.n > 1) wrong("\"%s\" lies there %d times, and nobody was told%s%s", x->name, has.n, x->theirs_moved ? " (the other computer has moved it as well)" : "", late);
        else if (has.n != is.n || (has.n && (!state_eq(&has.s, &is.s) || has.q != is.q))) wrong("\"%s\" is shown as %s, and the servers have %s", x->name, state_text(&is), state_text(&has));
        else if (!has.n && !x->deleted && !x->theirs_gone && !(x->loose && x->made_at)) wrong("\"%s\" is nowhere, and nobody has deleted it", x->name);
        else if (has.n && !x->q_free && has.q != x->q) wrong("\"%s\" has lost what another computer has written: %d, and has %d", x->name, x->q, has.q);
        else if (has.n && !x->q_free && has.hidden != x->q) wrong("\"%s\" has lost what another computer has written where it is not shown here: %d, and has %d", x->name, x->q, has.hidden);
        else if (!uncertain(x) && (has.n != x->want.is || (has.n && !state_eq(&has.s, &x->want)))) { if (T->told_n) T->told_n--; else wrong("\"%s\" is %s at rest, and was to be %s%s", x->name, state_text(&has), want_is(x), late); }
        bool stands = false; // it lies in the outbox, and there it says that it failed, or that nobody knows
        for (int k = 0; x->meeting && k < outbox_count(); k++) stands |= outbox_at(k).state == 2 && strstr(outbox_at(k).subject, x->name);
        if (x->meeting && !x->loose && !x->doubt && !stands && x->answers && x->last_arrived != x->answers) wrong("the organiser of \"%s\" has heard answer %d last, and %d was given last", x->name, x->last_arrived, x->answers);
    }
}
void things_play(void) {
    Things *t = T;
    const bool first = !P->starts++;
    for (int i = 0; i < t->n; i++) { // as in moves_play
        Piece *x = &t->v[i];
        x->loose |= (t->acting >> i & 1) || (x->full_to && t->alive < x->full_to + 10 * SECOND);
        for (int k = 0; k < MIN(W->n_cuts, COUNT(W->cuts)); k++) x->loose |= x->at && W->cuts[k] >= x->at && W->cuts[k] - x->at < 60 * SECOND;
        for (int k = 0; W->met[F_SLOW] && k < MIN(W->n_cuts, COUNT(W->cuts)); k++) {
            int l = W->life - 1;
            bool soon = x->at && W->cuts[k] - W->lit[k] < 5 * SECOND;
            while (l > 0 && W->starts[l] > x->at) { if (W->ends[l] < W->cuts[k]) soon &= W->ends[l] - W->starts[l] < 5 * SECOND; l--; }
            x->loose |= soon && l > 0 && W->ends[l] <= W->lit[k] && W->ends[l] - x->at < 30 * SECOND;
        }
        x->full_to = 0;
    }
    t->acting = 0;
    if (first) engine_add_account("dato@example.org", "Dato Test", "http://localhost:8080/jmap/session", "dato", "dato-secret", false);
    for (double end = now_s() + 1500; now_s() < end && !things_up(first) && !app_run.quitting;) goes_on_things(.5);
    if (app_run.quitting) return;
    if (!things_up(first)) { wrong("the accounts do not come up"); return; }
    goes_on_things(first ? 5 : 1);
    if (first) { things_check("at first"); goes_on_things(40); arm(); } else things_check("after the start");
    while (t->step < t->steps && !app_run.quitting) {
        t->step++;
        if (!things_act()) continue;
        js_reset();
        if (!dice(R_PERSON, 3)) due_add(W->now + (i64)(between(R_PERSON, 0, dice(R_PERSON, 2) ? .5 : 20) * 1e9), EV_OTHER, 0, 0, NULL);
        things_check("at once");
        goes_on_things(t->pace * between(R_PERSON, .2, 2));
        if (!dice(R_PERSON, 12) && !app_run.quitting) { ends_program(); return; }
    }
    P->calm_at = P->calm_at ? P->calm_at : W->now + (i64)(between(R_PERSON, 5, 90) * 1e9);
    while (W->now < P->calm_at && !app_run.quitting) goes_on_things(.5);
    if (app_run.quitting) return;
    W->quiet_faults = true;
    for (int i = 0; i < PLANS; i++) W->plan[i].done = true;
    say("person: no more trouble from here on");
    W->down_until = MIN(W->down_until, W->now), W->disk.full_until = MIN(W->disk.full_until, W->now), W->disk.slow_until = MIN(W->disk.slow_until, W->now);
    int still = 0;
    for (double end = now_s() + 4000; now_s() < end && still < 6 && !app_run.quitting;) goes_on_things(1), still = things_up(true) && !engine_pending() ? still + 1 : 0;
    if (app_run.quitting) return;
    if (still < 6) { for (int i = 0; i < account_count(); i++) say("account %s: state %d, %s", account_at(i)->email, account_at(i)->state, account_at(i)->error ? account_at(i)->error : ""); wrong("%d orders still wait after more than an hour", engine_pending()); return; }
    goes_on_things(700);
    if (!app_run.quitting) things_judge(), life_ends(END_DONE);
}
