// Who writes to Mariam, who draws letters and builds machines in Tbilisi.
#include "mail/demo.h"
#include <time.h>

const Who ME = {"Mariam Kobalia", "mariam@kobalia.example"}, WORK = {"Mariam Kobalia", "mariam@kvali.example"};
static const Who NINO = {"Nino Beridze", "nino.beridze@post.example"}, MAMA = {"თამარ კობალია", "tamar.kobalia@post.example"},
    GIORGI = {"Giorgi Abashidze", "giorgi@abashidze.example"}, LUCA = {"Luca Moretti", "luca.moretti@post.example"}, JONAS = {"Jonas Lindqvist", "jonas@lindqvist.example"},
    TOMASZ = {"Tomasz Wiśniewski", "tomasz@oficyna.example"}, YUKI = {"田中 由紀", "yuki@washi-tanaka.example"}, OLENA = {"Олена Шевчук", "olena.shevchuk@post.example"},
    INES = {"Inês Carvalho", "ines@carvalho.example"}, PRIYA = {"Priya Raghavan", "priya@letters-tools.example"}, HANNAH = {"Hannah Weber", "hannah.weber@post.example"},
    ZURA = {"Zurab Kobalia", "zurab.kobalia@post.example"}, SOPHO = {"Sopho Kiknadze", "sopho.kiknadze@post.example"}, OTAR = {"Otar Gelashvili", "otar.g@post.example"};

// ── Putting letters together ────────────────────────────────────
static Arena words;
static struct { int account, box, thread, count; char *subject; Who other; bool plain, quote, services; Email *open, *last; } C;

const char *T(const char *fmt, ...) {
    char t[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    return arena_strndup(&words, t, strlen(t));
}
static struct tm day_tm(int days) {
    time_t t = (time_t)demo_day(days, 12, 0);
    struct tm tm;
    localtime_r(&t, &tm);
    return tm;
}
const char *day_en(int days) {
    static const char *const D[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char *const M[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    struct tm t = day_tm(days);
    return T("%s %d %s", D[t.tm_wday], t.tm_mday, M[t.tm_mon]);
}
const char *day_ka(int days) {
    static const char *const D[] = {"კვირას", "ორშაბათს", "სამშაბათს", "ოთხშაბათს", "ხუთშაბათს", "პარასკევს", "შაბათს"};
    static const char *const M[] = {"იანვარს", "თებერვალს", "მარტს", "აპრილს", "მაისს", "ივნისს", "ივლისს", "აგვისტოს", "სექტემბერს", "ოქტომბერს", "ნოემბერს", "დეკემბერს"};
    struct tm t = day_tm(days);
    return T("%s, %d %s", D[t.tm_wday], t.tm_mday, M[t.tm_mon]);
}
int workday(int days) {
    int w = day_tm(days).tm_wday;
    return days + (w == 6 ? 2 : w == 0 ? 1 : 0);
}
// Today's letters. Early in the day there is not room for all of them since midnight: they move closer together, so
// that they are today's and stand in the same order at any hour
i64 ago(int minutes) {
    i64 now = clock_now(), back = minutes * 60 + minutes * 7 % 60, day = TODAY * 60, gone = CLAMP(now - (demo_day(0, 0, 0) / 60 * 60), 40, day);
    return now - back * gone / day;
}

static int box_by(int account, const char *name) {
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->account == account && str_eq(m.box[i]->name, name)) return i;
    return box_role(account, ROLE_INBOX)->id;
}
static void escape(Buf *b, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (s[i] == '<') buf_str(b, "&lt;"); else if (s[i] == '>') buf_str(b, "&gt;"); else if (s[i] == '&') buf_str(b, "&amp;"); else buf_ch(b, s[i]);
}
static void linked(Buf *b, const char *s, size_t n) { // addresses become links
    for (const char *end = s + n; s < end;) {
        const char *l = memmem(s, (size_t)(end - s), "https://", 8);
        if (!l) { escape(b, s, (size_t)(end - s)); return; }
        size_t k = strcspn(l, " \n)>,");
        while (k && l[k - 1] == '.') k--;
        escape(b, s, (size_t)(l - s));
        buf_fmt(b, "<a href=\"%.*s\">%.*s</a>", (int)k, l, (int)k, l);
        s = l + k;
    }
}
static void paragraphs(Buf *b, const char *s) {
    while (*s) {
        while (*s == '\n') s++;
        const char *end = strstr(s, "\n\n");
        if (!end) end = s + strlen(s);
        while (end > s && end[-1] == '\n') end--;
        if (end == s) break;
        bool list = str_starts(s, "- ");
        buf_str(b, list ? "<ul>" : "<p>");
        while (s < end) {
            const char *nl = memchr(s, '\n', (size_t)(end - s));
            if (!nl) nl = end;
            if (list) { buf_str(b, "<li>"); s += 2; }
            linked(b, s, (size_t)(nl - s));
            if (list) buf_str(b, "</li>"); else if (nl < end) buf_str(b, "<br>\n");
            s = nl + (nl < end);
        }
        buf_str(b, list ? "</ul>\n" : "</p>\n");
    }
}
static void said(char out[160], const Email *e) {
    time_t t = (time_t)e->date;
    struct tm tm;
    char when[64];
    localtime_r(&t, &tm);
    strftime(when, sizeof when, "%d.%m.%Y, %H:%M", &tm);
    snprintf(out, 160, "On %s, %s wrote:", when, e->from.v[0].name);
}
static void finish(void) {
    Email *e = C.open;
    C.open = NULL;
    if (!e) return;
    e->size += 1800 + (e->html ? strlen(e->html) : 0) + (e->text ? strlen(e->text) : 0);
    for (int i = 0; i < e->files.n; i++) e->size += e->files.v[i].size * 4 / 3;
    demo_head(e, NULL);
    model_email_ready(e, false);
}
void conv_end(void) {
    finish();
    free(C.subject);
    C.subject = NULL;
    C.last = NULL;
}
void conv(int account, const char *box, const char *subject) {
    conv_end();
    C.account = account; C.box = box_by(account, box); C.thread = 0; C.count = 0; C.plain = false; C.quote = true; C.other = (Who){0};
    C.subject = xstrdup(subject);
}
static Email *begin(Who from, i64 date) {
    static int n;
    char jid[32];
    finish();
    snprintf(jid, sizeof jid, "demo-%04d", ++n);
    Email *e = email_new(C.account, jid, NULL), *last = C.last;
    if (C.thread) email_thread(e, C.thread); else C.thread = e->thread;
    bool mine = is_mine(from.email);
    Who me = C.account == 1 ? ME : WORK;
    if (!mine) C.other = from;
    addr_push(&e->from, from.name, from.email);
    if (mine && C.other.email) addr_push(&e->to, C.other.name, C.other.email);
    if (!mine) addr_push(&e->to, me.name, me.email);
    vec_push(&e->boxes, mine ? box_role(C.account, ROLE_SENT)->id : C.box);
    Buf s = {0};
    buf_fmt(&s, "%s%s", C.count++ && !C.services ? "Re: " : "", C.subject);
    e->subject = s.p;
    e->date = e->sent = date;
    e->flags = F_SEEN;
    e->body = BODY_READY;
    if (!mine) e->spf = e->dkim = e->dmarc = 1;
    if (last) {
        set_str(&e->in_reply_to, last->message_id);
        Buf r = {0};
        buf_fmt(&r, "%s%s%s", last->references ? last->references : "", last->references ? " " : "", last->message_id);
        e->references = r.p;
        if (mine && !is_mine(last->from.v[0].email)) last->flags |= F_ANSWERED, m.hot[last->id].flags |= F_ANSWERED;
    }
    Buf id = {0};
    buf_fmt(&id, "%s.%llx%s", jid, (unsigned long long)date, strrchr(from.email, '@'));
    e->message_id = id.p;
    C.open = C.last = e;
    return e;
}
static char *first_words(const char *text) {
    Buf p = {0};
    buf_str(&p, "");
    bool space = true;
    for (const char *s = text; *s && p.n < 220; s++) {
        bool sp = *s == ' ' || *s == '\n';
        if (!sp || !space) buf_ch(&p, sp ? ' ' : *s);
        space = sp;
    }
    while (p.n && ((u8)p.p[p.n - 1] & 0xC0) == 0x80) p.p[--p.n] = 0;
    if (p.n && (u8)p.p[p.n - 1] >= 0xC0) p.p[--p.n] = 0;
    return p.p;
}
Email *mail(Who from, i64 date, const char *text) {
    const Email *last = C.last;
    char head[160] = "";
    if (last && C.quote) said(head, last);
    Email *e = begin(from, date);
    Buf b = {0};
    e->preview = first_words(text);
    if (C.plain) {
        buf_fmt(&b, "%s\n", text);
        if (*head) {
            buf_fmt(&b, "\n%s\n", head);
            Buf old = {0};
            buf_str(&old, last->text ? last->text : last->preview);
            for (char *s = strtok(old.p, ""); s && *s;) {
                char *nl = strchr(s, '\n');
                size_t n = nl ? (size_t)(nl - s) : strlen(s);
                buf_fmt(&b, "%s%.*s\n", *s == '>' ? ">" : n ? "> " : ">", (int)n, s);
                s += n + (nl != NULL);
            }
            buf_free(&old);
        }
        e->text = b.p;
    } else {
        paragraphs(&b, text);
        if (*head) {
            buf_fmt(&b, "<div class=\"quote\">\n<p>%s</p>\n<blockquote type=\"cite\">\n", head);
            if (last->html) buf_str(&b, last->html); else paragraphs(&b, last->text);
            buf_str(&b, "</blockquote>\n</div>\n");
        }
        e->html = b.p;
    }
    C.quote = true;
    return e;
}
Email *page(Who from, i64 date, char *html, const char *preview) {
    C.services = *C.subject != '['; // machines do not answer, except those that carry the words of people
    Email *e = begin(from, date);
    C.services = false;
    e->html = html;
    e->preview = xstrdup(preview);
    return e;
}
void unread(void) { C.open->flags &= ~(u32)F_SEEN; }
void plain(void) { C.plain = true; }
void no_quote(void) { C.quote = false; }
void to(Who w) { C.other = w; if (C.open) addr_push(&C.open->to, w.name, w.email); }
void cc(Who w) { addr_push(&C.open->cc, w.name, w.email); }
void label(const char *name) { for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, name)) vec_push(&C.open->labels, label_at(i)->id); }
void mark(u32 flags) { C.open->flags |= flags; }
void into(const char *box) { C.open->boxes.v[0] = box_by(C.account, box); }
static void file(const char *name, const char *type, const char *cid, u64 size, char id[64]) {
    Email *e = C.open;
    char part[8];
    snprintf(id, 64, "%s-file-%d", e->jid, e->files.n + 1);
    snprintf(part, sizeof part, "%d", e->files.n + 2);
    vec_push(&e->files, ((Attachment){xstrdup(part), xstrdup(id), xstrdup(name), xstrdup(type), cid ? xstrdup(cid) : NULL, size, cid != NULL}));
    if (!cid) e->flags |= F_ATTACH;
}
void attach(const char *name, const char *type, MakeFn fn, int arg, u64 size) { char id[64]; file(name, type, NULL, size, id); (str_starts(type, "image/") || str_ends(name, ".zip") ? demo_blob_paint : demo_blob_add)(id, fn, arg); }
void attach_text(const char *name, const char *type, const char *text) { char id[64]; file(name, type, NULL, strlen(text), id); demo_blob_put(id, text, strlen(text)); }
void inline_picture(const char *cid, MakeFn fn, int arg, u64 size, int w, int h) { char id[64], name[80]; snprintf(name, sizeof name, "%s.png", cid); file(name, "image/png", cid, size, id); demo_blob_paint(id, fn, arg); demo_blob_sized(id, w, h); }
void newsletter(const char *list_id) {
    Email *e = C.open;
    const char *host = strrchr(e->from.v[0].email, '@') + 1;
    Buf u = {0};
    buf_fmt(&u, "<mailto:leave@%s?subject=unsubscribe>, <https://%s/leave/8f3a>", host, host);
    e->list_unsub = u.p;
    e->list_unsub_post = xstrdup("List-Unsubscribe=One-Click");
    e->list_id = xstrdup(list_id);
}
void forged(void) { C.open->spf = C.open->dkim = C.open->dmarc = 2; }

// ── Files that come with them ───────────────────────────────────
static void make_photo(int which, Buf *out) { art_photo(which, out); }
static void make_estimate(int arg, Buf *out) {
    (void)arg;
    static const char *const ROWS[] = {"Item\tUnit\tCount\tGEL each\tGEL", "Ash boards, 28 mm\tm2\t6.5\t120\t780", "Oak dowels\tpiece\t48\t1.5\t72", "Oil and wax\ttin\t2\t45\t90",
        "Wall anchors\tset\t1\t38\t38", "Work\tday\t4\t180\t720", "Transport\ttrip\t1\t60\t60", "Sum\t\t\t\t1760"};
    art_sheet(ROWS, COUNT(ROWS), out);
}
static void make_fonts(int arg, Buf *out) {
    (void)arg;
    static const char *const NAME[] = {"README.txt", "notes/ink-traps.txt", "notes/spacing.csv"};
    static const char *const TEXT[] = {
        "Trap tests, third round\n\nOpen the specimen at 6, 8 and 11 points and squint.\nIf a corner glows, the trap is too shallow. If it looks bitten, too deep.\n",
        "Glyph   depth   width\nx       18      9\nk       22      11\nw       26      9\nა       14      8\nხ       24      12\nჯ       27      12\n",
        "left,right,units\nა,ბ,12\nო,ვ,-8\nხ,ა,4\nჯ,ი,-6\n"};
    Buf f[3] = {0};
    for (int i = 0; i < 3; i++) buf_str(&f[i], TEXT[i]);
    art_zip(NAME, f, 3, out);
    for (int i = 0; i < 3; i++) buf_free(&f[i]);
}
static void make_route(int arg, Buf *out) {
    (void)arg;
    static const char *const LINE[] = {"# Day one\tZugdidi to Khaishi", "82 km, 1240 m up\tasphalt", "Sleep: guest house by the bridge\tbooked", "---", "# Day two\tKhaishi to Mestia",
        "67 km, 1610 m up\tasphalt, two tunnels", "Lights on. Really\t", "---", "# Day three\tMestia to Ushguli", "46 km, 1150 m up\tgravel", "Carry water for the last climb\t", "---",
        "# Day four\tUshguli, no riding", "Bread, cheese, towers\t"};
    art_pdf("Svaneti, four days", LINE, COUNT(LINE), out);
}

// ── The letters ─────────────────────────────────────────────────
static void nino(void) {
    conv(1, "Inbox", "The ხ problem");
    mail(NINO, demo_day(-9, 21, 14),
         "I have looked at your ხ for an hour now and I think I know what is wrong with it. It is polite.\n\n"
         "Every other letter in the alphabet leans on its neighbour a little. The ა rolls into things, the ვ pushes. Yours stands there with its hands folded, waiting to be asked. "
         "In my grandmother's recipe book the ხ looks like somebody jumping over a puddle.\n\n"
         "I am attaching nothing because the book is in Kutaisi and grandmother does not let it travel. But I drew one from memory on the back of a pharmacy receipt and it was better than all twelve of yours. Sorry!");
    mark(F_STAR);
    mail(ME, demo_day(-9, 22, 3),
         "Polite! That is the worst thing anybody has said about my work, and a client once called it \"fine\".\n\n"
         "You are right though. I drew it from the outside: correct width, correct weight, no reason to exist. Tomorrow I will throw it away and write it a hundred times with a brush first.\n\n"
         "Send me the pharmacy receipt.");
    mail(NINO, demo_day(-7, 9, 41),
         "The receipt has gone to the great recycling in the sky, but I asked grandmother on the phone and she said: \"it starts low, like you do when you want to jump\".\n\n"
         "She also asked if you are eating.");
    mail(ME, demo_day(-6, 23, 52),
         "A hundred and forty of them. My wrist is finished, the kitchen table is black, and number 87 jumps.\n\n"
         "It starts low! The whole thing was in the first two centimetres. Once the stroke begins under the line it has to hurry to arrive in time, and that hurry is the letter.\n\n"
         "Tell her I had khachapuri. Tell her twice.");
    mail(NINO, demo_day(-1, 20, 37),
         "I showed 87 to three people without saying anything. Two of them said \"ხ\". The third one said \"oh, somebody is late\", and that is the review I would print on the poster.\n\n"
         "Now please do the ჯ. It has the opposite illness: it never stops talking.");
    mail(NINO, ago(24),
         "Me again, before dinner. Grandmother has agreed to bring THE BOOK on the bus. She will be at the station at six, it will be wrapped in two towels, and we may look at it for one evening under supervision.\n\n"
         "So tonight, eight o'clock, my place:\n\n"
         "- you bring the good pencil and the loupe\n- I make the soup\n- nobody brings walnuts\n\n"
         "The bell still does not work. Throw something small at the window. Not like last time.\n\nN.");
    unread();
    mark(F_IMPORTANT);

    conv(1, "Archive", "From the night train");
    mail(NINO, demo_day(-41, 7, 20),
         "Dear Mariam,\n\n"
         "the train to Zugdidi leaves Tbilisi in the evening and spends the night making up its mind. I have the upper bunk. Below me is a man who carries a rooster in a bag with a window in it, and the rooster has a ticket. I saw the ticket.\n\n"
         "Around two we stopped in a field for no reason at all. No station, no lamp. Everybody woke up because of the quiet. The man with the rooster went to the window and said, to nobody, \"they are letting the fog go first\", and I thought: this is why one should never fly.\n\n"
         "I have drawn eleven pages. Most of them are the rooster.\n\nI will be back on Sunday. Water my basil, it likes to be spoken to in Russian, I do not know why.\n\nNino");
    mark(F_STAR);
    mail(ME, demo_day(-41, 9, 5), "I read this on the metro and missed my stop.\n\nThe basil is well. We have been discussing Chekhov. Bring me the page where the fog goes first.");

    conv(1, "Archive", "Can I borrow the big scanner");
    mail(NINO, demo_day(-63, 15, 10), "Only for an afternoon! Forty drawings, A3, for the children's book. The one at the copy shop makes everything look as if it had been left in the rain.");
    mail(ME, demo_day(-63, 15, 32), "Of course. It lives under my bed. Bring somebody strong, or bring Giorgi.");
    mail(NINO, demo_day(-62, 11, 2), "Brought Giorgi. He carried it up three floors and then asked what it was.");
}
static void family(void) {
    conv(1, "Inbox", "კვირის სადილი");
    mail(MAMA, demo_day(-2, 12, 25),
         T("მარიამ, გამარჯობა!\n\nკვირას სადილზე გელოდებით, ორ საათზე. მამა ხინკალს აკეთებს და ამბობს, რომ წელს პირველად გამოუვიდა ცხრამეტი ნაოჭი. ვერ დავარწმუნე, რომ ნაოჭებს არავინ ითვლის.\n\n"
           "ნინოც წამოიყვანე, თუ სცალია. ნიგვზიანს ცალკე დავდგამ, მახსოვს.\n\nდედა"));
    label("Family");
    mail(ME, demo_day(-2, 13, 2), "დედა, რა თქმა უნდა მოვალ! ნინოსაც ვეტყვი.\n\nმამას უთხარი, რომ მე ვითვლი. ღვინოს მე მოვიტან, ბიძია ზურამ გამომიგზავნა.");
    mail(MAMA, ago(132),
         T("კარგი, შვილო. კიდევ ერთი რამე: %s ოპერაში ხომ მოდიხარ? ბილეთები მაცივარზეა მიმაგრებული, რომ არ დამეკარგოს.\n\n"
           "თბილად ჩაიცვი, მთაწმინდაზე უკვე თოვს. და გთხოვ, იმ მწვანე ქურთუკით ნუ მოხვალ.\n\nგკოცნი,\nდედა", day_ka(2)));
    unread();
    label("Family");

    conv(1, "Archive", "ღვინო მზადაა");
    mail(ZURA, demo_day(-34, 18, 40),
         "მარიამ, ბიძიკო,\n\nქვევრი გავხსენით. წლევანდელი საფერავი ისეთია, რომ მეზობელმა ორჯერ მოითხოვა სინჯი და მესამედ თავისი დოქით მოვიდა.\n\n"
         "ათ ლიტრს გიგზავნი გიგას მანქანით. ბოთლებს ნუ გააღებ ერთი კვირა, გზაში დაიღალა. მერე კი დალიეთ და გვახსენეთ.\n\nზურა");
    label("Family");
    mail(ME, demo_day(-34, 20, 11), "ბიძია ზურა, უღრმესი მადლობა!\n\nერთი კვირა დავიცდი, პირობას ვდებ. ეტიკეტს მე დაგიხატავთ, ოღონდ მითხარით, ქვევრზე რა წერია.");
    mail(ZURA, demo_day(-33, 8, 15), "ქვევრზე წერია: „ნუ იჩქარებ“. პაპაშენის ხელია.\n\nეტიკეტზეც ეგ დაწერე.");
    mark(F_STAR);
}
static void house(void) {
    conv(1, "Inbox", "Bookshelf");
    mail(ME, demo_day(-16, 10, 20),
         "Hello Giorgi,\n\nI need a shelf for the long wall, floor to almost ceiling. About 2.80 wide and 2.35 high, for books that are heavier than they look. The floor is not straight, nothing here is.\n\n"
         "Could you come and have a look?\n\nMariam");
    addrs_free(&C.open->to), C.open->to = (Addrs){0}; // written before he ever wrote to us
    to(GIORGI);
    mail(GIORGI, demo_day(-15, 19, 3), "Hello. I know that wall. It is 4 cm lower on the window side.\n\nAsh, not oak. Oak would shout. Drawing comes tomorrow.\n\nGiorgi");
    mail(GIORGI, demo_day(-14, 17, 46),
         "Drawing and prices.\n\nThree fields, the middle one a little wider, because the eye wants it. The foot takes up the crooked floor, you will not see it. If the books get more, we add a field on the left, I leave the dowel holes for it.");
    into("House");
    attach("shelf drawing.png", "image/png", make_photo, 5, 18391);
    attach("shelf prices.xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", make_estimate, 0, 3800);
    mail(ME, demo_day(-14, 18, 30), "It is beautiful and I will not argue about a single tetri.\n\nCan the lowest shelf be 38 high? The atlases.");
    mail(GIORGI, ago(200),
         "38 is good.\n\nI come tomorrow at nine to measure once more. Please take the pictures off the wall and the cat off the radiator, last time she went home in my tool bag.\n\nGiorgi");
    unread();
    label("Waiting for");

    conv(1, "House", "Water off on Thursday");
    mail(SOPHO, demo_day(-5, 8, 12), "Dear neighbours,\n\nthe water will be off on Thursday from ten to four. They are changing the pipe that has been singing since spring.\n\nFill your kettles!\n\nSopho, second floor");
    cc(OTAR); cc(NINO);
    mail(OTAR, demo_day(-5, 9, 30), "Which Thursday?\n\nOtar");
    cc(ME);
    no_quote();
    mail(SOPHO, demo_day(-5, 9, 34), "This one, Otar.");
    no_quote();
    mail(OTAR, demo_day(-5, 21, 58), "I liked the singing.\n\nOtar");

    conv(1, "Archive", "Colour of the gate");
    mail(OTAR, demo_day(-22, 10, 0), "I propose green.");
    mark(F_MUTED);
    mail(SOPHO, demo_day(-22, 10, 20), "It is green now, Otar.");
    mark(F_MUTED);
    mail(OTAR, demo_day(-22, 10, 45), "Then we agree.");
    mark(F_MUTED);
}
static void travel(void) {
    conv(1, "Svaneti by bike", "Svaneti by bike, in June?");
    mail(LUCA, demo_day(-52, 13, 5),
         "Ciao Mariam!\n\nI have looked at the map for so long that my coffee has gone cold twice. Zugdidi, Mestia, Ushguli. Four days, three of them uphill. Tell me honestly: is the road after Mestia a road?\n\nLuca");
    mail(ME, demo_day(-52, 21, 40),
         "It is a road in the way that a sketch is a drawing. All the lines are there.\n\nJune is right: the snow has gone from the pass and the cows have not yet taken over. Bring wide tyres and a sense of humour.");
    mail(LUCA, demo_day(-50, 8, 55), "Tyres bought. Sense of humour comes with me, it is the only thing I never pack too much of.\n\nI made a plan with distances. Nino says she will come if somebody else carries the stove.");
    attach("svaneti-four-days.pdf", "application/pdf", make_route, 0, 2190);
    mail(ME, demo_day(-49, 19, 12), "I will carry the stove. Nino carries the coffee, so nobody can leave her behind.");
    mail(LUCA, demo_day(-1, 16, 28),
         "Somebody sent me this and I have made it the background of everything I own. It is the view from the third night, no?\n\n"
         "I have booked the train to Batumi and I am running up the stairs at work, all nine floors. My colleagues think I am in love.\n\nLuca");
    into("Inbox");
    attach("the view.png", "image/png", make_photo, 0, 26123);
    label("Travel");

    conv(1, "Inbox", "Lisbon: a walk among old signs");
    mail(INES, demo_day(-12, 11, 33),
         "Olá Mariam,\n\nJonas says you are coming to Lisbon and that you collect letters from walls. I have been photographing the shop signs of Chiado before they disappear, about one a month now.\n\n"
         "If you have a morning, I will show you my eleven favourites and the café where the menu is still painted by hand, by a man who cannot spell and does not want to.\n\nInês");
    mail(ME, demo_day(-12, 17, 8), T("Dear Inês,\n\nthere is nothing I would rather do. I land on %s and have the whole %s free. I will bring you a wooden letter from Tbilisi in exchange. Which one would you like?", day_en(9), day_en(11)));
    mail(INES, demo_day(-3, 10, 17), T("An ო, please, because it looks like a hug.\n\n%s at ten, Largo do Carmo, by the fountain. I am the one with the ladder.\n\nThis is what the sea did yesterday, so that you know what you are getting into.", day_en(11)));
    attach("atlantic.png", "image/png", make_photo, 2, 28278);
    label("Travel");
    mark(F_STAR);

    conv(1, "Archive", "Your old bicycle is still in my cellar");
    mail(HANNAH, demo_day(-27, 20, 44),
         "Liebe Mariam,\n\nI went down for the Christmas things and there it was, your terrible orange bicycle, leaning against the potatoes as if you had left it there last night and not four years ago.\n\n"
         "The landlord wants the cellar empty by spring. I could sell it, but honestly, I think the bell alone is a danger to the public.\n\nCome and ride it one last time?\n\nHannah");
    mail(ME, demo_day(-26, 9, 15), "Hannah!!\n\nThat bicycle has a name and she can hear you.\n\nGive her to somebody who is learning to fall. And keep the bell, it is the only one in Berlin in G sharp.");
}
static void letters(void) {
    conv(1, "Mkhedruli revival", "Ink traps, and a zip full of opinions");
    plain();
    mail(JONAS, demo_day(-19, 14, 2),
         "Hej Mariam,\n\nyour caption size fills up at the joins. Not badly, but at 6 pt the ჯ\nbecomes a small black bean.\n\nTwo ways out:\n\n1. Open the counters and accept that it looks a bit surprised.\n2. Cut traps, 24 units deep, and let the ink do the drawing.\n\n"
         "I would do 2. My notes are in the zip, including the ones where I was\nwrong. Those are the useful ones.\n\nHälsningar\nJonas\n\n-- \nLindqvist Type\nhttps://lindqvist.example");
    attach("trap-tests.zip", "application/zip", make_fonts, 0, 890);
    mail(ME, demo_day(-18, 10, 26), "I went with 2 and it feels like cheating. The corners look like a mouse\nhas been at them and the text looks perfect.\n\nWhy does nobody tell you this in school?\n\nMariam");
    mail(JONAS, demo_day(-18, 10, 58), "They do. But they say it with slides.\n\nLunch online next week? I want to talk about the spacing of ო before it\nhaunts both of us.\n\nJonas");

    conv(1, "Inbox", "Proofs from Kraków");
    mail(TOMASZ, demo_day(-13, 16, 20),
         "Dear Mariam,\n\nthe wood arrived in one piece and smells wonderful. We locked up your six letters this morning. My father, who has printed for fifty-one years and says one sentence a day, looked at the ძ and said: \"This one knows something.\"\n\n"
         "I will pull proofs on three papers. What do you prefer to see first: too much ink or too little?\n\nTomasz\nOficyna Wiśniewski");
    into("Letterpress");
    attach("the forme.png", "image/png", make_photo, 3, 28316);
    mail(ME, demo_day(-13, 18, 1), "Too little, always. One can add ink, one cannot add silence.\n\nPlease tell your father that I will put his sentence on the wall.");
    mail(TOMASZ, demo_day(-1, 11, 9),
         "The proofs are on their way to you, flat, between two boards, marked \"do not bend, do not sit\".\n\nI have written down what we did, so that we can do it again. The red is 60 parts warm, 40 parts cold, and one tear.\n\nTomasz");
    attach_text("proof notes.txt", "text/plain",
                "Proof notes, forme no. 6\n\nPaper A  cotton, 300 g   pressure 2.1   ink: thin      best for small sizes\nPaper B  washi, 80 g     pressure 1.4   ink: thin      lovely, shows the grain\nPaper C  board, 450 g    pressure 2.6   ink: medium    the poster\n\n"
                "Red: warm 60, cold 40\nBlue: straight from the tin\n\nThe small caps hold at 6 pt.\nThe o sits a hair low in line two. Check the block, not the type.\n");
    unread();

    conv(1, "Archive", "Samples of paper, winter making");
    mail(YUKI, demo_day(-29, 4, 12),
         "Dear Mariam-san,\n\nit has become cold in Mino, so the paper has become good. We make the best sheets in the weeks when nobody wants to put the hands into the water.\n\n"
         "I send you five sheets of the 80 gram and two of a heavier one that has no name yet. Please hold them against a window in the morning. In the evening they are a different paper.\n\n田中 由紀");
    label("Waiting for");
    mail(ME, demo_day(-28, 9, 30), "Dear Yuki-san,\n\nthey came today. I held them against the window and forgot that I had guests.\n\nMay I propose a name for the heavy one? \"Second snow\".\n\nMariam");
    mail(YUKI, demo_day(-22, 4, 40), "Dear Mariam-san,\n\nmy mother says yes. It is written in the book now.\n\n由紀");
    mark(F_STAR);

    conv(1, "Archive", "Переклад для зразка шрифту");
    mail(OLENA, demo_day(-24, 12, 50),
         "Привіт, Маріам!\n\nНадсилаю три варіанти панграми для зразка. Мій улюблений другий, бо в ньому є бурундук, а бурундук завжди на користь.\n\n"
         "- Щастям б'єш жук їх глицю в фон й ґедзь пріч.\n- Гей, хлопці, не вспію: на ґанку ваша файна їжа знищується бурундучком.\n- Жебракують філософи при ґанку церкви в Гадячі, ще й шатро їхнє п'яне знаємо.\n\n"
         "And in English, so that you can show it to the printer: in the second one a chipmunk on the porch is destroying your good food, and somebody will be late because of it.\n\nОлена");
    mail(ME, demo_day(-24, 15, 5), "Олено, дякую!\n\nThe chipmunk it is. I have set it at 96 points and it looks like it owns the porch.");

    conv(1, "Inbox", "Letters & Tools: would you give a talk?");
    mail(PRIYA, demo_day(-8, 9, 12),
         "Dear Mariam,\n\nI look after the programme of Letters & Tools, a small conference for people who make letters with machines and machines with letters. Three hundred seats, one stage, good soup.\n\n"
         "We would love to hear about the loom table and the Georgian type, and especially about how one ruins the other's deadlines.\n\nThe talk would be 25 minutes. We pay the journey, the hotel and a fee, and we answer mail.\n\nWarmly\nPriya Raghavan");
    mail(ME, demo_day(-7, 18, 22), "Dear Priya,\n\nyes, with pleasure. My title for now is \"Two hands, one drawer\". I will send an abstract by the end of the week.\n\nIs the soup negotiable?\n\nMariam");
    mail(PRIYA, demo_day(-2, 15, 48),
         "The title stays exactly as it is, and the soup is the only thing that is not negotiable.\n\nCould you confirm two things, so that I can print the programme?\n\n- the spelling of your name, in both scripts\n- whether you need a table on stage that can be drilled into\n\nPriya");
    mark(F_MDN_ASKED);
    label("Waiting for");
    unread();
}
static void small_things(void) { // what lies in the other mailboxes
    static const Who METER = {"Metekhi Energy", "readings@metekhi-energy.example"}, LEVAN = {"Levan Chelidze", "levan.chelidze@post.example"}, PASS = {"Civic Service Hall", "noreply@civic-hall.example"},
        GYM = {"Boulder Hall Didube", "hello@boulderhall.example"};
    conv(1, "Snoozed", "Please read your meter");
    mail(METER, demo_day(-3, 8, 0), "Dear customer,\n\nplease send us the number on your meter by the end of the month. It is the box in the hall that hums.\n\nIf we do not hear from you, we will guess, and we guess high.\n\nMetekhi Energy");
    C.open->snooze_until = demo_day(1, 9, 0);
    conv(1, "Snoozed", "Two spare tickets");
    mail(LEVAN, demo_day(-2, 22, 31), "The quartet plays on Friday week and I have two tickets that need a home. Row four, a little to the left, where you can see the hands.\n\nTell me by the weekend?\n\nLevan");
    C.open->snooze_until = demo_day(3, 18, 0);
    conv(1, "Snoozed", "Your passport expires in five months");
    mail(PASS, demo_day(-10, 7, 0), "Dear Mariam Kobalia,\n\nyour passport expires in five months. Several countries ask for six. You can order a new one online or at any Civic Service Hall. The photo may smile, slightly.");
    C.open->snooze_until = demo_day(14, 9, 0);
    label("Travel");

    conv(1, "Drafts", "The orange one");
    to(HANNAH);
    mail(ME, ago(260), "Liebe Hannah,\n\nI have been thinking about the bicycle. What if I came in March, for a weekend, and we rode her to the lake and left her there with a ribbon on");
    C.open->boxes.v[0] = box_role(1, ROLE_DRAFTS)->id;
    mark(F_DRAFT);
    conv(1, "Drafts", "");
    mail(ME, demo_day(-6, 0, 47), "Things a ჯ could be:\n\n- a fish hook\n- somebody waving with a full hand\n- a question that found its own answer");
    C.open->boxes.v[0] = box_role(1, ROLE_DRAFTS)->id;
    mark(F_DRAFT);

    static const Who PRIZE = {"INTERNATIONAL WINNER OFFICE", "claims@winner-office.example"}, DEALS = {"SuperSavers", "deals@supersavers.example"}, SEO = {"Kevin, Growth Expert", "kevin@rank-rocket.example"};
    conv(1, "Spam", "CONGRATULATIONS you have been selected!!!");
    mail(PRIZE, demo_day(-1, 3, 33), "Dear Lucky One,\n\nyour email address has won 4,500,000 USD in a lottery you did not enter, which makes it even more special. To release the funds we need only your full name, your bank, and a small fee for the envelope.");
    mark(F_JUNK); unread();
    forged();
    conv(1, "Spam", "Everything must go (again)");
    mail(DEALS, demo_day(-2, 6, 6), "Our final sale has been extended for the fourteenth time. Garden hoses! Phone cases for phones you do not have! 90% off everything, plus shipping.");
    mark(F_JUNK); unread();
    conv(1, "Spam", "Quick question about your website");
    mail(SEO, demo_day(-4, 5, 50), "Hi there,\n\nI was just browsing kobalia.example and noticed that you are not on page 1 for \"letters\". Do you have 15 minutes this week? If not, I will write to you again on Tuesday, Thursday and forever.");
    mark(F_JUNK);

    conv(1, "Trash", "How was your visit?");
    mail(GYM, demo_day(-11, 10, 0), "You climbed with us on Wednesday. On a scale from chalk to cheese, how was it?");
    conv(1, "Trash", "Lunch?");
    mail(LEVAN, demo_day(-17, 11, 40), "Khinkali, one o'clock, the place with the angry waiter?");
    mail(ME, demo_day(-17, 11, 52), "On my way. I like him, he has standards.");
    C.open->boxes.v[0] = box_role(1, ROLE_TRASH)->id;
}
void demo_letters(void) {
    small_things();
    travel();
    letters();
    house();
    family();
    demo_pages();
    nino();
    conv_end();
    arena_free(&words);
}
