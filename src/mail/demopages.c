// The demo's designed letters: tickets, bills, newsletters, machines that
// write; and the studio's mailbox.
#include "mail/demo.h"
#include <time.h>

static char *H(const char *fmt, ...) PRINTF(1, 2);
static char *H(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = xmalloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return s;
}
// The frame most services put around what they say
static char *card(const char *ink, const char *brand, const char *body, const char *foot) {
    return H("<html><body style=\"margin:0;background:#eef1f4\"><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"background:#eef1f4\"><tr><td align=\"center\" style=\"padding:28px 12px\">"
             "<table width=\"560\" cellpadding=\"0\" cellspacing=\"0\" style=\"width:560px;max-width:100%%;background:#ffffff;border-radius:10px;font-family:Helvetica,Arial,sans-serif;color:#1d2733\">"
             "<tr><td style=\"background:%s;color:#ffffff;padding:18px 28px;border-radius:10px 10px 0 0;font-size:18px;font-weight:bold\">%s</td></tr>"
             "<tr><td style=\"padding:26px 28px;font-size:15px;line-height:1.55\">%s</td></tr>"
             "<tr><td style=\"padding:16px 28px 24px;font-size:12px;line-height:1.5;color:#77828e;border-top:1px solid #e4e8ec\">%s</td></tr></table></td></tr></table></body></html>", ink, brand, body, foot);
}
static const char *button(const char *ink, const char *url, const char *text) {
    return T("<table cellpadding=\"0\" cellspacing=\"0\" style=\"margin:20px 0\"><tr><td style=\"background:%s;border-radius:6px\"><a href=\"%s\" style=\"display:inline-block;padding:11px 22px;color:#ffffff;"
             "text-decoration:none;font-weight:bold\">%s</a></td></tr></table>", ink, url, text);
}

// ── Papers ──────────────────────────────────────────────────────
static void make_ticket(int day, Buf *out) {
    const char *line[] = {"# Mariam Kobalia\tBooking K7M2QX", T("Date\t%s", day_en(day)), "---", "# Tbilisi TBS\tLisbon LIS", "Departure 06:40\tArrival 09:10", "Flight KO 214\tAircraft A320neo",
                          "Seat 7A, window\tHold: 23 kg", "---", "Gate closes 20 minutes before departure.\t", "Bring this page or its picture, and a passport that agrees with it.\t", "---",
                          "Fare\t612.00 GEL", "Airport taxes\t148.40 GEL", "# Paid\t760.40 GEL"};
    art_pdf("Kolkheti Air: your ticket", line, COUNT(line), out);
}
static void make_fibre(int arg, Buf *out) {
    (void)arg;
    const char *line[] = {"Kavkaz Fibre\tInvoice KF-20817", "Vake, Tbilisi\tCustomer 40-3316", "---", "# Mariam Kobalia\tLantern Rise 12", "---", "Fibre 500, one month\t55.00 GEL", "Fixed address\t8.00 GEL",
                          "Discount, third year with us\t-6.00 GEL", "---", "# To pay\t57.00 GEL", T("Collected on\t%s", day_en(5))};
    art_pdf("Invoice", line, COUNT(line), out);
}
static void make_opera(int day, Buf *out) {
    const char *line[] = {T("# %s\t19:00", day_en(day)), "Daisi, opera in three acts\tZacharia Paliashvili", "---", "Balcony, row 2\tSeats 14 and 15", "Two people\t90.00 GEL", "---", "Doors open at 18:15. The third bell means it.\t"};
    art_pdf("Two tickets", line, COUNT(line), out);
}
static void make_motor(int arg, Buf *out) {
    (void)arg;
    const char *line[] = {"Motorika Ltd, Rustavi\tQuotation 1184", "---", "Stepper motor NEMA 17, 0.45 Nm, 4 pieces\t188.00 GEL", "Driver with silent mode, 4 pieces\t152.00 GEL", "Soft-close spring, 8 pieces\t36.00 GEL",
                          "---", "# Sum\t376.00 GEL", "Delivery\t6 working days"};
    art_pdf("Quotation", line, COUNT(line), out);
}
static void make_our_invoice(int arg, Buf *out) {
    (void)arg;
    const char *line[] = {"Kvali Studio, Tbilisi\tInvoice 2-0031", "Musee du Fil, Lyon\t", "---", "Loom table: design, second half\t6,400.00 EUR", "Firmware and electronics\t3,850.00 EUR", "Labels in two languages\t900.00 EUR",
                          "---", "# Sum\t11,150.00 EUR", "Payable within 30 days\t"};
    art_pdf("Invoice", line, COUNT(line), out);
}
static void make_cv(int arg, Buf *out) {
    (void)arg;
    const char *line[] = {"salome.gvaramia@post.example\tTbilisi", "---", "# Studies\t", "Industrial design, Academy of Arts\tthird year", "Evening course in electronics\tpassed, one burn", "---", "# Things I made\t",
                          "A lamp that dims when you whisper\twood, brass", "A bus stop bench with a heated end\tprototype", "Forty-one chairs, 1:10\tcardboard", "---", "# Languages\t", "Georgian, English, some French\t"};
    art_pdf("Salome Gvaramia", line, COUNT(line), out);
}
static void make_labels(int arg, Buf *out) {
    (void)arg;
    static const char *const ROWS[] = {"No\tEnglish\tFrench\tState", "1\tPull the thread\tTirez le fil\tfinal", "2\tThe drawer closes by itself\tLe tiroir se ferme tout seul\tfinal", "3\tPlease touch\tMerci de toucher\tfinal",
                                       "4\tWarp and weft\tChaine et trame\tcheck accent", "5\tMade in Tbilisi and Lyon\tFait a Tbilissi et a Lyon\tcheck accent"};
    art_sheet(ROWS, COUNT(ROWS), out);
}
static void make_shop(int which, Buf *out) { art_shop(which, out); }
static void make_photo(int which, Buf *out) { art_photo(which, out); }
static void make_poster_zip(int arg, Buf *out) {
    (void)arg;
    static const char *const NAME[] = {"poster.png", "read me first.txt"};
    static const char TXT[] = "poster.png is the real one.\nIf anybody finds poster-final-FINAL-2.png, please let it rest.\n\nInk: 4 spot colours. Paper: 170 g, uncoated.\n";
    Buf f[2] = {0};
    art_photo(4, &f[0]);
    buf_str(&f[1], TXT);
    art_zip(NAME, f, 2, out);
    buf_free(&f[0]); buf_free(&f[1]);
}

// ── Services ────────────────────────────────────────────────────
static void journey(void) {
    static const Who AIR = {"Kolkheti Air", "tickets@kolkheti-air.example"};
    conv(1, "Inbox", "Your ticket to Lisbon, K7M2QX");
    char *body = H("<p style=\"margin:0 0 18px\">Hello Mariam, you are going to Lisbon.</p>"
        "<table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"border:1px solid #dde3e8;border-radius:8px\"><tr>"
        "<td style=\"padding:18px 20px\"><span style=\"font-size:12px;color:#77828e\">Tbilisi</span><br><span style=\"font-size:32px;font-weight:bold\">TBS</span><br>06:40</td>"
        "<td align=\"center\" style=\"padding:18px 6px;color:#77828e;font-size:13px\">KO 214<br><span style=\"color:#23806b\">&#9473;&#9473;&#9473;&#9473;&#9473;&#9473;&#9473;</span><br>6 h 30 min, direct</td>"
        "<td align=\"right\" style=\"padding:18px 20px\"><span style=\"font-size:12px;color:#77828e\">Lisbon</span><br><span style=\"font-size:32px;font-weight:bold\">LIS</span><br>09:10</td></tr>"
        "<tr><td colspan=\"3\" style=\"border-top:1px dashed #c9d1d8;padding:14px 20px\"><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"font-size:14px\"><tr>"
        "<td><span style=\"color:#77828e;font-size:12px\">Date</span><br><b>%s</b></td><td><span style=\"color:#77828e;font-size:12px\">Seat</span><br><b>7A, window</b></td>"
        "<td align=\"right\"><span style=\"color:#77828e;font-size:12px\">Booking</span><br><b>K7M2QX</b></td></tr></table></td></tr></table>%s"
        "<p>We fly back on <b>%s at 14:15</b>. One bag of 23 kg goes in the hold, one stays with you. Wooden letters are allowed in both.</p>",
        day_en(9), button("#23806b", "https://kolkheti-air.example/booking/K7M2QX", "Choose seats and check in"), day_en(13));
    page(AIR, demo_day(-6, 19, 25), card("#23806b", "Kolkheti Air", body, "Check-in opens 24 hours before departure. Questions? Write to help@kolkheti-air.example, a person will answer."),
         "Hello Mariam, you are going to Lisbon. Flight KO 214, 06:40 from Tbilisi, seat 7A by the window.");
    free(body);
    attach("ticket K7M2QX.pdf", "application/pdf", make_ticket, 9, 1900);
    label("Travel");
    mark(F_STAR);

    static const Who PARAVANI = {"Paravani Parcels", "tracking@paravani.example"};
    static const char *const STEP[] = {"Handed in, Krak&oacute;w", "Sorted, Warsaw", "Customs, Tbilisi", "With the courier", "Delivered"};
    conv(1, "Inbox", "Parcel PV 3088 214 from Oficyna Wiśniewski");
    for (int round = 0; round < 2; round++) {
        int at = round ? 3 : 1;
        Buf steps = {0};
        buf_str(&steps, "<table cellpadding=\"0\" cellspacing=\"0\" style=\"font-size:15px;margin:10px 0\">");
        for (int i = 0; i < 5; i++)
            buf_fmt(&steps, "<tr><td width=\"30\" style=\"padding:7px 0;color:%s;font-size:18px\">%s</td><td style=\"padding:7px 0;color:%s\">%s%s%s</td></tr>", i <= at ? "#b9791f" : "#c3cad1", i <= at ? "&#9679;" : "&#9675;",
                    i <= at ? "#1d2733" : "#8d98a3", i == at ? "<b>" : "", STEP[i], i == at ? "</b>" : "");
        buf_str(&steps, "</table>");
        body = H("<p style=\"margin:0 0 6px;font-size:18px\"><b>%s</b></p><p style=\"margin:0 0 14px;color:#55606b\">%s</p>%s%s", round ? "Your parcel comes today" : "Your parcel is on its way",
                 round ? "Between 13:00 and 16:00. The courier is called Vakho and will ring twice." : "1.4 kg, marked &ldquo;do not bend, do not sit&rdquo;.", steps.p,
                 button("#b9791f", "https://paravani.example/track/PV3088214", round ? "Change the time" : "Follow the parcel"));
        page(PARAVANI, round ? ago(171) : demo_day(-1, 6, 30), card("#b9791f", "Paravani Parcels", body, "Not at home? The parcel waits seven days at the shop on the corner."),
             round ? "Your parcel comes today between 13:00 and 16:00. The courier is called Vakho and will ring twice." : "Your parcel is on its way: 1.4 kg, marked do not bend, do not sit.");
        free(body); buf_free(&steps);
        if (round) unread();
    }
}
static void money(void) {
    static const Who FIBRE = {"Kavkaz Fibre", "billing@kavkaz-fibre.example"}, BANK = {"Bank of Rioni", "noreply@rioni-bank.example"}, HOST = {"Orbeli Hosting", "alerts@orbeli-hosting.example"},
        BOOKS = {"Wardrobe Books", "orders@wardrobe-books.example"}, OPERA = {"Opera and Ballet Theatre", "tickets@tbilisi-opera.example"}, FAKE = {"Bank of Rioni", "security@rioni-bank.account-check.example"};
    conv(1, "Inbox", "Invoice KF-20817, 57.00 GEL");
    char *body = H("<p>Hello Mariam,</p><p>here is your invoice for this month. You do not have to do anything, we collect it on %s.</p>"
        "<table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"font-size:14px;border-collapse:collapse\">"
        "<tr><td style=\"padding:9px 0;border-bottom:1px solid #e4e8ec\">Fibre 500, one month</td><td align=\"right\" style=\"border-bottom:1px solid #e4e8ec\">55.00</td></tr>"
        "<tr><td style=\"padding:9px 0;border-bottom:1px solid #e4e8ec\">Fixed address</td><td align=\"right\" style=\"border-bottom:1px solid #e4e8ec\">8.00</td></tr>"
        "<tr><td style=\"padding:9px 0;border-bottom:1px solid #e4e8ec\">Discount, third year with us</td><td align=\"right\" style=\"border-bottom:1px solid #e4e8ec\">&minus;6.00</td></tr>"
        "<tr><td style=\"padding:12px 0;font-size:17px\"><b>To pay</b></td><td align=\"right\" style=\"font-size:17px\"><b>57.00 GEL</b></td></tr></table>", day_en(5));
    page(FIBRE, demo_day(-3, 7, 45), card("#2c5f93", "Kavkaz Fibre", body, "Kavkaz Fibre LLC, Vake, Tbilisi. The line is down? Call 2 555 010, day and night."), "Here is your invoice for this month: 57.00 GEL. You do not have to do anything, we collect it by itself.");
    free(body);
    attach("invoice-KF-20817.pdf", "application/pdf", make_fibre, 0, 1650);
    label("Money");

    conv(1, "Archive", "Your statement is ready");
    body = H("<p>Dear Mariam Kobalia,</p><p>your statement for last month is ready. For your safety we do not attach it and we never put a link in a letter. Open the app or type our address yourself.</p><p>Bank of Rioni</p>");
    page(BANK, demo_day(-18, 8, 10), card("#20304a", "Bank of Rioni", body, "We will never ask for your password, your card number or a code, not in a letter and not on the phone."), "Your statement for last month is ready. For your safety we never put a link in a letter.");
    free(body);
    label("Money");

    conv(1, "Inbox", "Your card has been suspended");
    body = H("<p>Dear customer,</p><p>we have detect an unusual activity and your card has been <b>suspended</b>. You must confirm your details within <b>24 hours</b>, or the account will be closed for ever.</p>"
             "<p><a href=\"http://rioni-bank.account-check.example/login?id=88213\">https://rioni-bank.example/secure</a></p>%s<p>Security Departament<br>Bank of Rioni</p>",
             button("#20304a", "http://rioni-bank.account-check.example/login?id=88213", "Confirm my card now"));
    page(FAKE, demo_day(-1, 4, 52), card("#20304a", "Bank of Rioni", body, "This is automatic message. Do not reply."), "Dear customer, we have detect an unusual activity and your card has been suspended. You must confirm your details within 24 hours.");
    free(body);
    unread();
    forged();

    conv(1, "Receipts", "Receipt for your order 5512");
    body = H("<p>Thank you, Mariam.</p><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"font-size:14px\"><tr><td style=\"padding:6px 0\">The Knight in the Panther's Skin, 1903 facsimile</td><td align=\"right\">84.00</td></tr>"
             "<tr><td style=\"padding:6px 0\">A Short History of the Space Between Words</td><td align=\"right\">31.50</td></tr><tr><td style=\"padding:6px 0\">Wrapping, with ribbon</td><td align=\"right\">3.00</td></tr>"
             "<tr><td style=\"padding:10px 0\"><b>Paid</b></td><td align=\"right\"><b>118.50 GEL</b></td></tr></table><p>The second book has a coffee ring on page 40. We left it there, it is a good page.</p>");
    page(BOOKS, demo_day(-20, 16, 4), card("#7b4a8e", "Wardrobe Books", body, "Wardrobe Books, in the courtyard behind the bakery. Closed when it rains."), "Thank you, Mariam. The Knight in the Panther's Skin, 1903 facsimile, and one more. Paid 118.50 GEL.");
    free(body);
    label("Money");
    body = H("<p>Your books have been wrapped and are waiting. The cat has been asked to leave them alone.</p>");
    page(BOOKS, demo_day(-19, 11, 30), card("#7b4a8e", "Wardrobe Books", body, "Wardrobe Books, in the courtyard behind the bakery. Closed when it rains."), "Your books have been wrapped and are waiting. The cat has been asked to leave them alone.");
    free(body);

    conv(1, "Archive", T("Two tickets for %s", day_en(2)));
    body = H("<p style=\"font-size:20px;margin:0 0 4px\"><b>Daisi</b></p><p style=\"margin:0 0 14px;color:#55606b\">Opera in three acts by Zacharia Paliashvili</p><p>%s, 19:00<br>Balcony, row 2, seats 14 and 15</p><p>The tickets are attached. Print them, or hang them on the refrigerator.</p>", day_en(2));
    page(OPERA, demo_day(-5, 13, 13), card("#a94f35", "Opera and Ballet Theatre", body, "Latecomers hear the first act from the foyer, which has its own charm."), "Daisi, opera in three acts. Balcony, row 2, seats 14 and 15. The tickets are attached.");
    free(body);
    attach("tickets.pdf", "application/pdf", make_opera, 2, 1400);
    label("Family");

    conv(1, "Archive", "kobalia.example is yours for another year");
    body = H("<p>Hello,</p><p>the name <b>kobalia.example</b> has been renewed for one year. Next renewal: this day next year. Nothing to do.</p><p>There are 2 services on this name: mail and one page with a picture of a hedgehog.</p>");
    page(HOST, demo_day(-12, 3, 0), card("#50677f", "Orbeli Hosting", body, "You get this because you are the owner of the name."), "The name kobalia.example has been renewed for one year. Nothing to do.");
    free(body);

    static const Who LIB = {"მთაწმინდის ბიბლიოთეკა", "notice@mtatsminda-library.example"};
    conv(1, "Inbox", "წიგნის დაბრუნების ვადა");
    body = H("<p>გამარჯობა, მარიამ!</p><p>გახსენებთ, რომ %s იწურება ამ წიგნების ვადა:</p><ul><li>ქართული ხელნაწერები, ტომი მეორე</li><li>საღებავები და მათი ხასიათი</li></ul>"
             "<p>თუ კითხვა არ დაგიმთავრებიათ, ვადას ერთი კვირით გაგიგრძელებთ, ოღონდ მოგვწერეთ. მეორე ტომს კიდევ ერთი მკითხველი ელოდება და ძალიან ნერვიულობს.</p><p>მთაწმინდის ბიბლიოთეკა</p>", day_ka(4));
    page(LIB, demo_day(-2, 9, 0), card("#5e7a32", "მთაწმინდის ბიბლიოთეკა", body, "ვმუშაობთ ორშაბათიდან შაბათამდე, 10:00-დან 19:00-მდე."), "გამარჯობა, მარიამ! გახსენებთ, რომ მალე იწურება წიგნების ვადა: ქართული ხელნაწერები და საღებავები და მათი ხასიათი.");
    free(body);
}
static void reading(void) {
    static const Who SHOP = {"Tiksha Ceramics", "letter@tiksha.example"}, KINO = {"Kino Metekhi", "programme@kino-metekhi.example"}, MARGIN = {"The Margin", "weekly@themargin.example"};
    // A letter as shops send them: tables in tables, pictures inside
    conv(1, "Inbox", "The winter kiln is open");
    static const struct { const char *cid, *name, *text, *price; } P[] = {{"bowl", "Soup bowl", "Copper green over red clay. Holds exactly one bad day.", "64 GEL"},
        {"jug", "Tall jug", "For wine, for water, for one branch of quince.", "120 GEL"}, {"cup", "Morning cup", "The handle fits two fingers and a thought.", "38 GEL"}};
    Buf cells = {0};
    for (int i = 0; i < 3; i++)
        buf_fmt(&cells, "<td width=\"33%%\" valign=\"top\" class=\"piece\" style=\"padding:0 8px\"><table cellpadding=\"0\" cellspacing=\"0\" width=\"100%%\"><tr><td><img src=\"cid:%s\" width=\"170\" alt=\"%s\" style=\"display:block;width:100%%;border-radius:8px\"></td></tr>"
                "<tr><td style=\"padding:12px 2px 0;font-size:15px\"><b>%s</b></td></tr><tr><td style=\"padding:4px 2px;font-size:13px;line-height:1.5;color:#6d5f52\">%s</td></tr>"
                "<tr><td style=\"padding:4px 2px\"><a href=\"https://tiksha.example/shop/%s?utm_source=letter&amp;utm_campaign=winter\" style=\"color:#a94f35;font-size:13px\">%s</a></td></tr></table></td>",
                P[i].cid, P[i].name, P[i].name, P[i].text, P[i].cid, P[i].price);
    page(SHOP, ago(213), H("<html><head><style>body{margin:0;background:#f4ede3}h1{font-family:Georgia,serif;font-weight:normal}@media (max-width:480px){.piece{display:block;width:100%%!important}}</style></head>"
        "<body bgcolor=\"#f4ede3\"><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" bgcolor=\"#f4ede3\"><tr><td align=\"center\" style=\"padding:24px 10px\">"
        "<table width=\"600\" cellpadding=\"0\" cellspacing=\"0\" bgcolor=\"#fffaf3\" style=\"width:600px;max-width:100%%;font-family:Helvetica,Arial,sans-serif;color:#3a2f27;border-radius:12px\">"
        "<tr><td style=\"padding:22px 32px;font-family:Georgia,serif;font-size:22px;color:#a94f35\">Tiksha</td></tr>"
        "<tr><td><img src=\"cid:shelf\" width=\"600\" alt=\"A shelf with seven pieces from the winter kiln\" style=\"display:block;width:100%%\"></td></tr>"
        "<tr><td style=\"padding:30px 32px 8px\"><h1 style=\"margin:0 0 12px;font-size:30px;line-height:1.2\">The winter kiln is open</h1>"
        "<p style=\"margin:0 0 14px;font-size:16px;line-height:1.6\">We fired for thirty-one hours, and for the last nine of them nobody dared to speak. This morning we took out forty-six pieces. Three had cracked, one had turned a blue that we cannot explain, and the rest are below.</p>"
        "<p style=\"margin:0;font-size:16px;line-height:1.6\">The blue one is not for sale. You may visit it.</p></td></tr>"
        "<tr><td style=\"padding:24px\"><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\"><tr>%s</tr></table></td></tr>"
        "<tr><td align=\"center\" style=\"padding:6px 32px 34px\"><a href=\"https://tiksha.example/shop?utm_source=letter\" style=\"background:#a94f35;color:#fffaf3;text-decoration:none;padding:13px 28px;border-radius:24px;display:inline-block;font-weight:bold\">See all forty-two</a></td></tr>"
        "<tr><td style=\"background:#efe4d5;padding:20px 32px;font-size:12px;line-height:1.6;color:#7d6c5c;border-radius:0 0 12px 12px\">Tiksha Ceramics, Potter Lane 4, Tbilisi. You get this letter four times a year because you once bought a cup.<br>"
        "<a href=\"https://tiksha.example/leave/8f3a\" style=\"color:#7d6c5c\">No more letters</a></td></tr></table></td></tr></table></body></html>", cells.p),
        "We fired for thirty-one hours. This morning we took out forty-six pieces: three had cracked, one had turned a blue that we cannot explain.");
    buf_free(&cells);
    inline_picture("shelf", make_shop, 0, 43394, 1200, 480);
    for (int i = 0; i < 3; i++) inline_picture(P[i].cid, make_shop, i + 1, 13000, 480, 480);
    newsletter("letter.tiksha.example");
    unread();

    // This one wants its pictures from the network, and to know who looks
    conv(1, "Inbox", "This week: three films with mountains in them");
    static const struct { const char *img, *name, *text; } F[] = {{"kazbegi", "The Weather Man of Kazbegi", "He writes down the clouds, every day, for forty years. Then one is missing."},
        {"balconies", "Washing Day", "One courtyard, eleven families, a single rope. Comedy, mostly."}, {"coast", "The Last Ferry", "Nobody wants to be on it. Nobody wants to miss it."}};
    Buf films = {0};
    for (int i = 0; i < 3; i++)
        buf_fmt(&films, "<tr><td style=\"padding:0 28px 26px\"><img src=\"https://img.kino-metekhi.example/stills/%s.png\" width=\"544\" height=\"363\" alt=\"Still from %s\" style=\"display:block;width:100%%;height:auto;border-radius:6px\">"
                "<h2 style=\"margin:14px 0 4px;font-size:20px\">%s</h2><p style=\"margin:0;font-size:15px;line-height:1.5;color:#c9ced6\">%s</p><p style=\"margin:8px 0 0;font-size:14px;color:#ffcb2e\">%s, 19:30</p></td></tr>",
                F[i].img, F[i].name, F[i].name, F[i].text, day_en(i + 1));
    page(KINO, demo_day(-1, 10, 0), H("<html><body style=\"margin:0;background:#101418\"><table width=\"100%%\" cellpadding=\"0\" cellspacing=\"0\" style=\"background:#101418\"><tr><td align=\"center\" style=\"padding:24px 8px\">"
        "<table width=\"600\" cellpadding=\"0\" cellspacing=\"0\" style=\"width:600px;max-width:100%%;background:#1b2129;color:#f2f4f6;font-family:Helvetica,Arial,sans-serif;border-radius:10px\">"
        "<tr><td style=\"padding:26px 28px 20px;font-size:26px;font-weight:bold\">Kino Metekhi</td></tr>%s"
        "<tr><td style=\"padding:18px 28px;border-top:1px solid #2c353f;font-size:12px;color:#8d98a3\">One hall, 88 seats, two of them good. <a href=\"https://click.kino-metekhi.example/r/leave?u=77120\" style=\"color:#8d98a3\">Unsubscribe</a>"
        "<img src=\"https://open.kino-metekhi.example/px.gif?u=77120&amp;c=weekly\" width=\"1\" height=\"1\" alt=\"\"></td></tr></table></td></tr></table></body></html>", films.p),
        "The Weather Man of Kazbegi, Washing Day, The Last Ferry. One hall, 88 seats, two of them good.");
    buf_free(&films);
    newsletter("programme.kino-metekhi.example");

    static const struct { const char *subject, *lead, *text; int day; const char *box; } W[] = {
        {"On margins, and who lives there", "Medieval scribes complained in the margins: about the cold, the ink, the abbot.",
         "<p>Medieval scribes complained in the margins. About the cold, about the ink, about the abbot. <i>\"Thank God, it will soon be dark,\"</i> wrote one of them, and seven hundred years later it is the only sentence on the page that anybody quotes.</p>"
         "<p>We design margins as if they were empty. They are not. They are where the reader lives: the thumb, the pencil, the coffee, the objection.</p><p>So here is this week's exercise. Take the thing you are working on and give it one centimetre more on the outside. Do not put anything there. See who moves in.</p>", -4, "Inbox"},
        {"The button that says what it does", "A lift in Porto has a button that says Up, Eventually. It is the best button we know.",
         "<p>There is a lift in Porto with a button that says <b>Up, Eventually</b>. It is the best button we know.</p><p>It makes a promise and it keeps it. Compare the one on your screen that says <i>Submit</i>. Submit what? To whom?</p>", -11, "Archive"},
        {"Grey is a colour with a past", "Every grey used to be something else. Ask it.",
         "<p>Every grey used to be something else. Mix one from black and white and it will sit in the corner of your page like a guest who knows nobody. Mix it from a blue and an old orange and it has stories.</p>", -18, "Archive"}};
    for (int i = 0; i < COUNT(W); i++) {
        conv(1, W[i].box, W[i].subject);
        page(MARGIN, demo_day(W[i].day, 7, 30), H("<html><body style=\"margin:0;background:#ffffff\"><div style=\"max-width:560px;margin:0 auto;padding:32px 20px;font-family:Georgia,'Times New Roman',serif;font-size:18px;line-height:1.65;color:#222222\">"
             "<p style=\"font-size:14px;color:#888888;margin:0 0 28px\">The Margin, letter %d</p><h1 style=\"font-size:32px;line-height:1.2;margin:0 0 20px;font-weight:normal\">%s</h1>%s"
             "<hr style=\"border:0;border-top:1px solid #dddddd;margin:32px 0 16px\"><p style=\"font-size:14px;color:#888888\">Written on Sundays, sent when it is ready. <a href=\"https://themargin.example/leave\" style=\"color:#888888\">Leave quietly</a></p></div></body></html>",
             214 - i, W[i].subject, W[i].text), W[i].lead);
        newsletter("margin.themargin.example");
        label("To read");
    }
}
static void machines(void) {
    static const Who GROVE = {"Samuel Okafor", "notifications@gitgrove.example"}, GROVE2 = {"Davit Lomidze", "notifications@gitgrove.example"};
    static const struct { int who; int when; const char *text; } N[] = {
        {0, 0, "<p>Steps to reproduce:</p><ol><li>Open the drawer half way</li><li>Sneeze</li><li>The drawer closes</li></ol><p>I think the soft-close threshold is read once, at start, before the sensor has warmed up. On a cold morning it is off by about 30 counts:</p>"
               "<pre style=\"background:#f3f5f7;border-radius:6px;padding:12px;font-size:13px\">static int threshold = 0;\nif (!threshold) threshold = sensor_read() + MARGIN;   // too early</pre>"},
        {1, 0, "<p>Confirmed, and I can do it without sneezing. Reading it again after ten seconds helps, but I would rather keep a slow average. Patch follows.</p>"},
        {0, 1, "<p>Tested the patch on the old frame with the bad bearing: 400 openings, no ghost. Two small remarks on the diff, otherwise ready to merge.</p>"}};
    conv(1, "Inbox", "[loom-table] The drawer closes when nobody closes it (#42)");
    for (int i = 0; i < COUNT(N); i++) {
        Who w = N[i].who ? GROVE2 : GROVE;
        page(w, i == 2 ? ago(318) : demo_day(-2 + i, 10 + i * 5, 12), H("<html><body style=\"font-family:Helvetica,Arial,sans-serif;font-size:14px;line-height:1.5;color:#1f2328\"><p><b>%s</b> %s <a href=\"https://gitgrove.example/kvali/loom-table/issues/42\">#42</a></p>%s"
             "<p style=\"font-size:12px;color:#66707a;border-top:1px solid #d8dee4;padding-top:10px\">Reply to this letter, or <a href=\"https://gitgrove.example/kvali/loom-table/issues/42#c%d\">look at it on Gitgrove</a>. You get it because you follow the project. "
             "<a href=\"https://gitgrove.example/leave/42\">Stop following</a></p></body></html>", w.name, i ? "wrote in" : "opened", N[i].text, i),
             i == 0 ? "Open the drawer half way. Sneeze. The drawer closes. I think the soft-close threshold is read once, at start." : i == 1 ? "Confirmed, and I can do it without sneezing. Reading it again after ten seconds helps." :
             "Tested the patch on the old frame with the bad bearing: 400 openings, no ghost. Otherwise ready to merge.");
        newsletter("loom-table.kvali.gitgrove.example");
        if (i == 2) unread();
    }
}

// ── The studio ──────────────────────────────────────────────────
static char *invitation(const char *uid, int day, int hour, int minutes, const char *title, const char *place, const char *text) {
    char a[32], b[32];
    i64 t = demo_day(day, hour, 0) / 60 * 60;
    for (int i = 0; i < 2; i++) {
        time_t v = (time_t)(t + i * minutes * 60);
        struct tm tm;
        gmtime_r(&v, &tm);
        strftime(i ? b : a, 32, "%Y%m%dT%H%M%SZ", &tm);
    }
    return H("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Kvali//Calendar//EN\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:%s\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:%s\r\nLOCATION:%s\r\nDESCRIPTION:%s\r\n"
             "ORGANIZER;CN=Ketevan Japaridze:mailto:keti@kvali.example\r\nATTENDEE;CN=Ketevan Japaridze;PARTSTAT=ACCEPTED:mailto:keti@kvali.example\r\nATTENDEE;CN=Mariam Kobalia;PARTSTAT=NEEDS-ACTION;RSVP=TRUE:mailto:mariam@kvali.example\r\n"
             "ATTENDEE;CN=Davit Lomidze;PARTSTAT=TENTATIVE:mailto:davit@kvali.example\r\nSTATUS:CONFIRMED\r\nSEQUENCE:0\r\nBEGIN:VALARM\r\nTRIGGER:-PT15M\r\nACTION:DISPLAY\r\nDESCRIPTION:%s\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
             uid, a, a, b, title, place, text, title);
}
static void studio(void) {
    static const Who KETI = {"Ketevan Japaridze", "keti@kvali.example"}, DAVIT = {"Davit Lomidze", "davit@kvali.example"}, AMELIE = {"Amélie Fournier", "amelie.fournier@museedufil.example"},
        LENA = {"Lena Hoffmann", "lena.hoffmann@formblatt.example"}, MOTOR = {"Motorika", "sales@motorika.example"}, SALOME = {"Salome Gvaramia", "salome.gvaramia@post.example"},
        HOST = {"Orbeli Hosting", "alerts@orbeli-hosting.example"}, RUSTAVI = {"Mehmet Aydın", "mehmet.aydin@rustavi-works.example"};
    conv(2, "Musée du Fil", "Invoice for the second half");
    to(AMELIE);
    mail(WORK, demo_day(-15, 11, 0), "Dear Amélie,\n\nhere is the invoice for the second half of the loom table. The drawer now closes so softly that Davit has fallen asleep next to it.\n\nMariam");
    attach("invoice 2-0031.pdf", "application/pdf", make_our_invoice, 0, 1500);
    mail(AMELIE, demo_day(-14, 9, 48), "Merci Mariam, it is with our accountant, who has asked if the table is as beautiful as the invoice. I said more.\n\nAmélie");

    conv(2, "Inbox", "The labels, round three");
    mail(AMELIE, demo_day(-8, 10, 22),
         "Dear Mariam,\n\nour translator has read the labels and is happy with four of five. She says that \"Le tiroir se ferme tout seul\" is correct but sad, as if the drawer had nobody.\n\nCould we find something kinder?\n\nAmélie");
    mail(WORK, demo_day(-8, 12, 40), "Dear Amélie,\n\nI did not know that a drawer could be lonely in French. What about \"Le tiroir se ferme de lui-même\"? Davit says it sounds as if the drawer had decided it, which is true, it is his firmware.\n\nMariam");
    mail(AMELIE, demo_day(-7, 16, 5), "De lui-même! A drawer with character. She has accepted it with a small bow.\n\nThe others are in the table, please check the accents, our program eats them.");
    attach("labels FR EN.xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", make_labels, 0, 3600);
    mail(WORK, demo_day(-6, 9, 12), "All accents are back in their places. I counted them like sheep.\n\nThe engraver starts on Monday.");
    mail(AMELIE, ago(47),
         "Bonjour Mariam,\n\nthe vitrine has arrived and it is four centimetres too high for children, so we have ordered a step. Everybody at the museum has already stood on it.\n\n"
         "For our call today I have only three points:\n\n- who brings the spare motor\n- may we say \"please touch\" in three languages\n- is it possible that the table hums when nobody is there? The guard insists.\n\nÀ tout à l'heure\nAmélie");
    unread();
    mark(F_STAR);

    conv(2, "Inbox", "Firmware 0.9, and a confession");
    plain();
    mail(DAVIT, demo_day(-2, 18, 33),
         "Mariam,\n\n0.9 is on the table. The drawer waits now until the hand has really gone,\ninstead of guessing.\n\nThe confession: the humming at night is me. I left a test running that\nplays every motor at its own pitch. It was meant to find a bad bearing.\nIt also plays the first line of Suliko.\n\nDavit");
    attach_text("motors.log", "text/plain",
                "21:04:11 motor 1  412 Hz  ok\n21:04:12 motor 2  488 Hz  ok\n21:04:13 motor 3  520 Hz  warm\n21:04:14 motor 4  412 Hz  ok\n21:04:15 self test passed\n21:04:15 soft close: threshold 212, was 184\n21:04:16 good night\n");
    mail(WORK, demo_day(-2, 19, 1), "Do NOT remove it. Put it behind a switch and write the switch into the\nmanual. The guard in Lyon already loves it.\n\nMariam");
    mail(DAVIT, ago(385), "Done. Hold the last thread for ten seconds and it sings.\n\nI have told nobody else. Let them find it.\n\nD.");

    conv(2, "Inbox", "Invitation: Rustavi Works, first look");
    char *ics = invitation("rustavi-first-look@kvali.example", workday(3), 14, 60, "Rustavi Works: first look", "Rustavi\\, gate 4", "Bring boots. They will lend us helmets.");
    mail(KETI, demo_day(-1, 17, 20), T("We are invited to see the old rolling hall that they want to turn into a museum of itself.\n\n%s at 14:00, gate 4, one hour. Bring boots. They will lend us helmets, mine last time said \"visitor, small\".\n\nKeti", day_en(workday(3))));
    mark(F_INVITE);
    attach_text("invitation.ics", "text/calendar", ics);
    free(ics);
    unread();

    conv(2, "Rustavi Works", "The rolling hall");
    mail(RUSTAVI, demo_day(-21, 10, 10), "Dear Kvali Studio,\n\nwe have a hall of 140 metres, one crane that still works and eleven people who remember how everything was done. We would like visitors to understand it before those eleven retire.\n\nCould you imagine something with your hands-on tables?\n\nMehmet Aydın");
    mail(WORK, demo_day(-20, 15, 45), "Dear Mehmet,\n\nwe can imagine little else since your letter came. May we first simply listen to the eleven? One afternoon, one recorder, no plans.\n\nMariam Kobalia");
    mail(RUSTAVI, demo_day(-20, 16, 2), "They are already combing their hair.\n\nMehmet");
    label("Waiting for");

    conv(2, "Inbox", "Questions for a short portrait of your studio");
    mail(LENA, demo_day(-2, 11, 5),
         "Dear Mariam Kobalia,\n\nI write for Formblatt, a small magazine about people who make things slowly. We would like to print four pages about Kvali.\n\nThree questions to begin with, short answers are welcome:\n\n- What did you break most recently, and why?\n- Which tool would you save from a fire?\n- What does a table know?\n\nWith kind regards from Leipzig\nLena Hoffmann");
    unread();

    conv(2, "Inbox", "Application: summer in the workshop");
    mail(SALOME, demo_day(-3, 12, 12),
         "Dear Kvali team,\n\nI am in my third year of industrial design and I would like to spend the summer sweeping your floor, and after that learning why the drawers close so softly. I came to your open day twice, the second time with a stethoscope.\n\nMy papers are attached. The burn on my hand has healed.\n\nSalome Gvaramia");
    attach("Salome Gvaramia.pdf", "application/pdf", make_cv, 0, 1700);
    mail(KETI, demo_day(-3, 14, 0), "The stethoscope! I would hire her for that alone. What do you think?");
    no_quote();

    conv(2, "Archive", "Quotation 1184");
    mail(MOTOR, demo_day(-9, 9, 40), "Dear Ms Kobalia,\n\nas asked, our price for four motors with silent drivers. If you take eight, we add a screwdriver that we are very proud of.\n\nMotorika");
    attach("quotation-1184.pdf", "application/pdf", make_motor, 0, 1300);
    mail(WORK, demo_day(-9, 10, 15), "Eight, please. We have heard about the screwdriver.");

    conv(2, "Studio", "Monday plan");
    mail(KETI, demo_day(-4, 9, 5), "Good morning,\n\nthis week in three lines:\n\n- Lyon: labels to the engraver, call about the vitrine\n- Rustavi: first look, ideas stay in the pocket\n- The plant in the kitchen: somebody please talk to it\n\nKeti");
    cc(DAVIT);

    conv(2, "Studio", "How many khinkali, a vote");
    mail(DAVIT, demo_day(-10, 11, 58), "I am calling the place. Numbers please. Minimum ten per head, it is written in the constitution.");
    cc(KETI);
    no_quote();
    mail(KETI, demo_day(-10, 12, 0), "Twelve.");
    cc(DAVIT);
    no_quote();
    mail(WORK, demo_day(-10, 12, 1), "Fifteen. I had a client this morning.");
    cc(KETI);
    no_quote();
    mail(DAVIT, demo_day(-10, 12, 9), "Sixty ordered, for three. I have rounded up for morale.");
    cc(KETI);

    conv(2, "Archive", "Poster, the really final one");
    mail(DAVIT, demo_day(-11, 20, 15), "Here is the poster as it went to the printer. I have thrown away the other nineteen versions, some of them twice.");
    attach("poster.zip", "application/zip", make_poster_zip, 0, 5100);
    attach("poster.png", "image/png", make_photo, 4, 4748);
    mark(F_STAR);

    conv(2, "Inbox", "Backup finished, with one remark");
    i64 night = MIN(demo_day(0, 2, 14), ago(TODAY - 20)); // the oldest of today, also right after midnight
    struct tm tm;
    localtime_r(&(time_t){(time_t)night}, &tm);
    const char *done = T("%02d:%02d", tm.tm_hour, tm.tm_min);
    char *body = H("<p>The backup of <b>kvali-files</b> finished at %s.</p><table cellpadding=\"0\" cellspacing=\"0\" style=\"font-size:14px\"><tr><td style=\"padding:4px 24px 4px 0;color:#77828e\">Copied</td><td>1,204 files, 3.1 GB</td></tr>"
                   "<tr><td style=\"padding:4px 24px 4px 0;color:#77828e\">Skipped</td><td>1 file, because it is open since Tuesday: <code>khinkali-votes.xlsx</code></td></tr></table><p>Everything else is fine.</p>", done);
    page(HOST, night, card("#50677f", "Orbeli Hosting", body, "You get this after every backup that has something to say."), T("The backup of kvali-files finished at %s. Copied 1,204 files. Skipped 1 file, because it is open since Tuesday.", done));
    free(body);

    static const Who SPAM = {"Premium Toner Deals", "sales@toner-kingdom.example"};
    conv(2, "Spam", "Your toner is LOW");
    mail(SPAM, demo_day(-6, 6, 40), "We cannot see your printer, but we can feel it. 80% off compatible toner, today only, like yesterday.");
    mark(F_JUNK);
}
void demo_pages(void) {
    journey();
    money();
    reading();
    machines();
    studio();
}
