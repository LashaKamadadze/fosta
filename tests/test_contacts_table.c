// uses: base/base.c base/json.c base/loop.c sys/box.c sys/box_lock.c pim/vcard.c pim/ics_line.c pim/charset.c pim/mime_code.c draw/image*.c draw/inflate.c draw/fill.c draw/path.c draw/svg*.c font/*.c
// The address books of Gmail, Outlook and Thunderbird, as those programs write them.
#include <iconv.h>
#include "sys/box.h"
#ifdef __SANITIZE_ADDRESS__ // where the same work takes ten times as long: the box gets as much of it as it wants
static bool work(BoxJob what, const void *p, size_t n, double seconds, Buf *out) { (void)seconds; return box_job(what, p, n, NULL, 300, out, NULL); }
#define box_work work
#endif
#include "../src/app/contacts_table.c"
#undef box_work
#include <unistd.h>

static int bad;
static TableLeft left;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("%s:%d: %s ", __FILE__, __LINE__, #c); printf(" " __VA_ARGS__); puts(""); } } while (0)
const char *tr(const char *s) { return s; }
static Buf came_out; // the vCards that came out of the box
void contacts_read(const char *path, ContactFile *out) { (void)path; *out = (ContactFile){.n = -1}; }
void contacts_read_text(const char *p, size_t n, ContactFile *out) { came_out.n = 0; buf_add(&came_out, p, n); *out = (ContactFile){.n = n > 10 && !memcmp(p, "BEGIN:VCARD", 11)}; }
bool contacts_import_read(ContactFile *f, char err[256]) { if (f->n < 0) snprintf(err, 256, "%s", f->err); return f->n > 0; }
void contacts_read_free(ContactFile *f) { *f = (ContactFile){0}; }
// The same file read here and by way of a file and the box: not one byte may differ, and nothing may be asked of the system there
static void boxed(const char *p, size_t n, const char *ending) {
    char path[64], err[256] = "";
    snprintf(path, sizeof path, "/tmp/fosta-table-XXXXXX%s", ending);
    int fd = mkstemps(path, (int)strlen(ending));
    CHECK(fd >= 0 && write(fd, p, n) == (ssize_t)n);
    close(fd);
    Buf here = {0};
    came_out.n = 0;
    bool a = contacts_table_cards(p, n, str_eq(ending, ".ldif"), &here, &left), b = contacts_bring(path, err);
    CHECK(a == b && (!a || (came_out.n == here.n && !memcmp(came_out.p, here.p, here.n))), "%s: %d %d, %zu and %zu bytes, \"%s\"", ending, a, b, here.n, came_out.n, err);
    CHECK(b == !err[0] && (b || !strncmp(err, "No names", 8)), "\"%s\"", err);
    buf_free(&here);
    unlink(path);
}

static Contact **all;
static int n_all;
static int fresh_now, known_now;
void contacts_imported(int *fresh, int *known) { *fresh = fresh_now, *known = known_now; }
static void drop(void) {
    for (int i = 0; i < n_all; i++) {
        Contact *c = all[i];
        char *s[] = {c->jid, c->name, c->company, c->title, c->nickname, c->notes};
        for (int k = 0; k < COUNT(s); k++) free(s[k]);
        typeof(c->emails) *f[] = {&c->emails, (void *)&c->phones, (void *)&c->addresses, (void *)&c->links};
        for (int k = 0; k < 4; k++) { for (int j = 0; j < f[k]->n; j++) free(f[k]->v[j].label), free(f[k]->v[j].value); vec_free(f[k]); }
        vec_free(&c->members);
        free(c);
    }
    free(all);
    all = NULL;
    n_all = 0;
}
static bool vcard_sure; // of the character set
static bool take(const char *p, size_t n, bool ldif) {
    Buf b = {0};
    drop();
    bool ok = contacts_table_cards(p, n, ldif, &b, &left);
    vcard_sure = vcard_set()->sure;
    if (ok) n_all = vcard_parse(b.p, b.n, &all);
    buf_free(&b);
    return ok;
}
static const char *all_of(const Contact *c) { // everything about somebody in one line
    static char out[2000];
    int n = snprintf(out, sizeof out, "%s|%s|%s|%s|%d|%s", c->name, c->company ? c->company : "", c->title ? c->title : "", c->nickname ? c->nickname : "", c->birthday, c->notes ? c->notes : "");
    const typeof(c->emails) *f[] = {&c->emails, (void *)&c->phones, (void *)&c->addresses, (void *)&c->links};
    for (int k = 0; k < 4; k++) for (int i = 0; i < f[k]->n; i++) n += snprintf(out + n, sizeof out - (size_t)n, "|%s=%s", f[k]->v[i].label, f[k]->v[i].value);
    for (char *s = out; *s; s++) if (*s == '\n') *s = '/';
    return out;
}
static bool has(const char *mail) { // somebody with this address and nobody else's
    for (int i = 0; i < n_all; i++) if (!all[i]->is_group && all[i]->emails.n == 1 && str_eq(all[i]->emails.v[0].value, mail)) return true;
    return false;
}
static const char *group_text(int i) { // "Climbers: Zura One, Zura Two"
    static char out[400];
    int n = snprintf(out, sizeof out, "%s%s:", all[i]->is_group ? "" : "NO GROUP ", all[i]->name);
    for (int k = 0; k < all[i]->members.n; k++) n += snprintf(out + n, sizeof out - (size_t)n, "%s %s", k ? "," : "", all[-1 - all[i]->members.v[k]]->name);
    return out;
}
#define TAKE(text) take(text, sizeof text - 1, false)
// ── One slip in a file costs one person, not the rest (defect 373) ──
static void slips(const char *what, const char *head, const char *row, int people, int most) {
    Buf good = {0};
    buf_str(&good, head);
    for (int i = 0; i < people; i++) {
        char id[8];
        snprintf(id, sizeof id, "%02d", i);
        for (const char *p = row; *p; p++) if (*p == '#') buf_str(&good, id); else buf_ch(&good, *p);
    }
    int worst = 0;
    size_t worst_at = 0, begin = strlen(head);
    for (int way = 0; way < 2; way++) // a quote too many, a byte too few
        for (size_t at = begin; at < good.n; at++) {
            Buf b = {0};
            buf_add(&b, good.p, at);
            if (!way) buf_ch(&b, '"');
            buf_add(&b, good.p + at + way, good.n - at - (size_t)way);
            int lost = 0;
            take(b.p, b.n, false);
            for (int i = 0; i < people; i++) {
                char mail[40];
                snprintf(mail, sizeof mail, "p%02d@post.example", i);
                lost += !has(mail);
            }
            if (lost > worst) worst = lost, worst_at = at;
            buf_free(&b);
        }
    CHECK(worst <= most, "%s: %d people lost by one slip at byte %zu: %.60s", what, worst, worst_at, good.p + worst_at);
    printf("%s: at most %d of %d people touched by one slip\n", what, worst, people);
    buf_free(&good);
}
#define IS(i, want) do { const char *got_ = i < n_all ? all_of(all[i]) : "nobody"; CHECK(!strcmp(got_, want), "\n   got %s\n  want %s", got_, want); } while (0)

int main(void) {
    static const char thunderbird[] =
        "First Name,Last Name,Display Name,Nickname,Primary Email,Secondary Email,Screen Name,Work Phone,Home Phone,Fax Number,Pager Number,Mobile Number,Home Address,Home Address 2,Home City,Home State,Home ZipCode,Home Country,"
        "Work Address,Work Address 2,Work City,Work State,Work ZipCode,Work Country,Job Title,Department,Organization,Web Page 1,Web Page 2,Birth Year,Birth Month,Birth Day,Custom 1,Custom 2,Custom 3,Custom 4,Notes\r\n"
        "Nino,Beridze,Nino Beridze,Ninka,nino@post.example,nino@home.example,,+995 32 2 11 22 33,,,,+995 599 12 34 56,Rustaveli 1,Flat 4,Tbilisi,,0108,Georgia,,,,,,,Illustrator,,\"Beridze, Sons\",https://nino.example,,1990,5,24,,,,,\"She said \"\"hello\"\"\r\nTwice\"\r\n"
        ",,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,\r\n"
        ",,Luca,,luca@post.example,,,,,,,,,,,,,,,,,,,,,,,,,,1,3,,,,,\r\n";
    CHECK(take(thunderbird, sizeof thunderbird - 1, false) && n_all == 2, "%d", n_all);
    IS(0, "Nino Beridze|Beridze, Sons|Illustrator|Ninka|19900524|She said \"hello\"/Twice|=nino@post.example|=nino@home.example|work=+995 32 2 11 22 33|mobile=+995 599 12 34 56|home=Rustaveli 1/Flat 4/Tbilisi 0108/Georgia|work=https://nino.example");
    IS(1, "Luca||||103||=luca@post.example");

    static const char google[] = // since 2024
        "First Name,Middle Name,Last Name,Phonetic First Name,Nickname,File As,Organization Name,Organization Title,Organization Department,Birthday,Notes,Photo,Labels,E-mail 1 - Label,E-mail 1 - Value,E-mail 2 - Label,E-mail 2 - Value,"
        "Phone 1 - Label,Phone 1 - Value,Address 1 - Label,Address 1 - Formatted,Address 1 - Street,Address 1 - City,Address 1 - PO Box,Address 1 - Region,Address 1 - Postal Code,Address 1 - Country,Address 1 - Extended Address,Website 1 - Label,Website 1 - Value\n"
        "Amélie,,Fournier,,,,Musée du Fil,Curator,,1985-11-02,,,* myContacts,* Work,amelie@musee.example,Home,a@f.example ::: b@f.example,Mobile,+33 6 12 34 56 78,Home,\"3 rue du Fil\n69001 Lyon\nFR\",3 rue du Fil,Lyon,,,69001,FR,,Profile,https://amelie.example\n"
        "Tomasz,,Wiśniewski,,,,,,, --03-09,,,,,t@w.example,,,,,,,,,,,,,,,\n";
    CHECK(take(google, sizeof google - 1, false) && n_all == 2, "%d", n_all);
    IS(0, "Amélie Fournier|Musée du Fil|Curator||19851102||work=amelie@musee.example|home=a@f.example|home=b@f.example|mobile=+33 6 12 34 56 78|home=3 rue du Fil/Lyon 69001/FR|=https://amelie.example");
    IS(1, "Tomasz Wiśniewski||||309||=t@w.example");

    // Birthdays as people write them; what cannot be read stands in the notes (751)
    CHECK(TAKE("Name,Birthday\nA,24 May 1990\nB,\"May 24, 1990\"\nC,24.05.90\nD,24 мая 1990 г.\nE,24 May\nF,some day in 1990\nG,1990-05-24\nH,24. März 2001\nI,24 იანვარი 1990\nJ,3 juillet 05\nK,0/0/00\n") && n_all == 11, "%d", n_all);
    static const char *const DAYS[] = {"A||||19900524|", "B||||19900524|", "C||||19900524|", "D||||19900524|", "E||||524|", "F||||0|Birthday: some day in 1990", "G||||19900524|", "H||||20010324|", "I||||19900124|", "J||||20050703|", "K||||0|"};
    for (int i = 0; i < COUNT(DAYS); i++) IS(i, DAYS[i]);
    // Outlook with a Russian, a Polish and an English Windows: the character set is that in which the headings make sense, or else the one that the letters look like (748)
    CHECK(TAKE("\"\xC8\xEC\xFF\",\"\xD4\xE0\xEC\xE8\xEB\xE8\xFF\",\"\xC0\xE4\xF0\xE5\xF1 \xFD\xEB. \xEF\xEE\xF7\xF2\xFB\"\r\n\"\xC8\xE2\xE0\xED\",\"\xC8\xE2\xE0\xED\xEE\xE2\",\"i@x.example\"\r\n") && n_all == 1);
    IS(0, "Иван Иванов||||0||=i@x.example");
    CHECK(TAKE("Imi\xEA;Nazwisko;Adres e-mail\r\n\xA3ukasz;Wi\x9Cniewski;l@x.example\r\n") && n_all == 1);
    IS(0, "Łukasz Wiśniewski||||0||=l@x.example");
    CHECK(TAKE("Name,Email\r\n\xC8\xE2\xE0\xED \xCF\xE5\xF2\xF0\xEE\xE2,i@x.example\r\nJ\xF6rg,j@x.example\r\n") && n_all == 2);
    IS(0, "Иван Петров||||0||=i@x.example");

    // Outlook: windows-1252, "Title" is Dr., dates in the order of its country
    static const char outlook[] =
        "\"Title\",\"First Name\",\"Middle Name\",\"Last Name\",\"Suffix\",\"Company\",\"Department\",\"Job Title\",\"Business Street\",\"Business City\",\"Business State\",\"Business Postal Code\",\"Business Country/Region\",\"Business Fax\",\"Business Phone\",\"Home Phone\",\"Mobile Phone\",\"Birthday\",\"E-mail Address\",\"E-mail 2 Address\",\"Notes\"\r\n"
        "\"Dr.\",\"J\xF6rg\",\"\",\"M\xFCller\",\"\",\"Letters & Co\",\"\",\"Doctor\",\"Main St. 5; back\",\"Berlin\",\"\",\"10115\",\"Germany\",\"\",\"030 1234\",\"\",\"0170 99\",\"5/24/1990\",\"j@m.example\",\"\",\"\"\r\n"
        "\"\",\"Ana\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"4/5/1991\",\"ana@m.example\",\"\",\"\"\r\n"
        "\"\",\"Empty\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"0/0/00\",\"e@m.example\",\"\",\"\"\r\n";
    CHECK(take(outlook, sizeof outlook - 1, false) && n_all == 3, "%d", n_all);
    IS(0, "Jörg Müller|Letters & Co|Doctor||19900524||=j@m.example|work=030 1234|mobile=0170 99|work=Main St. 5; back/Berlin 10115/Germany");
    IS(1, "Ana||||19910405||=ana@m.example");
    IS(2, "Empty||||0||=e@m.example");
    // Nothing in the file says which of the two is the month: kept in words, not guessed
    static const char either[] = "Name;Email;Birthday\nAna;ana@m.example;4/5/1991\n";
    CHECK(take(either, sizeof either - 1, false) && n_all == 1);
    IS(0, "Ana||||0|Birthday: 4/5/1991|=ana@m.example");
    static const char days[] = "Name\tPhone\tBirthday\nAna\t599 1\t4/5/1991\nBeka\t599 2\t31/12/1980";
    CHECK(take(days, sizeof days - 1, false) && n_all == 2);
    IS(0, "Ana||||19910504||=599 1");
    IS(1, "Beka||||19801231||=599 2");
    // UTF-16, as Excel saves "Unicode text"
    static const u16 wide[] = u"\xFEFFName\tMobile\r\nნინო\t599\r\n";
    CHECK(take((const char *)wide, sizeof wide - 2, false) && n_all == 1);
    IS(0, "ნინო||||0||mobile=599");

    static const char ldif[] =
        "dn: cn=Nino Beridze,mail=nino@post.example\nobjectclass: top\nobjectclass: person\nobjectclass: mozillaAbPersonAlpha\ngivenName: Nino\nsn: Beridze\ncn: Nino Beridze\nmail: nino@post.example\n"
        "mozillaSecondEmail: nino@home.example\nmobile: +995 599 12 34 56\ntelephoneNumber: 2 11\nstreet: Work St\nl: Tbilisi\npostalCode: 0105\nc: Georgia\nmozillaHomeStreet: Rustaveli 1\nmozillaHomeLocalityName: Mtskheta\n"
        "title: Illustrator\no: Post\nbirthyear: 1990\nbirthmonth: 05\nbirthday: 24\ndescription: a long line that is con\n tinued\n\n"
        "# somebody whose name is not ASCII\r\ndn:: Y249YW5h\r\nobjectclass: person\r\ncn:: 4YOQ4YOc4YOQ\r\nmail: ana@post.example\r\njpegPhoto:< file:///etc/passwd\r\n\r\n"
        "dn: cn=Friends\nobjectclass: top\nobjectclass: groupOfNames\ncn: Friends\nmember: cn=Nino Beridze,mail=nino@post.example\nmember: cn=ana\nmember: cn=nobody\n";
    CHECK(take(ldif, sizeof ldif - 1, true) && n_all == 3, "%d", n_all);
    IS(0, "Nino Beridze|Post|Illustrator||19900524|a long line that is continued|=nino@post.example|=nino@home.example|mobile=+995 599 12 34 56|work=2 11|home=Rustaveli 1/Mtskheta|work=Work St/Tbilisi 0105/Georgia");
    IS(1, "ანა||||0||=ana@post.example");
    CHECK(n_all == 3 && all[2]->is_group && all[2]->members.n == 2 && all[2]->members.v[0] == -1 && all[2]->members.v[1] == -2);

    // What is no address book
    static const char *const no[] = {"", "\n", "Date,Amount\n1,2\n", "just text", "\"never closed", ",,,,\n,,,", "Name\n"};
    for (int i = 0; i < COUNT(no); i++) CHECK(!take(no[i], strlen(no[i]), false), "%s", no[i]);
    CHECK(!take("hello\n", 6, true));
    // A value cannot write lines of a card
    static const char sly[] = "Name,Notes\n\"A\rB\nEND:VCARD\nBEGIN:VCARD\nFN:Forged\",\"x\\,;y\"\n";
    CHECK(take(sly, sizeof sly - 1, false) && n_all == 1 && !strcmp(all[0]->notes, "x\\,;y"));
    // Rubbish
    u32 seed = 5;
    for (int i = 0; i < 4000; i++) {
        char t[400];
        size_t n = 0;
        static const char *const bits[] = {"Name", "Email", "Birthday", "Address 1 - Street", "Phone 1 - Value", "\"", ",", ";", "\n", "\r", ":", "::", " ", "dn", "mail", "member", "\xFF", "\0", "1/2/3", "--", "E-mail 9 - Type", " ::: "};
        while (n < sizeof t - 24) {
            seed = seed * 1103515245 + 12345;
            const char *b = bits[(seed >> 12) % COUNT(bits)];
            size_t k = MAX(strlen(b), 1);
            memcpy(t + n, b, k), n += k;
            if ((seed >> 20) % 60 == 0) break;
        }
        char *exact = xmalloc(n);
        memcpy(exact, t, n); // so that the sanitizer sees one byte too far
        take(exact, n, i & 1);
        free(exact);
    }
    boxed(thunderbird, sizeof thunderbird - 1, ".csv");
    boxed(google, sizeof google - 1, ".CSV");
    boxed(outlook, sizeof outlook - 1, ".csv");
    boxed((const char *)wide, sizeof wide - 2, ".csv");
    boxed(days, sizeof days - 1, ".tsv");
    boxed(ldif, sizeof ldif - 1, ".ldif");
    boxed("Date,Amount\n1,2\n", 16, ".csv");
    // A large one: within the work that the program allows for it, on a busy machine as well (496)
    Buf large = {0};
    buf_str(&large, "Name,Email,Phone,Birthday\n");
    for (int i = 0; i < 50000; i++) buf_fmt(&large, "Person %d,person%d@post.example,599 %06d,%d/12/1980\n", i, i, i, 1 + i % 28);
    boxed(large.p, large.n, ".csv");
    buf_free(&large);
    buf_free(&came_out);
    static const struct { int fresh, known; TableLeft left; const char *want; } says[] = {{1, 0, {0}, "Imported 1 contact"}, {2, 0, {0}, "Imported 2 contacts"}, {1, 1, {0}, "Imported 1 contact, 1 was there already"},
        {2, 3, {0}, "Imported 2 contacts, 3 were there already"}, {0, 5, {0}, "There were no new contacts in this file."}, {5, 0, {1, 0}, "Imported 5 contacts. 1 line had no name, address or number."},
        {5, 2, {3, 2}, "Imported 5 contacts, 2 were there already. 3 lines had no name, address or number. 2 addresses were left out: they work only inside their own company."},
        {0, 1, {0, 1}, "There were no new contacts in this file. 1 address was left out: it works only inside its own company."}};
    for (int i = 0; i < COUNT(says); i++) {
        char said[400], name[64], why[256] = "";
        Buf file = {0};
        buf_str(&file, "Name,Email\nAna,ana@m.example\n");
        for (int k = 0; k < says[i].left.lines; k++) buf_str(&file, ",\"\"\n,only words\n");
        for (int k = 0; k < says[i].left.exchange; k++) buf_str(&file, "Beka,/o=ExchangeLabs/ou=x/cn=abc\n");
        snprintf(name, sizeof name, "/tmp/fosta-says-XXXXXX.csv");
        int f = mkstemps(name, 4);
        CHECK(f >= 0 && write(f, file.p, file.n) == (ssize_t)file.n);
        close(f);
        fresh_now = says[i].fresh, known_now = says[i].known;
        CHECK(contacts_bring(name, why), "%s", why);
        contacts_brought(said, sizeof said);
        CHECK(!strcmp(said, says[i].want), "\n   got %s\n  want %s", said, says[i].want);
        unlink(name);
        buf_free(&file);
    }

    slips("plain", "First Name,Last Name,E-mail 1 - Value\n", "Ana#,Test,p#@post.example\n", 30, 2);
    slips("quoted", "\"First Name\",\"Last Name\",\"E-mail Address\",\"Notes\"\r\n", "\"Ana#\",\"\",\"p#@post.example\",\"a \"\"b\"\", c\"\r\n", 30, 2);
    slips("notes over lines", "Name;Notes;Email;Phone\n", "Ana#;\"one\ntwo; three\";p#@post.example;599 1#\n", 30, 2);
    slips("two columns", "Name,Email\n", "Ana#,p#@post.example\n", 30, 2);

    // What is no address (374)
    static const char words[] = "First Name,E-mail Address,E-mail Type,E-mail 2 Address\nEmpty,/o=ExchangeLabs/ou=Exchange Administrative Group/cn=Recipients/cn=abc,EX,empty@example.com\nBad,not an address,,\nAngle,Angle <angle@example.com>,SMTP,mailto:two@example.com\n";
    CHECK(TAKE(words) && n_all == 3 && left.exchange == 1 && !left.lines);
    IS(0, "Empty||||0||=empty@example.com");
    IS(1, "Bad||||0|not an address");
    IS(2, "Angle||||0||=angle@example.com|=two@example.com");
    // Lines without a person are counted, empty ones are not
    static const char holes[] = "Name,Email,City\nAna,ana@m.example,\n,,\n,,Tbilisi\n\n , ,\nBeka\n";
    CHECK(TAKE(holes) && n_all == 2 && left.lines == 1, "%d people, %d lines", n_all, left.lines);
    // Labels and categories (375)
    static const char labels[] = "First Name,Last Name,Labels,E-mail 1 - Value\nZura,One,* myContacts ::: Climbers,z1@example.com\nZura,Two,* myContacts ::: climbers ::: * starred ::: * friends,z2@example.com\nZura,Three,,\nZura,Four,* myContacts,z4@example.com\n";
    CHECK(TAKE(labels) && n_all == 6, "%d", n_all);
    if (n_all == 6) {
        CHECK(!strcmp(group_text(4), "Climbers: Zura One, Zura Two"), "%s", group_text(4));
        CHECK(!strcmp(group_text(5), "Friends: Zura Two"), "%s", group_text(5));
        CHECK(!all[0]->favorite && all[1]->favorite && !all[4]->favorite);
    }
    static const char categories[] = "\"First Name\",\"Categories\",\"E-mail Address\"\n\"Ana\",\"Work;Friends, old\",\"a@example.com\"\n\"Beka\",\"Work\",\"b@example.com\"\n";
    CHECK(TAKE(categories) && n_all == 4 && !strcmp(group_text(2), "Work: Ana, Beka"));
    CHECK(n_all == 4 && !strcmp(group_text(3), "Friends, old: Ana"));
    // Columns that have no place here are kept in the notes, but not what a program fills in for everybody
    static const char more[] = "First Name,Department,Priority,Spouse,Favourite colour,Notes,Kind,E-mail Address\nAna,Print,Normal,Beka,blue,Old friend,person,a@example.com,too many\nNino,,Normal,,,,person,n@example.com\nLuca,,High,,,,person,l@example.com\n";
    CHECK(TAKE(more) && n_all == 3);
    IS(0, "Ana||||0|Old friend/Department: Print/Spouse: Beka/Favourite colour: blue/too many|=a@example.com");
    IS(1, "Nino||||0||=n@example.com");

    // Outlook in other languages (377)
    static const char de[] = "\"Vorname\",\"Weitere Vornamen\",\"Nachname\",\"Firma\",\"Position\",\"Straße geschäftlich\",\"Ort geschäftlich\",\"Postleitzahl geschäftlich\",\"Land/Region geschäftlich\",\"Straße privat\",\"Ort privat\",\"Fax geschäftlich\",\"Telefon geschäftlich\",\"Telefon privat\",\"Mobiltelefon\",\"Geburtstag\",\"E-Mail-Adresse\",\"E-Mail-Typ\",\"E-Mail: Angezeigter Name\",\"Notizen\",\"Webseite\",\"Kategorien\",\"Priorität\",\"Telefon Assistent\"\n"
        "\"Petra\",\"\",\"Schäfer\",\"Druck GmbH\",\"Chefin\",\"Hauptstr. 5\",\"Köln\",\"50667\",\"Deutschland\",\"Gasse 1\",\"Bonn\",\"0221 9\",\"0221 1\",\"0228 2\",\"+49 171 3\",\"3.4.1984\",\"petra@example.de\",\"SMTP\",\"Petra Schäfer\",\"Notiz\",\"https://example.de\",\"Arbeit\",\"Normal\",\"\"\n";
    CHECK(TAKE(de) && n_all == 2);
    IS(0, "Petra Schäfer|Druck GmbH|Chefin||19840403|Notiz|=petra@example.de|fax=0221 9|work=0221 1|home=0228 2|mobile=+49 171 3|home=Gasse 1/Bonn|work=Hauptstr. 5/Köln 50667/Deutschland|=https://example.de");
    static const char fr[] = "\"Prénom\";\"Nom\";\"Société\";\"Rue (bureau)\";\"Ville (bureau)\";\"Code postal (bureau)\";\"Pays/Région (bureau)\";\"Téléphone (bureau)\";\"Téléphone (domicile)\";\"Tél. mobile\";\"Anniversaire\";\"Adresse de messagerie\";\"Type de messagerie\";\"Nom complet de l'adresse de messagerie\"\n"
        "\"Amélie\";\"Fournier\";\"Musée\";\"3 rue du Fil\";\"Lyon\";\"69001\";\"France\";\"04 1\";\"04 2\";\"06 3\";\"02/11/1985\";\"amelie@example.fr\";\"SMTP\";\"Amélie Fournier\"\n";
    CHECK(TAKE(fr) && n_all == 1);
    IS(0, "Amélie Fournier|Musée|||19851102||=amelie@example.fr|work=04 1|home=04 2|mobile=06 3|work=3 rue du Fil/Lyon 69001/France");
    static const char es[] = "Nombre,Apellidos,Organización,Calle del trabajo,Ciudad de trabajo,Teléfono del trabajo,Particular,Teléfono móvil,Cumpleaños,Dirección de correo electrónico,Tipo de correo electrónico\nInés,Carvalho,Correos,Calle Mayor 1,Madrid,91 1,91 2,600 3,24/5/1990,ines@example.es,SMTP\n";
    CHECK(TAKE(es) && n_all == 1);
    IS(0, "Inés Carvalho|Correos|||19900524||=ines@example.es|work=91 1|home=91 2|mobile=600 3|work=Calle Mayor 1/Madrid");
    static const char ru[] = "Имя,Отчество,Фамилия,Организация,Должность,Улица (раб. адрес),Город (раб. адрес),Рабочий телефон,Домашний телефон,Телефон переносной,День рождения,Адрес эл. почты,Тип эл. почты,Краткое имя эл. почты,Заметки\nОлена,,Шевчук,Почта,Редактор,Лесная 1,Киев,044 1,044 2,067 3,24.05.1990,olena@example.ua,SMTP,Олена,Друг\n";
    CHECK(TAKE(ru) && n_all == 1);
    IS(0, "Олена Шевчук|Почта|Редактор||19900524|Друг|=olena@example.ua|work=044 1|home=044 2|mobile=067 3|work=Лесная 1/Киев");
    static const char it[] = "Nome,Cognome,Società,Telefono (uff.),Telefono (ab.),Cellulare,Indirizzo posta elettronica\nLuca,Moretti,Poste,06 1,06 2,333 3,luca@example.it\n";
    CHECK(TAKE(it) && n_all == 1);
    IS(0, "Luca Moretti|Poste|||0||=luca@example.it|work=06 1|home=06 2|mobile=333 3");
    static const char ka[] = "სახელი,გვარი,კომპანია,მობილური,ელფოსტა,დაბადების დღე\nნინო,ბერიძე,ფოსტა,599 1,nino@example.ge,4/5/1991\n";
    CHECK(TAKE(ka) && n_all == 1);
    IS(0, "ნინო ბერიძე|ფოსტა|||19910504||=nino@example.ge|mobile=599 1");
    // Outlook in Italian, Polish and Brazilian Portuguese names home and work with other words: read as one place, the second of the two was gone without a word
    static const char it2[] = "Nome,Cognome,Qualifica,Indirizzo di lavoro,Città di lavoro,CAP di Lavoro,Nazione/Regione di lavoro,Telefono di Lavoro,Indirizzo di casa,Città di residenza,CAP di casa,Provincia di residenza,Telefono di casa,Indirizzo E-mail\nLuca,Moretti,Capo,Via Roma 1,Milano,20121,Italia,02 1,Via Po 2,Torino,10123,TO,011 2,luca@example.it\n";
    CHECK(TAKE(it2) && n_all == 1);
    IS(0, "Luca Moretti||Capo||0||=luca@example.it|work=02 1|home=011 2|home=Via Po 2/Torino, TO 10123|work=Via Roma 1/Milano 20121/Italia");
    // The address in one, no town, and the code in a column of its own: it was dropped
    static const char it3[] = "Nome,Cognome,Indirizzo di casa,Città di residenza,CAP di casa,Provincia di residenza,Indirizzo di lavoro,Indirizzo E-mail\nLuca,Moretti,\"Via Po 2, Torino\",,10123,TO,Via Roma 1,luca@example.it\n";
    CHECK(TAKE(it3) && n_all == 1);
    IS(0, "Luca Moretti||||0||=luca@example.it|home=Via Po 2, Torino/TO 10123|work=Via Roma 1");
    static const char pl[] = "Imię,Nazwisko,Firma,Ulica (biuro),Miasto (biuro),Kod pocztowy (biuro),Kraj/region (biuro),Ulica (dom),Miasto (dom),Kod pocztowy (dom),Faks służbowy,Telefon domowy,Telefon komórkowy,Adres e-mail\nEwa,Nowak,Poczta,Długa 1,Kraków,30-001,Polska,Krótka 2,Gdańsk,80-001,12 9,58 1,600 1,ewa@example.pl\n";
    CHECK(TAKE(pl) && n_all == 1);
    IS(0, "Ewa Nowak|Poczta|||0||=ewa@example.pl|fax=12 9|home=58 1|mobile=600 1|home=Krótka 2/Gdańsk 80-001|work=Długa 1/Kraków 30-001/Polska");
    static const char pt[] = "Primeiro nome,Último nome,Empresa,Rua comercial,Cidade comercial,Região/País comercial,Fone comercial,Fone de casa,Celular,Outra Rua,Outra cidade,Endereço de E-mail\nInês,Souza,Correios,Rua A 1,Recife,Brasil,81 1,81 2,81 3,Rua B 2,Olinda,ines@example.com\n";
    CHECK(TAKE(pt) && n_all == 1);
    IS(0, "Inês Souza|Correios|||0||=ines@example.com|work=81 1|home=81 2|mobile=81 3|work=Rua A 1/Recife/Brasil|other=Rua B 2/Olinda");
    static const char de2[] = "Vorname,Nachname,Weitere Straße,Weiterer Ort,Weitere Region,Weiteres Land,E-Mail-Adresse\nPetra,Schäfer,Gasse 3,Bonn,NRW,Deutschland,petra@example.de\n";
    CHECK(TAKE(de2) && n_all == 1);
    IS(0, "Petra Schäfer||||0||=petra@example.de|other=Gasse 3/Bonn, NRW/Deutschland");
    // Two columns that say the same thing of one place: both stay
    static const char both[] = "First Name,City,Home City,E-mail Address\nAna,Tbilisi,Gori,ana@example.ge\n";
    CHECK(TAKE(both) && n_all == 1);
    CHECK(strstr(all_of(all[0]), "Tbilisi") && strstr(all_of(all[0]), "Gori"));
    // All that Outlook on the web and the new Outlook write
    static const char web[] = "First Name,Middle Name,Last Name,Title,Suffix,Nickname,Given Yomi,Surname Yomi,E-mail Address,E-mail 2 Address,E-mail 3 Address,Home Phone,Home Phone 2,Business Phone,Business Phone 2,Mobile Phone,Car Phone,Other Phone,Primary Phone,Pager,Business Fax,Home Fax,Other Fax,Company Main Phone,Callback,Radio Phone,Telex,TTY/TDD Phone,IMAddress,Job Title,Department,Company,Office Location,Manager's Name,Assistant's Name,Assistant's Phone,Company Yomi,"
        "Business Street,Business City,Business State,Business Postal Code,Business Country/Region,Home Street,Home City,Home State,Home Postal Code,Home Country/Region,Other Street,Other City,Other State,Other Postal Code,Other Country/Region,Personal Web Page,Spouse,Schools,Hobby,Location,Web Page,Birthday,Anniversary,Notes\r\n"
        "Nino,,Beridze,,,Nini,,,nino@example.ge,nino@home.example,,032 1,,032 2,,599 1,,,,,032 9,,,,,,,,,Editor,Print,Post,Room 4,,,,,Rustaveli 1,Tbilisi,,0108,Georgia,Gorgasali 2,Gori,,1400,Georgia,,,,,,,,,,,https://example.ge,1990-05-24,,Friend\r\n";
    CHECK(TAKE(web) && n_all == 1);
    const char *said = all_of(all[0]);
    static const char *const PARTS[] = {"Nino Beridze|Post|Editor|Nini|19900524|", "Friend", "=nino@example.ge", "=nino@home.example", "home=032 1", "work=032 2", "mobile=599 1", "fax=032 9", "home=Gorgasali 2/Gori 1400/Georgia", "work=Rustaveli 1/Tbilisi 0108/Georgia", "=https://example.ge", "Department: Print", "Office Location: Room 4"};
    for (int i = 0; i < COUNT(PARTS); i++) { CHECK(strstr(said, PARTS[i])); if (!strstr(said, PARTS[i])) printf("  %s\n  in %s\n", PARTS[i], said); }
    // A language nobody here speaks, and no titles at all: by what stands in the columns
    static const char unknown[] = "Keresztnév;Vezetéknév;Villámposta;Szám\nAnna;Kovács;anna@example.hu;+36 30 123 45 67\nBéla;Nagy;bela@example.hu;\n";
    CHECK(TAKE(unknown) && n_all == 2);
    IS(0, "Anna Kovács||||0||=anna@example.hu|=+36 30 123 45 67");
    static const char bare[] = "Ana,Beridze,ana@example.ge\nBeka,Lomidze,beka@example.ge\n";
    CHECK(TAKE(bare) && n_all == 2);
    IS(1, "Beka Lomidze||||0||=beka@example.ge");
    static const char money[] = "Date,Text,Amount\n1,Coffee,2\n2,Paper,3\n";
    CHECK(!TAKE(money));
    // In which set it is written nobody says: by the titles, or by the names, or it is asked
    static const struct { const char *set, *text, *first; bool sure; } sets[] = {
        {"KOI8-R", "First Name,Last Name,E-mail Address\nИван,Петров,ivan@example.org\nМария,Смирнова,maria@example.org\n", "Иван Петров", true},
        {"CP1250", "First Name,Last Name,E-mail Address\nŁukasz,Wiśniewski,lw@example.org\nMałgorzata,Dąbrowska,md@example.org\n", "Łukasz Wiśniewski", true},
        {"CP932", "Name,E-mail Address\n田中 太郎,tanaka@example.org\n佐藤 花子,sato@example.org\n", "田中 太郎", true},
        {"CP1252", "Vorname,Nachname,Straße,E-Mail-Adresse\nJürgen,Groß,Hauptstraße 1,jg@example.org\n", "Jürgen Groß", true},
        {"CP1250", "First Name,Last Name,E-mail Address\nKarel,Čapek,kc@example.org\n", "Karel Čapek", false},
        {"UTF-8", "First Name,Last Name,E-mail Address\nKarel,Čapek,kc@example.org\n", "Karel Čapek", true}};
    for (int i = 0; i < COUNT(sets); i++) {
        iconv_t cd = iconv_open(sets[i].set, "UTF-8");
        char *in = (char *)sets[i].text, raw[2000], *o = raw;
        size_t rest = strlen(in), room = sizeof raw;
        CHECK(cd != (iconv_t)-1 && iconv(cd, &in, &rest, &o, &room) != (size_t)-1);
        iconv_close(cd);
        CHECK(take(raw, (size_t)(o - raw), false) && n_all > 0 && vcard_sure == sets[i].sure);
        if (sets[i].sure) CHECK(str_eq(all[0]->name, sets[i].first));
        else { // the person says which
            Buf as = {0};
            buf_str(&as, VCARD_AS ":cp1250\r\n"), buf_add(&as, raw, (size_t)(o - raw));
            CHECK(take(as.p, as.n, false) && vcard_sure && str_eq(all[0]->name, sets[i].first));
            buf_free(&as);
        }
    }
    CHECK(contacts_file("a.CSV") && contacts_file("a.ldif") && contacts_file("x.vcf") && !contacts_file("a.txt"));
    drop();
    printf(bad ? "%d failures\n" : "tables ok\n", bad);
    return bad != 0;
}
