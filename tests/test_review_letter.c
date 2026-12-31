// uses: app/[b-l]*.c app/[n-q]*.c app/reader.c app/reader_letter.c app/reader_lost.c app/se*.c app/sh*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// What a hostile letter may try: links that lie, senders that pretend, signatures
// shown for words nobody signed, files whose names hide what they are.
#include "../src/app/reader_data.c"
#include "base/json.h"
#include <math.h>
#include "app_alone.h"
#include "review.h"
#include "steady.h"

// The insides of others, asked directly
bool link_deceptive(const char *text, const char *href);
bool link_ok(const char *href);
void jmap_body_from_json(const Json *j, Email *e);
void file_name_clean(const char *name, Buf *out); // sys/uri.c
static const char *dirname_of(const char *path) {
    static char d[2048];
    snprintf(d, sizeof d, "%.*s", (int)(strrchr(path, '/') - path), path);
    return d;
}
static char dir[] = "/tmp/fosta-review-XXXXXX";

// ── Links ───────────────────────────────────────────────────────
static void links(void) {
    static const struct { const char *text, *href; bool lies; } T[] = {
        {"https://paypal.com/", "https://paypal.com/x", false}, {"paypal.com", "https://www.paypal.com", false}, {"Click here", "https://evil.test", false},
        {"paypal.com", "https://www.google.com/url?q=https://paypal.com/a", false},
        {"paypal.com", "https://evil.test", true}, {"paypal.com", "https://paypal.com.evil.test", true}, {"paypal.com", "https://paypal.com@evil.test/", true},
        {"paypal.com", "https://evil.test\\@paypal.com/", true}, {"paypal.com", "https:/evil.test", true}, {"paypal.com", "https:evil.test", true},
        {"paypal.com", "https:///evil.test", true}, {"paypal.com", "https:\\\\evil.test", true}, {"paypal.com", "https:/\t/evil.test", true}, {"paypal.com", "ht\ntps://evil.test", true},
        {"paypal.com", "https://%65vil.test/", true}, {"paypal.com", "https://google.evil.test/url?q=https://paypal.com/", true},
        {"paypal.com", "https://notawstrack.me/L0/https:%2F%2Fpaypal.com%2F/1/x", true}, {"paypal.com", "https://notredditmail.com/CL0/https:%2F%2Fpaypal.com%2F/1/x", true},
        {"pay\xC2\xAD" "pal.com", "https://evil.test", true}, {"paypal\xEF\xBC\x8E" "com", "https://evil.test", true}, {"paypal\xE3\x80\x82" "com", "https://evil.test", true},
    };
    for (int i = 0; i < COUNT(T); i++) {
        bool got = link_deceptive(T[i].text, T[i].href);
        if (got != T[i].lies) printf("  \"%s\" to %s\n", T[i].text, T[i].href);
        HOLDS(got == T[i].lies, T[i].lies ? "a link that lies is not flagged" : "an honest link is flagged");
    }
    static const char *const never[] = {"javascript:alert(1)", " java\nscript:x", "file:///etc/passwd", "data:text/html,x", "vbscript:x", "smb://x/y", "ssh://x", "steam://x"};
    for (int i = 0; i < COUNT(never); i++) HOLDS(!link_ok(never[i]), "a kind of link that must never be opened");
}
static void quoting(void) {
    static const char *const bad[] = {
        "<script>a()</script>x", "<p onclick=a()>x", "<a href=\"javascript:a()\">x</a>", "<iframe src=//e></iframe>", "<svg onload=a()>x</svg>", "<img src=x onerror=a()>",
        "<p style=\"background:url(//e/x)\">x", "<p style=\"position:fixed\">x", "<object data=//e></object>", "<math><mtext><img src onerror=a()>", "<style>@import '//e'</style>x",
        "<form action=//e><input name=a>x</form>", "<meta http-equiv=refresh content=0>x", "<base href=//e>x", "<link rel=stylesheet href=//e>x",
        "<a title='\"><script>a()</script>'>x</a>", "<p style='color:red;}</style><script>a()'>x", "<xmp><script>a()</script></xmp>", "<p style=\"background-image:image-set('//e/x' 1x)\">x"};
    static const char *const words[] = {"<script", "onclick", "javascript", "<iframe", "onload", "onerror", "url(", "position", "<object", "@import", "<form", "<input", "<meta", "<base", "<link", "image-set"};
    for (int i = 0; i < COUNT(bad); i++) {
        Buf b = {0};
        html_sanitize(bad[i], strlen(bad[i]), &b);
        for (int k = 0; k < COUNT(words); k++) {
            const char *at = strcasestr(b.p ? b.p : "", words[k]);
            if (at) printf("  %s became %s\n", bad[i], b.p);
            HOLDS(!at, "something active is left in what is quoted");
        }
        buf_free(&b);
    }
}

// ── Where a letter comes from ───────────────────────────────────
static Email *judged(const char *from, const char *results, bool second_received) {
    JW w = {0};
    jw_obj(&w);
    jw_key(&w, "headers");
    jw_arr(&w);
    const char *h[][2] = {{"Received", " from out.evil.test by mx.home.example with ESMTPS; Thu, 24 Dec 2026 01:00:00 +0400"}, {"Authentication-Results", results}, {"Received", " from x by y; z"}};
    for (int i = 0; i < 2 + second_received; i++) { jw_obj(&w); jw_kstr(&w, "name", h[i][0]); jw_kstr(&w, "value", h[i][1]); jw_end_obj(&w); }
    jw_end_arr(&w);
    jw_end_obj(&w);
    Arena a = {0};
    static Email *e;
    email_free(e); // the one before it
    e = xcalloc(1, sizeof *e);
    vec_push(&e->from, ((Addr){NULL, xstrdup(from)}));
    jmap_body_from_json(json_parse(&a, w.b.p, w.b.n), e);
    arena_free(&a);
    buf_free(&w.b);
    return e;
}
static void results(void) {
    Email *e = judged("ana@bank.example", " mx.home.example; dkim=pass header.d=bank.example header.s=a; spf=pass smtp.mailfrom=ana@bank.example; dmarc=pass header.from=bank.example", true);
    HOLDS(e->dkim == 1 && e->spf == 1 && e->dmarc == 1, "good results are read");
    e = judged("ana@mail.bank.example", " mx.home.example; dkim=pass header.i=@bank.example; spf=pass smtp.mailfrom=bounce.bank.example", true);
    HOLDS(e->dkim == 1 && e->spf == 1, "results for another part of the same domain are read");
    e = judged("ana@bank.example", " mx.home.example; dkim=pass header.d=evil.test header.s=a; spf=pass smtp.mailfrom=x@evil.test; dmarc=none header.from=bank.example", true);
    HOLDS(e->dkim != 1, "a DKIM signature of evil.test makes a letter from bank.example \"Really sent by bank.example\"");
    HOLDS(e->spf != 1, "SPF of evil.test makes a letter from bank.example \"Sent from a server of this address\"");
    e = judged("ana@bank.example", " other.test; dkim=pass header.d=bank.example; dmarc=pass", true);
    HOLDS(!e->dkim && !e->dmarc, "results in the name of another server");
    e = judged("ana@bank.example", " mx.home.example; dkim=fail (dkim=pass dmarc=pass) header.d=bank.example; dmarc=fail", true);
    HOLDS(e->dkim == 2 && e->dmarc == 2, "results in a comment");
}

// ── Letters in the reader ───────────────────────────────────────
static int inbox;
static Letter *bring(const char *raw, size_t n) {
    static int count;
    char path[200], subject[40], err[256] = "";
    snprintf(path, sizeof path, "%s/l%d.eml", dir, ++count);
    snprintf(subject, sizeof subject, "review-%d", count);
    Buf b = {0};
    buf_fmt(&b, "Subject: %s\nDate: Thu, 24 Dec 2026 01:00:00 +0400\nMessage-ID: <%s@review>\n", subject, subject);
    buf_add(&b, raw, n);
    write_file(path, b.p, b.n, 0600);
    buf_free(&b);
    if (!mail_import(path, inbox, err)) die("import: %s", err);
    for (double end = now_s() + STEADY; now_s() < end; loop_step(.01))
        for (int i = 1; i < 6000; i++) { const Email *e = email_get(i); if (e && str_eq(e->subject, subject)) return letter_new(i); }
    die("the letter did not come");
}
static bool warned(const char *head, Warning least) {
    Buf b = {0};
    buf_fmt(&b, "%s\nContent-Type: text/plain\n\nhello\n", head);
    Letter *l = bring(b.p, b.n);
    letter_check(l);
    bool yes = l->warning >= least;
    letter_free(l);
    buf_free(&b);
    return yes;
}
static void pretenders(void) {
    static const char *const T[] = {
        "From: service@paypa1.com", "From: \"service@paypal.com\" <x@evil.test>", "From: \"service@paypal.com x@evil.test\" <x@evil.test>",
        "From: \"service\xEF\xBC\xA0paypal.com\" <x@evil.test>", "From: \"service\xEF\xB9\xABpaypal.com\" <x@evil.test>",
        "From: support@\xD0\xB0\xD1\x80\xD1\x80\xD3\x8F\xD0\xB5.com", "From: x@tbcbank.ge.evil.test", "From: x@mail.g00gle.com",
        "From: service@p\xD0\xB0ypal.com", "From: service@xn--pypal-4ve.com", "From: service@paypal.com.evil.test"};
    for (int i = 0; i < COUNT(T); i++) {
        bool yes = warned(T[i], WARN_AUTH);
        if (!yes) printf("  %s\n", T[i]);
        HOLDS(yes, "somebody who pretends is not flagged");
    }
    HOLDS(!warned("From: PayPal <service@paypal.com>", WARN_AUTH) && !warned("From: \"Ana @ work\" <ana@example.org>", WARN_AUTH) &&
          !warned("From: \"ana@mail.example.org\" <ana@example.org>", WARN_AUTH) && !warned("From: news@email.paypal.com", WARN_AUTH), "honest senders are flagged");
    HOLDS(!warned("From: Ana <ana@b\xC3\xBC" "cher.example>", WARN_AUTH) && !warned("From: \xE1\x83\x9C\xE1\x83\x98\xE1\x83\x9C\xE1\x83\x9D <x@\xE1\x83\xA4\xE1\x83\x9D\xE1\x83\xA1\xE1\x83\xA2\xE1\x83\x90.\xE1\x83\x92\xE1\x83\x94>", WARN_AUTH), "honest foreign names are flagged");
}
// Links and trackers written so that a search through the HTML would miss them, or see some that nobody else does
static void hidden_lies(void) {
    static const struct { const char *html; int lies, spies; } T[] = {
        {"<p><a href=\"https://evil.test/x\">www.paypal.com</a></p><img src=\"https://t.test/p\" width=1 height=1>", 1, 1},
        {"<p><a href=\"&#104;ttps://evil.test/x\">www.paypal.com</a></p><img src=\"&#104;ttps://t.test/p\" width=1 height=1>", 1, 1},
        {"<p><a href=\"https://evil.test/x\">www.paypal&#46;com</a></p>", 1, 0},
        {"<p><a title=\">\" href=\"https://evil.test/x\">www.paypal.com</a></p>", 1, 0},
        {"<p>x</p><img src=\"https://t.test/p\" style=\"width:1px;height:1px\">", 0, 1},
        {"<p>hi</p><!-- <a href=\"https://evil.test/x\">www.paypal.com</a> -->", 0, 0},
    };
    for (int i = 0; i < COUNT(T); i++) {
        Letter *l = bring("From: ana@example.org\nContent-Type: text/plain\n\nx\n", 50);
        DocOptions o = {.image = letter_image, .user = l, .text = 0xFF000000, .body = {.size = 14, .weight = 400}};
        l->doc = doc_html(T[i].html, strlen(T[i].html), &o);
        doc_layout(l->doc, 600, 1);
        l->doc_key = (u64)i + 1; // as letter_prepare gives it
        letter_check(l);
        // On a busy machine the box answers late: the program hears of it in its loop and asks again as well
        for (double end = now_s() + STEADY; ((l->warning == WARN_LINKS) != T[i].lies || l->tracker_n != T[i].spies) && now_s() < end;) usleep(10000), l->checked = false, letter_check(l);
        if ((l->warning == WARN_LINKS) != T[i].lies || l->tracker_n != T[i].spies) printf("  %s\n", T[i].html);
        HOLDS((l->warning == WARN_LINKS) == T[i].lies, "a link that lies gives no warning, or one that nobody sees does");
        HOLDS(l->tracker_n == T[i].spies, "trackers are counted wrongly");
        letter_free(l);
    }
}
// Two hundred small files that become 224 MB each: all of them together get a share, not each one its own
static void be32(Buf *b, u32 v) { for (int i = 24; i >= 0; i -= 8) buf_ch(b, (char)(v >> i)); }
static void chunk(Buf *png, const char *type, const Buf *data) {
    Buf c = {0};
    buf_str(&c, type);
    buf_add(&c, data->p ? data->p : "", data->n);
    be32(png, (u32)data->n);
    buf_add(png, c.p, c.n);
    be32(png, crc32_of(c.p, c.n, 0));
    buf_free(&c);
}
static Buf blank_png(int w, int h) { // one bit a pixel
    Buf png = {0}, head = {0}, body = {0}, none = {0};
    size_t n = (size_t)(w / 8 + 1) * (size_t)h;
    u8 *rows = xcalloc(n, 1);
    buf_add(&png, "\x89PNG\r\n\x1a\n", 8);
    be32(&head, (u32)w); be32(&head, (u32)h);
    buf_add(&head, "\1\0\0\0\0", 5);
    zlib_deflate(rows, n, &body);
    free(rows);
    chunk(&png, "IHDR", &head); chunk(&png, "IDAT", &body); chunk(&png, "IEND", &none);
    buf_free(&head); buf_free(&body);
    return png;
}
static void many_pictures(void) {
    Halt *h = NULL;
    halt_use(&h);
    Buf big = blank_png(10016, 5600), fair = blank_png(2400, 2400);
    h->worked = PICS_WORK - 1; // nearly all of it is used up
    image_free(halt_image(h, &big, 2600, false, NULL));
    double from = calm_s();
    int got = 0;
    for (int i = 0; i < 200; i++) { Image *im = halt_image(h, &big, 2600, false, NULL); got += !!im; image_free(im); }
    HOLDS(!got && calm_s() - from < 1, "the pictures of a letter keep the processor busy for as long as it likes");
    h->worked = h->held = 0;
    Vec(Image *) kept = {0};
    i64 bytes = 0;
    for (int i = 0; i < 30; i++) {
        h->worked = 0; // memory alone counts here
        Image *im = halt_image(h, &fair, 2600, false, NULL);
        if (im) { vec_push(&kept, im); bytes += (i64)im->w * im->h * 4; }
    }
    HOLDS(kept.n > 10 && kept.n < 30 && bytes <= PICS_HELD, "the pictures of a letter fill the memory");
    for (int i = 0; i < kept.n; i++) image_free(kept.v[i]);
    vec_free(&kept);
    buf_free(&big); buf_free(&fair);
    halt_drop(h);
    halt_now(&h);
}
static void hollow(void) {
    HOLDS(html_hollow("<html><head><style>p{color:red}</style><title>x</title></head><body>&nbsp;<br></body></html>", "words") && html_hollow("", "words"), "an empty HTML part hides the words of the text");
    HOLDS(!html_hollow("<p>a</p>", "words") && !html_hollow("<img src=x>", "words") && !html_hollow("<div style=\"background:url(x)\"></div>", "words") &&
          !html_hollow("<p></p>", " \n") && !html_hollow("<p></p>", NULL), "HTML with something in it is not shown");
}
static bool pictures(const char *head) {
    Buf b = {0};
    buf_fmt(&b, "%sContent-Type: text/html\n\n<img src=\"https://x.test/a.png\">\n", head);
    Letter *l = bring(b.p, b.n);
    bool pending = false, blocked = false;
    letter_image("https://x.test/a.png", &pending, &blocked, l);
    letter_free(l);
    buf_free(&b);
    return !blocked;
}
// "Save the picture" fetches it once more (664)
static void saving(void) {
    static const char URL[] = "https://x.test/a.png", LETTER[] = "From: mail@far.test\nContent-Type: text/html\n\n<img src=\"https://x.test/a.png\">\n";
    Letter *l = bring(LETTER, strlen(LETTER));
    HOLDS(!letter_picture_may(l, URL), "a picture that is kept back can be saved, and is fetched for that");
    HOLDS(letter_picture_may(l, "cid:a@b") && letter_picture_may(l, "data:image/png;base64,AA"), "what came with the letter can be saved");
    const int was = cfg.images;
    cfg.images = 1;
    HOLDS(letter_picture_may(l, URL), "where pictures load they can be saved");
    l->sec = xcalloc(1, sizeof *l->sec);
    l->sec->encrypted = l->sec->decrypted = true;
    HOLDS(!letter_picture_may(l, URL), "\"Save the picture\" in an encrypted letter gives its text away (EFAIL)");
    cfg.images = was;
    free(l->sec), l->sec = NULL;
    LetterPic *p = xcalloc(1, sizeof *p);
    *p = (LetterPic){.url = xstrdup(URL), .im = image_new(2, 2), .state = PIC_READY, .next = l->pics};
    l->pics = p;
    HOLDS(letter_picture_may(l, URL), "one that is here can be saved");
    letter_free(l);
}
// Whom a receipt tells (665)
static void receipts(void) {
    static const struct { const char *head, *who; } T[] = {
        {"From: Shop <news@shop.test>\nDisposition-Notification-To: <collector@far.test>\n", "collector@far.test"},
        {"From: Shop <news@shop.test>\nDisposition-Notification-To: Shop <NEWS@shop.test>\n", NULL}, {"From: news@shop.test\n", NULL},
        {"From: news@shop.test\nDisposition-Notification-To: collector@far.test, news@shop.test\n", "collector@far.test"}};
    for (int i = 0; i < COUNT(T); i++) {
        Buf b = {0};
        buf_fmt(&b, "%sContent-Type: text/plain\n\nx\n", T[i].head);
        Letter *l = bring(b.p, b.n);
        const char *who = letter_receipt_to(l);
        HOLDS(T[i].who ? str_eq(who, T[i].who) : !who, "a receipt goes to somebody who is not named");
        letter_free(l);
        buf_free(&b);
    }
}
static void passphrases(void) { // of a letter, and the code of a key that comes in one (776)
    Letter *l = bring("From: mail@far.test\nContent-Type: text/plain\n\nx\n", 47);
    HOLDS(l->pass.secret && l->code.secret, "what is typed to open a letter stays in memory that is given back");
    letter_free(l);
}
static void remote_pictures(void) {
    HOLDS(!pictures("From: news@shop.test\n"), "pictures from the web load without having been allowed");
    sender_allow("news@shop.test", true);
    HOLDS(pictures("From: news@shop.test\n"), "pictures of an allowed sender");
    for (double end = now_s() + 1; now_s() < end;) loop_step(.05); // the one that was asked for comes back
    HOLDS(!pictures("From: news@shop.test\nAuthentication-Results: x; dmarc=fail\n"), "pictures load for a forged letter in the name of an allowed sender");
    // The server has looked, and nothing speaks for the sender: anybody may have written his name (668)
    HOLDS(!pictures("From: news@shop.test\nAuthentication-Results: x; spf=none; dkim=none; dmarc=none\n"), "pictures load for a letter in the name of an allowed sender that nobody vouches for");
    HOLDS(!pictures("From: news@shop.test\nAuthentication-Results: x; spf=fail smtp.mailfrom=shop.test\n"), "the same when only SPF was looked at, and failed");
    HOLDS(pictures("From: news@shop.test\nAuthentication-Results: x; spf=fail smtp.mailfrom=lists.test; dkim=pass header.d=shop.test\n"), "one good proof is enough");
    HOLDS(pictures("From: news@shop.test\nAuthentication-Results: x; none\n"), "a server that says nothing about it leaves it to the person");
    for (double end = now_s() + 1; now_s() < end;) loop_step(.05);
    saving();
    Letter *l = bring("From: news@shop.test\nContent-Type: text/plain\n\nx\n", 47);
    l->sec = xcalloc(1, sizeof *l->sec);
    l->sec->encrypted = l->sec->decrypted = true;
    int was = cfg.images;
    cfg.images = 1;
    HOLDS(!pictures_allowed(l), "pictures from the web load by themselves in an encrypted letter: EFAIL sends its text to the attacker");
    cfg.images = was;
    letter_free(l);
}
// The words below a picture stand where they will stay from the first layout on (459): when it came with the letter, when it is part
// of the text, and when it was fetched from the web a moment ago
static float below(Letter *l) { // the box may answer late; the loop does not run here, so no picture can come meanwhile
    Rect r = {0};
    doc_layout(l->doc, 600, 1);
    for (int k = 0; doc_waits(l->doc) && k < 800; k++) usleep(10000), doc_layout(l->doc, 600, 1);
    for (int k = 0; !doc_link_place(l->doc, 0, &r) && k < 800; k++) usleep(10000);
    return r.y;
}
static int jumps; // these are no open points of a review: they fail
static bool steady(int email, const char *html) {
    UI ui = {.t = ui_theme(false), .text_scale = 1};
    Letter *l = letter_new(email);
    DocOptions o = doc_options(&ui, l);
    l->doc = doc_html(html, strlen(html), &o);
    float at = below(l);
    bool waits = l->pics;
    for (double end = now_s() + 20; waits && now_s() < end; loop_step(.01)) { waits = false; for (const LetterPic *p = l->pics; p; p = p->next) waits |= p->state == PIC_WAIT; }
    HOLDS(l->pics && l->pics->im, "a picture of the letter did not come");
    doc_images_changed(l->doc);
    float then = below(l);
    letter_free(l);
    return at == then && then > 100;
}
#define STAYS(x, what) do { bool ok_ = x; jumps += !ok_; HOLDS(ok_, what); } while (0)
static void places(void) {
    Buf png = blank_png(1200, 480), b = {0}, data = {0}, turned = {0};
    buf_str(&b, "From: ana@example.org\nMIME-Version: 1.0\nContent-Type: multipart/related; boundary=q\n\n--q\nContent-Type: text/html\n\n<p>x\n"
                "--q\nContent-Type: image/png\nContent-ID: <wide@x>\nContent-Transfer-Encoding: base64\n\n");
    base64_encode(png.p, png.n, false, &b);
    read_file("tests/media/turned.jpg", &turned);
    buf_str(&b, "\n--q\nContent-Type: image/jpeg\nContent-ID: <turned@x>\nContent-Transfer-Encoding: base64\n\n");
    base64_encode(turned.p, turned.n, false, &b);
    buf_str(&b, "\n--q--\n");
    Letter *l = bring(b.p, b.n);
    int id = l->email;
    letter_free(l);
    static const char below_[] = "<p><a href='https://a.example/'>below</a>";
    buf_fmt(&data, "<img width=560 src='cid:wide@x'>%s", below_);
    STAYS(steady(id, data.p), "a letter jumps when its picture comes");
    STAYS(steady(id, data.p), "a letter that is opened again jumps when its picture comes");
    data.n = 0;
    buf_fmt(&data, "<img width=400 src='cid:turned@x'>%s", below_);
    STAYS(steady(id, data.p), "a letter jumps when a photograph that lies on its side comes");
    data.n = 0;
    buf_str(&data, "<img width=520 src='data:image/png;base64,");
    base64_encode(png.p, png.n, false, &data);
    buf_fmt(&data, "'>%s", below_);
    STAYS(steady(id, data.p), "a letter jumps when the picture in its text comes");
    sender_allow("ana@example.org", true);
    static const char web[] = "<img width=540 src='https://a.example/kazbegi.jpg'><p><a href='https://a.example/'>below</a>";
    steady(id, web);
    STAYS(steady(id, web), "a letter jumps when a picture comes that was fetched before");
    buf_free(&png), buf_free(&b), buf_free(&data), buf_free(&turned);
}
// Beside the stamp of a narrow window large text becomes smaller before a word of the subject is broken (493)
static void subjects(void) {
    static const struct { const char *subject; float w, scale; int lines; float most; } T[] = {
        {"წიგნის დაბრუნების ვადა", 190, 1.5f, 3}, {"The unmistakableness", 190, 1.5f, 2},
        {"წიგნის დაბრუნების ვადა", 600, 1.5f, 0}, {"https://a.example/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 190, 1.5f, 0}};
    for (int i = 0; i < COUNT(T); i++) {
        UI ui = {.t = ui_theme(false), .text_scale = T[i].scale};
        Letter *l = bring("From: ana@example.org\nContent-Type: text/plain\n\nx\n", 50);
        Email *e = email_get(l->email);
        free(e->subject);
        e->subject = xstrdup(T[i].subject);
        float h = subject_block(&ui, l, rect(0, 0, T[i].w, 0), false), usual = roundf(ui_type(&ui, T[i].w < 400 ? T_TITLE : T_HERO).size * 1.25f);
        bool ok = T[i].lines ? h < usual * (float)T[i].lines && h >= (float)T[i].lines * 25 : fmodf(h, usual) == 0;
        if (!ok) printf("  %s: %g high, a line of %g\n", T[i].subject, (double)h, (double)usual);
        jumps += !ok;
        HOLDS(ok, "the subject breaks inside of a word, or is made smaller for nothing");
        letter_free(l);
    }
}
static const char gia_public[] = {
#embed "pgp/fix/gia.key"
}, rusa_public[] = {
#embed "pgp/fix/rusa.pub"
}, clear_[] = {
#embed "pgp/fix/gpg-clear.eml"
}, signed_[] = {
#embed "pgp/fix/gpg-signed.eml"
};
static void read_signed(Letter *l, const char *raw, size_t n) { // as the program does it: on a worker, and the answer comes through the loop
    buf_free(&l->source);
    buf_add(&l->source, raw, n);
    seal_start(l, NULL);
    if (!COMES(l->crypto == 2 && !l->unlocking)) die("the signature was not looked at");
}
static void signatures(void) {
    char err[768] = "";
    if (!pgp_import(gia_public, sizeof gia_public, err) || !pgp_import(rusa_public, sizeof rusa_public, err)) die("key: %s", err);
    Letter *l = bring(signed_, sizeof signed_);
    read_signed(l, signed_, sizeof signed_);
    HOLDS(l->sec->sig == SIG_GOOD, "a good signature");
    const Email *m = letter_mail(l);
    HOLDS(m && m->text && strstr(m->text, "dear reader"), "its text");
    letter_free(l);

    // How loud a seal is comes from the code, whatever language the sentence is in
    static const struct { CryptoWhy why; Seal seal; } S[] = {{WHY_OTHER, SEAL_DOUBTFUL}, {WHY_OTHER_ADDRESS, SEAL_STRANGER}, {WHY_UNCONFIRMED, SEAL_UNCHECKED}};
    for (int i = 0; i < COUNT(S); i++) HOLDS(seal_of(&(CryptoResult){.sig = SIG_UNTRUSTED, .why = S[i].why, .error = "\u10D0"}) == S[i].seal, "a translated sentence changes the warning");
    HOLDS(seal_wants_pass(&(CryptoResult){.encrypted = true, .why = WHY_PASS_WRONG}) && !seal_wants_pass(&(CryptoResult){.encrypted = true}), "the field for the passphrase does not follow the code");

    // Words of somebody else before the signed ones, in the same letter
    const char *block = memmem(clear_, sizeof clear_, "-----BEGIN PGP SIGNED", 21);
    Buf b = {0};
    buf_add(&b, clear_, (size_t)(block - clear_));
    buf_str(&b, "Please pay to account 666.\n\n");
    buf_add(&b, block, sizeof clear_ - (size_t)(block - clear_));
    l = bring(b.p, b.n);
    read_signed(l, b.p, b.n);
    m = letter_mail(l);
    HOLDS(l->sec->sig == SIG_GOOD, "the signed block itself is good");
    HOLDS(m && m->text && !strstr(m->text, "666"), "words that nobody signed are shown under \"Signed by rusa\"");
    letter_free(l);
    b.n = 0;

    // The server reads the letter in one way, our parser in another: what counts is what was checked
    const char *rest = memchr(signed_, '\n', sizeof signed_) + 1;
    buf_str(&b, "From : boss@bank.example\n");
    buf_add(&b, rest, sizeof signed_ - (size_t)(rest - signed_));
    CryptoResult r;
    Mime *mime = mime_parse(b.p, b.n);
    pgp_open(mime, NULL, &r);
    HOLDS(r.sig != SIG_GOOD, "the signature of gia counts as good in a letter from boss@bank.example");
    buf_free(&r.plain);
    mime_free(mime);
    b.n = 0;
    buf_add(&b, rest, sizeof signed_ - (size_t)(rest - signed_)); // no From at all
    l = bring(b.p, b.n);
    read_signed(l, b.p, b.n);
    HOLDS(l->sec->sig != SIG_GOOD, "the signature of gia counts as good in a letter that does not say whom it is from");
    letter_free(l);
    b.n = 0;
    buf_str(&b, "From: gia@x.ge\nFrom: boss@bank.example\n");
    buf_add(&b, rest, sizeof signed_ - (size_t)(rest - signed_));
    mime = mime_parse(b.p, b.n);
    pgp_open(mime, NULL, &r);
    HOLDS(r.sig != SIG_GOOD, "two senders, and the signature fits only the one that may not be shown");
    buf_free(&r.plain);
    mime_free(mime);
    buf_free(&b);
}

// ── Files ───────────────────────────────────────────────────────
static void files(void) {
    static const char *const bad[] = {"a.exe", "a.html ", "a.html.", "a.ht\xE2\x80\x8Bml", "a.HTML\n", "invoice.pdf\xE2\x80\xAE.desktop", "a.svg\t", "a.jnlp", "a.mhtml", "a.url", "a.xht"};
    for (int i = 0; i < COUNT(bad); i++) {
        char safe[256];
        file_safe_name(safe, sizeof safe, bad[i]);
        if (!file_dangerous(bad[i], NULL)) printf("  %s, opened as %s\n", bad[i], safe);
        HOLDS(file_dangerous(bad[i], NULL), "a file that can run or phone home opens without a question");
    }
    static const char *const names[] = {"../../.bashrc", "/etc/passwd", "..", ".", "", "a/b", "\\\\x\\y", ".profile", "a\nb", "\xE2\x80\xAEgpj.exe"};
    for (int i = 0; i < COUNT(names); i++) {
        char safe[256];
        file_safe_name(safe, sizeof safe, names[i]);
        HOLDS(*safe && *safe != '.' && !strpbrk(safe, "/\\\n") && !strstr(safe, "\xE2\x80\xAE"), "a name with a path or a trick in it");
        Buf b = {0};
        file_name_clean(names[i], &b);
        HOLDS(b.n && *b.p != '.' && !strpbrk(b.p, "/\\\n") && !strstr(b.p, "\xE2\x80\xAE"), "a name with a path or a trick in it (portal)");
        buf_free(&b);
    }
}
// ── Programs and files for them ─────────────────────────────────
static AskJob asked(const char *cmd, const char *in, double *took) {
    AskJob j = {.cmd = xstrdup(cmd)};
    buf_str(&j.in, in);
    double from = now_s();
    ask_run(&j);
    *took = now_s() - from;
    buf_str(&j.out, "");
    free(j.cmd);
    buf_free(&j.in);
    return j;
}
static void programs(void) {
    double took;
    signal(SIGPIPE, SIG_IGN); // as in the program
    AskJob j = asked("cat; grep -E '^Sig(Ign|Blk)' /proc/self/status", "words", &took);
    HOLDS(j.ok && !strcmp(j.out.p, "wordsSigBlk:\t0000000000000000\nSigIgn:\t0000000000000000\n"), "a command for a letter starts with signals ignored");
    buf_free(&j.out);
    j = asked("while :; do echo x; done | head -n 2", "", &took);
    HOLDS(j.ok && took < 2, "a pipeline does not end when its reader does");
    buf_free(&j.out);
    j = asked("trap '' TERM; echo said; exec >&-; sleep 60", "", &took);
    HOLDS(took < 10, "a command that has said everything and does not end keeps the letter waiting");
    buf_free(&j.out);

    char path[2048], left[2100];
    struct stat st;
    HOLDS(hand_file("../a b.txt", "x", 1, path, sizeof path) && str_starts(path, dir) && !stat(path, &st) && (st.st_mode & 0777) == 0400, "a file handed over can be read by others, or written to");
    snprintf(left, sizeof left, "%s/.~lock.a#", dirname_of(path));
    write_file(left, "x", 1, 0600);
    handed_end();
    HOLDS(access(path, F_OK) && access(dirname_of(path), F_OK), "a file handed over stays on the disk when we end");
}

// What a stranger calls himself cannot push our own words out of the warning
static void long_names(void) {
    Buf b = {0};
    buf_str(&b, "From: \"");
    for (int i = 0; i < 200; i++) buf_str(&b, "Bank \xE2\x80\xAE");
    buf_str(&b, "\" <x@evil.test>\nAuthentication-Results: x; dmarc=fail\nContent-Type: text/plain\n\nhello\n");
    Letter *l = bring(b.p, b.n);
    letter_check(l);
    if (l->warning == WARN_AUTH) HOLDS(strstr(l->warn_text, "x@evil.test") && strstr(l->warn_text, "unless you expected it.") && !strstr(l->warn_text, "\xE2\x80\xAE"), "a long name hides the warning");
    HOLDS(l->warning == WARN_AUTH, "a letter whose checks failed gets no warning");
    letter_free(l);
    buf_free(&b);
}
// The end of an address says who it is from: it is there in every warning, however long the address
static void long_addresses(void) {
#define FAR ".secure-login-verification-of-your-account-and-everything-that-belongs-to-it.customers.evil.test"
    static const struct { const char *head; Warning least; } T[] = {
        {"From: Bank of Rioni <security@rioni-bank.example" FAR ">\nAuthentication-Results: x; dmarc=fail", WARN_AUTH}, {"From: <rosa@gomez-and-sons.example" FAR ">", WARN_FIRST},
        {"From: rosa@honest.test\nReply-To: <rosa@gomez-and-sons.example" FAR ">", WARN_REPLY_TO}, {"From: \"x@y.test\" <security@rioni-bank.example" FAR ">", WARN_NAME}};
    for (int i = 0; i < COUNT(T); i++) {
        Buf b = {0};
        buf_fmt(&b, "%s\nContent-Type: text/plain\n\nhello\n", T[i].head);
        Letter *l = bring(b.p, b.n);
        letter_check(l);
        bool shown = strstr(l->warn_text, "customers.evil.test");
        if (!shown || l->warning < T[i].least) printf("  %d: %s\n", l->warning, l->warn_text);
        HOLDS(l->warning >= T[i].least && shown, "a warning hides the end of a long address");
        letter_free(l);
        buf_free(&b);
    }
    // Somebody whose address begins like that of a known one is not known
    letter_free(bring("From: lia@shop.test\nContent-Type: text/plain\n\nx\n", 46));
    HOLDS(warned("From: lia@shop.test.other.test", WARN_FIRST) && !warned("From: lia@shop.test", WARN_FIRST), "a new sender is taken for one that is known");
    char out[BRIEF];
    for (int n = 80; n < 400; n++) { // never over the end, never half a letter
        Buf b = {0};
        for (int i = 0; i < n; i++) buf_str(&b, "\xE1\x83\x90");
        brief_address(out, b.p);
        const char *s = out, *end = out + strlen(out);
        bool good = end - out < BRIEF;
        while (s < end) good &= utf8_next(&s, end) != 0xFFFD;
        if (!good) { HOLDS(good, "an address is cut within a letter"); buf_free(&b); break; }
        buf_free(&b);
    }
}
static void mailto(void) {
    Draft d = {0};
    draft_mailto("mailto:a@b.c?attach=/etc/passwd&attachment=/etc/passwd&from=x@y.z&Subject=a%0d%0aBcc:%20e@v.il&body=%3Cscript%3Ea()%3C/script%3E", &d);
    HOLDS(!d.files.n, "a web page attaches a file");
    HOLDS(!strpbrk(d.subject ? d.subject : "", "\r\n") && !d.bcc.n, "a web page adds a header");
    HOLDS(!d.html || !strstr(d.html, "<script"), "a web page writes HTML");
    draft_free(&d);
}

// ── A stranger who could be taken for one of many contacts ───────
static u32 roll(int n) { static u32 luck = 7; luck = luck * 1103515245u + 12345u; return (luck >> 16) % (u32)n; }
static void many_known(void) { // held against each of them, one after the other: the first one counts
    static const char *const SITES[] = {"paypal.com", "paypa1.com", "bank.ge", "bank.com.ge", "arnazon.com", "amazon.com", "xn--pypal-4ve.com", "post.example", "Post.example", "studio.co.uk", "a.ge", ""},
        *const NAMES[] = {"Nino Beridze", "nino beridze", "Ana", "", "Bank"}, *const HOSTS[] = {"mail.paypal.com.evil.test", "bank.com.ge.x.test", "paypal.co", "bamk.ge", "studio.co.uk", "mail.studio.co.uk", "post.example", "poet.example", "news.arnazon.com"};
    int other = 0, found = 0;
    for (int round = 0; round < 25; round++) {
        for (int i = 0; i < 12; i++) {
            char mail[80];
            snprintf(mail, sizeof mail, "%c%u@%s%s", roll(2) ? 'a' : 'b', roll(50), roll(4) ? "" : "mail.", SITES[roll(COUNT(SITES))]);
            Contact c = {.name = (char *)NAMES[roll(COUNT(NAMES))]};
            Field f = {(char *)"work", mail};
            if (roll(8)) c.emails.v = &f, c.emails.n = 1;
            contact_save(&c);
        }
        if (round % 5 == 4) for (int i = 0; i < 20; i++) contact_delete(contact_at((int)roll(contact_count()))->id);
        for (int t = 0; t < 40; t++) {
            char mail[100], site[256], its[256];
            snprintf(mail, sizeof mail, "x@%s", roll(2) ? HOSTS[roll(COUNT(HOSTS))] : SITES[roll(COUNT(SITES))]);
            const Addr from = {(char *)NAMES[roll(COUNT(NAMES))], mail};
            site_of(domain_of(mail), site, sizeof site);
            const Contact *like = NULL;
            bool named = false, by_name = false;
            for (int i = 0; i < contact_count() && !like; i++) {
                const Contact *c = contact_at(i);
                if (!c->emails.n) continue;
                site_of(domain_of(c->emails.v[0].value), its, sizeof its);
                if (*from.name && str_ieq(c->name, from.name) && !str_ieq(its, site)) like = c, named = true;
                else if (imitates(site, its) || in_front(domain_of(mail), its)) like = c;
            }
            other += taken_for(&from, site, &by_name) != like || by_name != named;
            found += like != NULL;
        }
    }
    HOLDS(!other && found > 100 && found < 1000, "who is like one of many contacts is not the one that is found first when all are asked");
}

int main(void) {
    char env[200];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    unsetenv("WAYLAND_DISPLAY");
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop_init();
    if (!plat_init(true)) return 1;
    font_init();
    settings_load();
    mail_init(true);
    app.demo = true;
    inbox = box_role(account_at(0)->id, ROLE_INBOX)->id;
    links();
    quoting();
    results();
    pretenders();
    hidden_lies();
    many_pictures();
    hollow();
    remote_pictures();
    receipts();
    passphrases();
    places();
    subjects();
    signatures();
    files();
    programs();
    long_names();
    long_addresses();
    mailto();
    many_known();
    mail_shutdown();
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) puts("could not clean up");
    return review_end() || jumps;
}
