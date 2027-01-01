// The states of the composer as pictures: test_compose shots DIR [part of a name]
static void look(int w, int h, float scale, bool d) {
    dark = d;
    ui_set_theme(d);
    win = app.win;
    headless_set_size(app.win, w, h, scale);
    settle(.1);
}
static Composer *example(bool with_files) {
    Draft d = {.account = account_at(0)->id, .subject = xstrdup("Saturday at the harbour")};
    addr_add(&d.to, first_name, first_email);
    addr_add(&d.to, "Ana Kapanadze", "ana@kapanadze.example");
    d.html = xstrdup("<div>Dear Nino,</div><div><br></div><div>the boat leaves at ten, so let us meet at <b>half past nine</b> by the lighthouse. "
                     "I have written down what we still need:</div><ul><li>Bread and cheese from the market</li><li>The <i>big</i> blanket</li><li>Something warm for the evening</li></ul>"
                     "<div>Giorgi brings his guitar. The weather should be fine, but the wind can be strong out there.</div>"
                     "<div class=\"fosta-signature\"><div>Levan</div></div>"
                     "<div class=\"fosta-quote\"><div>On Thursday 24 December, Nino Beridze wrote:</div><blockquote type=\"cite\"><div>Shall we go out on Saturday? I can ask for the boat.</div></blockquote></div>");
    win = app.win;
    Composer *c = compose_open(&d);
    c->focus_next = 3;
    settle(.3);
    if (with_files) {
        file_add_path(c, file_a, false);
        file_add_path(c, file_png, false);
        settle(.5);
    }
    return c;
}
static void my_key(void) { char e[CRYPT_ERR]; const Identity *me = &account_at(0)->identities.v[0]; KeyInfo k; if (!pgp_find(me->email, &k)) pgp_generate(me->name, me->email, "", e); }
static bool shown_whole(Editor *e, const char *html, int n) { editor_set_html(e, html, n); return true; }
static void unread_letter(bool asks) { // of another program, and its box hangs (857)
    Draft d = {.account = account_at(0)->id, .subject = xstrdup("Saturday at the harbour"), .draft_email = 1, .html = xstrdup("<div>Dear Nino, the boat leaves at <b>ten</b>.</div>")};
    addr_add(&d.to, first_name, first_email);
    doc_box_test(&(BoxCalls){.job = no_box}); letter_lost = 0, no_threads = true;
    Composer *c = compose_open(&d);
    no_threads = false, settle(.2);
    if (asks) { send_try(c, 0); SOON(c->seal_ask); } else c->sealing = true, settle(.2);
}
static void spans(void) {
    Draft d = {.account = account_at(0)->id, .subject = xstrdup("Re: The boat"), .html = xstrdup("<div>Here is the list.</div><div class=\"fosta-quote\"><div>Nino wrote:</div><blockquote type=\"cite\"><table border=\"1\">"
        "<tr><td colspan=\"1000\"><b>What we take along on Saturday</b></td></tr><tr><td>Bread and cheese</td><td colspan=\"1000\">from the market, Ana brings them</td></tr>"
        "<tr><td>Blanket</td><td>the big one</td><td colspan=\"1000\">it lies in the hall</td></tr><tr><td rowspan=\"2\" bgcolor=\"#ffeecc\">Tickets, for all of us and both ways</td><td>out</td><td>9:00</td></tr><tr><td>back</td><td>18:30</td></tr></table>"
        "<table border=\"1\"><tr><td colspan=\"1000\">left cell</td><td colspan=\"1000\">right cell</td></tr></table></blockquote></div>")};
    addr_add(&d.to, first_name, first_email);
    win = app.win;
    Composer *c = compose_open(&d);
    settle(.2), letter_unfold(c);
    SOON(!editor_late(c->quote));
    settle(.2);
}
static bool want(const char *name, const char *part) { return !*part || strstr(name, part); }

static void shots(const char *to, const char *part) {
    mkdir(to, 0755);
    static const struct { const char *name; float scale; bool dark; } looks[] = {{"dark", 1, true}, {"light", 1, false}, {"dark2", 2, true}, {"light2", 2, false}};
    char name[120];
    for (int l = 0; l < COUNT(looks); l++) {
#define SHOT(what, w, h, make) \
    snprintf(name, sizeof name, "%s-%s", what, looks[l].name); \
    if (want(name, part)) { look(w, h, looks[l].scale, looks[l].dark); make; shot(to, name); put_away(); }
        SHOT("empty", 1000, 760, fresh());
        SHOT("docked", 1000, 760, example(true));
        SHOT("suggest", 1000, 760, ({ fresh(); type("ni"); }));
        SHOT("large", 1280, 860, ({ Composer *c = example(true); c->place = PLACE_LARGE; }));
        SHOT("narrow", 420, 760, example(false));
        SHOT("options", 1000, 760, ({ Composer *c = example(false); c->d.priority = 1; c->d.sign = c->d.encrypt = c->d.ask_receipt = true; c->d.remind_at = time(NULL) + 3 * 86400; }));
        SHOT("tokens", 1000, 760, ({ Composer *c = example(false); field_paste(c, FL_CC, "zaza@example.org, ana@gmial.com, nobody, Tamar Lomidze <tamar@lomidze.example>"); c->f[FL_CC].shown = true; settle(.1); click("Tamar Lomidze"); }));
        SHOT("quote", 1000, 760, ({ Composer *c = example(false); letter_unfold(c); settle(.1); motion(500, 500); }));
        SHOT("drop", 1000, 760, ({ Composer *c = example(false); Rect r = c->sheet; char u[200]; snprintf(u, sizeof u, "file://%s", file_png); drop_at(r.x + 200, r.y + 200, u, false); }));
        SHOT("emoji", 1000, 760, ({ example(false); click("Emoji"); }));
        SHOT("emojisearch", 1000, 760, ({ example(false); click("Emoji"); settle(.1); type("heart"); }));
        SHOT("complete", 1000, 760, ({ Composer *c = fresh(); field_paste(c, FL_TO, first_email); c->focus_next = 3; settle(.1); type("Lovely :sm"); }));
        SHOT("snippet", 1000, 760, ({ Composer *c = fresh(); field_paste(c, FL_TO, first_email); c->focus_next = 3; settle(.1); type(";"); }));
        SHOT("later", 1000, 760, ({ example(false); click("Send later"); }));
        SHOT("pick", 1000, 760, ({ example(false); click("Send later"); settle(.1); click("Another day or time"); }));
        SHOT("more", 1000, 760, ({ example(false); click("More"); }));
        SHOT("templates", 1000, 760, ({ example(false); click("More"); settle(.1); click("Templates"); }));
        SHOT("unread", 1000, 760, unread_letter(true)); doc_box_test(NULL);
        SHOT("unreadnarrow", 420, 760, unread_letter(true)); doc_box_test(NULL);
        SHOT("unreadgoes", 1000, 760, unread_letter(false)); doc_box_test(NULL);
        SHOT("spans", 1000, 760, spans()); // 856
        SHOT("spansnarrow", 420, 760, spans());
        SHOT("notemplate", 1000, 760, ({ example(false); ui_toast(app.ui, tr("The template was not saved: a picture in the letter could not be loaded. Try it again later."), NULL, NULL, NULL); }));
        SHOT("keys", 1000, 760, ({ example(false); click("More"); settle(.1); click("Sign and encrypt"); }));
        SHOT("encrypted", 1000, 760, ({ Composer *c = example(false); char e[CRYPT_ERR]; pgp_generate("Nino", first_email, "", e); pgp_generate("Ana", "ana@kapanadze.example", "", e); encrypt_set(c, true); settle(.4); click("More"); settle(.1); click("Sign and encrypt"); settle(.2); }));
        SHOT("missing", 1000, 760, ({ my_key(); answers(comes("sh-m", "sh-tm", "vera@example.org", "shm@x", "<gone@x>", 0), false); }));
        SHOT("missingnarrow", 420, 760, ({ my_key(); answers(comes("sh-m", "sh-tm", "vera@example.org", "shm@x", "<gone@x>", 0), false); }));
        SHOT("about-off", 1000, 760, ({ int e = comes("sh-1", "sh-t1", "vera@example.org", "sh1@x", NULL, 0); with_file(e, "plan.pdf.gpg", "application/octet-stream", NULL); answers(e, false); }));
        SHOT("off", 420, 760, ({ my_key(); int e = comes("sh-1", "sh-t1", "nino.beridze@example.org", "sh1@x", NULL, 0); with_file(e, "plan.pdf.gpg", "application/octet-stream", NULL); Composer *c = answers(e, false); encrypt_set(c, true); settle(.2); shot(to, arena_printf(&app.ui->frame, "%s-to", name)); encrypt_off(c); settle(.4); }));
        SHOT("about-on", 1000, 760, ({ my_key();
            Composer *c = answers(comes("sh-2", "sh-t2", "tamar@lomidze.example", "sh2@x", NULL, F_ENCRYPTED), false); c->d.encrypt = c->said_before = true; }));
        SHOT("about-mail", 1000, 760, ({ my_key(); key_by_mail("zura@example.org"); Composer *c = answers(comes("sh-3", "sh-t3", "zura@example.org", "sh3@x", NULL, F_ENCRYPTED), false); c->d.encrypt = true; settle(.3); }));
        SHOT("about-ask", 1000, 760, ({ Composer *c = answers(comes("sh-3", "sh-t3", "zura@example.org", "sh3@x", NULL, F_ENCRYPTED), false); c->d.encrypt = true; settle(.3); editor_insert_text(c->ed, "Yes", 3); send_try(c, 0); }));
        SHOT("keysbefore", 1000, 760, ({ Composer *c = example(false); char e[CRYPT_ERR]; pgp_generate("Nino", first_email, "", e); pgp_generate("Ana", "ana@kapanadze.example", "", e); c->dirty = true; compose_save(c); settle(.2); click("More"); settle(.1); click("Sign and encrypt"); settle(.2); }));
        SHOT("rough", 1000, 760, ({ letter_looks = only_words; example(false); letter_looks = shown_whole; }));
        SHOT("encsaved", 1000, 760, ({ Composer *c = example(false); encrypt_set(c, true); settle(.4); }));
        SHOT("aside", 1000, 760, ({ Composer *c = example(false); encrypt_set(c, true); settle(.4); key(KEY_ESC, 0, NULL); settle(.2); }));
        SHOT("link", 1000, 760, ({ Composer *c = example(false); editor_select(c->ed, 80, 95); settle(.1); key('k', MOD_CTRL, NULL); }));
        SHOT("table", 1000, 760, ({ Composer *c = example(false); setting_set("compose.format_bar", "yes"); settle(.1); click("Table"); (void)c; }));
        SHOT("colors", 1000, 760, ({ example(false); click("Colour"); }));
        SHOT("bar", 1000, 760, ({ example(true); }));
        setting_set("compose.format_bar", NULL);
        SHOT("askone", 1000, 760, ({ Composer *c = example(false); editor_insert_text(c->ed, "The list is attached. ", 22); send_try(c, 0); }));
        SHOT("askmany", 1000, 760, ({ Composer *c = example(false); c->subject.n = 0; c->subject.p[0] = 0; field_paste(c, FL_TO, "ana@gmial.com"); editor_insert_text(c->ed, "The list is attached. ", 22); send_try(c, 0); }));
        SHOT("picture", 1000, 760, ({ Composer *c = fresh(); field_paste(c, FL_TO, first_email); buf_str(&c->subject, "From the lighthouse"); c->focus_next = 3; settle(.1); type("Look:\n"); file_add_path(c, file_png, true); settle(.4); }));
        SHOT("tabs", 1280, 800, ({ Composer *a = example(false); a->back = PLACE_DOCK; a->place = PLACE_TAB; fresh(); example(false); }));
        SHOT("sent", 1000, 760, ({ Composer *c = example(false); cfg.undo_send = 10; send_try(c, 0); settle(.9); }));
        snprintf(name, sizeof name, "stamped-%s", looks[l].name);
        if (want(name, part)) { look(1000, 760, looks[l].scale, looks[l].dark); Composer *c = example(false); send_try(c, 0); settle(.2); char p[600]; snprintf(p, sizeof p, "%s/%s.png", to, name); headless_shot(win, p); settle(.6); put_away(); }
        snprintf(name, sizeof name, "window-%s", looks[l].name);
        if (want(name, part)) {
            look(1000, 760, looks[l].scale, looks[l].dark);
            Composer *c = example(true);
            click("Open in a new window"); settle(.3);
            if (c->win) { win = c->win; headless_set_size(win, 900, 860, looks[l].scale); shot(to, name); }
            win = app.win;
            put_away();
        }
        settle(.1);
    }
}
