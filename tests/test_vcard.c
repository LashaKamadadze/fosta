// uses: base/base.c base/json.c pim/vcard.c pim/ics_line.c pim/mime_code.c pim/charset.c draw/image*.c draw/inflate.c
#include "base/json.h"
#include "pim/pim.h"
#include "pim/mime_code.h"
#include "whole_card.h"
#include <iconv.h>
#include <time.h>

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
static void same(const char *got, const char *want, const char *what, int line) {
    checks++;
    if (got && want ? !strcmp(got, want) : got == want) return;
    bad++;
    printf("line %d, %s:\n  got  %s\n  want %s\n", line, what, got ? got : "(null)", want ? want : "(null)");
}
#define SAME(got, want) same(got, want, #got, __LINE__)
static void drop_all(Contact **v, int n) {
    for (int i = 0; i < n; i++) {
        Contact *c = v[i];
        free(c->name); free(c->company); free(c->title); free(c->nickname); free(c->notes);
        for (int k = 0; k < c->emails.n; k++) { free(c->emails.v[k].label); free(c->emails.v[k].value); }
        for (int k = 0; k < c->phones.n; k++) { free(c->phones.v[k].label); free(c->phones.v[k].value); }
        for (int k = 0; k < c->addresses.n; k++) { free(c->addresses.v[k].label); free(c->addresses.v[k].value); }
        for (int k = 0; k < c->links.n; k++) { free(c->links.v[k].label); free(c->links.v[k].value); }
        vec_free(&c->emails); vec_free(&c->phones); vec_free(&c->addresses); vec_free(&c->links); vec_free(&c->members);
        if (c->photo) image_free(c->photo);
        free(c->card);
        free(c);
    }
    free(v);
}
#define PNG "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8Dwn4EIAAAwAgH+8yhLJAAAAABJRU5ErkJggg=="

static void test_apple(void) {
    static const char s[] =
        "BEGIN:VCARD\r\nVERSION:3.0\r\nPRODID:-//Apple Inc.//macOS 14//EN\r\nN:Beridze;Nino;Maria;Dr.;\r\nFN:Dr. Nino Maria Beridze\r\nNICKNAME:Nini\r\nORG:Post\\, Ltd;Letters;\r\nTITLE:Director\r\n"
        "EMAIL;type=INTERNET;type=HOME:home@x.ge\r\nEMAIL;type=INTERNET;type=WORK;type=pref:work@x.ge\r\nitem1.EMAIL;type=INTERNET:boat@x.ge\r\nitem1.X-ABLabel:Boat\r\n"
        "TEL;type=CELL;type=VOICE;type=pref:+995 599 12 34 56\r\nTEL;type=HOME;type=FAX:123\r\nitem2.TEL:456\r\nitem2.X-ABLabel:_$!<Main>!$_\r\n"
        "item3.ADR;type=HOME;type=pref:;;12 Rustaveli Ave\\nFlat 3;Tbilisi;;0108;Georgia\r\nitem3.X-ABADR:ge\r\nitem4.URL;type=pref:https\\://x.ge\r\nitem4.X-ABLabel:_$!<HomePage>!$_\r\n"
        "X-SOCIALPROFILE;type=twitter:https://twitter.com/nini\r\nBDAY;X-APPLE-OMIT-YEAR=1604:1604-04-15\r\nNOTE:one\\ntwo\\, three\\;\r\nPHOTO;ENCODING=b;TYPE=PNG:" "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUl\r\n"
        "  EQVR42mP8z8Dwn4EIAAAwAgH+8yhLJAAAAABJRU5ErkJggg==\r\nCATEGORIES:friends,starred\r\nEND:VCARD\r\n";
    Contact **v;
    CHECK(vcard_parse(s, strlen(s), &v) == 2 && v[1]->is_group && v[1]->members.n == 1 && v[1]->members.v[0] == -1); SAME(v[1]->name, "friends"); // a category is a group
    Contact *c = v[0];
    SAME(c->name, "Dr. Nino Maria Beridze"); SAME(c->nickname, "Nini"); SAME(c->company, "Post, Ltd, Letters"); SAME(c->title, "Director"); SAME(c->notes, "one\ntwo, three;");
    CHECK(c->emails.n == 3); SAME(c->emails.v[0].value, "work@x.ge"); SAME(c->emails.v[0].label, "work"); SAME(c->emails.v[1].label, "home"); SAME(c->emails.v[2].label, "Boat");
    CHECK(c->phones.n == 3); SAME(c->phones.v[0].label, "mobile"); SAME(c->phones.v[1].label, "homefax"); SAME(c->phones.v[2].label, "main");
    CHECK(c->addresses.n == 1); SAME(c->addresses.v[0].value, "12 Rustaveli Ave\nFlat 3\nTbilisi 0108\nGeorgia"); SAME(c->addresses.v[0].label, "home");
    CHECK(c->links.n == 2); SAME(c->links.v[0].value, "https://x.ge"); SAME(c->links.v[0].label, "home"); SAME(c->links.v[1].label, "twitter");
    CHECK(c->birthday == 415 && c->favorite); CHECK(c->photo && ((Image *)c->photo)->w == 1);
    // Out in all three versions, and in again
    static const int versions[] = {21, 30, 40};
    for (int i = 0; i < 3; i++) {
        Buf b = {0};
        Contact **w;
        vcard_write_version((const Contact *const *)v, 1, versions[i], &b);
        for (const char *l = b.p; *l;) { size_t n = strcspn(l, "\n"); CHECK(n && n <= 78 && l[n - 1] == '\r'); l += n + 1; }
        CHECK(vcard_parse(b.p, b.n, &w) == 1);
        Contact *d = w[0];
        SAME(d->name, c->name); SAME(d->nickname, c->nickname); SAME(d->company, c->company); SAME(d->title, c->title); SAME(d->notes, c->notes);
        CHECK(d->emails.n == 3 && d->phones.n == 3 && d->links.n == 2 && d->addresses.n == 1 && d->birthday == 415 && d->favorite && d->photo);
        for (int k = 0; k < 3; k++) { SAME(d->emails.v[k].value, c->emails.v[k].value); SAME(d->emails.v[k].label, c->emails.v[k].label); SAME(d->phones.v[k].value, c->phones.v[k].value); SAME(d->phones.v[k].label, c->phones.v[k].label); }
        SAME(d->addresses.v[0].value, c->addresses.v[0].value); SAME(d->links.v[1].label, "twitter");
        if (d->photo) CHECK(((Image *)d->photo)->px[0] == ((Image *)c->photo)->px[0]);
        drop_all(w, 1);
        buf_free(&b);
    }
    drop_all(v, 2);
}
// What somebody is called where his link leads, in a card of a program that knows nothing of RFC 9555
static void test_users(void) {
    static const char s[] = "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Nino\r\nX-SOCIALPROFILE;type=twitter;x-user=nini:https://twitter.com/42 \r\nIMPP;X-SERVICE-TYPE=Skype;X-USER=nino.s:skype:77\r\n"
        "X-SOCIALPROFILE;type=facebook:https://fb.example/x\r\nX-SOCIALPROFILE;type=flickr;x-user=kiln:\r\nEND:VCARD\r\n";
    Contact **v;
    CHECK(vcard_parse(s, strlen(s), &v) == 1 && v[0]->links.n == 3);
    CHECK(v[0]->card && strstr(v[0]->card, "\"@type\":\"" VCARD_BESIDE "\"") && strstr(v[0]->card, "\"user\":\"nini\",\"uri\":\"https://twitter.com/42\"") && strstr(v[0]->card, "\"service\":\"Skype\",\"user\":\"nino.s\"") && !strstr(v[0]->card, "fb.example"));
    SAME(v[0]->notes, "flickr: kiln");
    Buf b = {0};
    vcard_write((const Contact *const *)v, 1, &b); // it is no card, and the fields are written
    CHECK(strstr(b.p, "FN:Nino") && !strstr(b.p, "PROP-ID"));
    buf_free(&b);
    drop_all(v, 1);
    // Of a card of RFC 9555 that another program has written the categories are groups, as of any other card, and stay words of it as well. As we write it, they are words
    static const char t[] = "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:Nino\r\nEMAIL;PROP-ID=e1:n@x.ge\r\nCATEGORIES:Kiln,Choir\r\nEND:VCARD\r\n";
    CHECK(vcard_parse(t, strlen(t), &v) == 3 && v[1]->is_group && v[2]->is_group && v[1]->members.n == 1 && v[0]->card && strstr(v[0]->card, "\"Choir\":true"));
    for (int version = 30; version <= 40; version += 10) {
        Contact **w;
        vcard_write_version((const Contact *const *)v, 1, version, &b);
        CHECK(strstr(b.p, "CATEGORIES:Kiln,Choir") && vcard_parse(b.p, b.n, &w) == 1 && strstr(w[0]->card, "\"keywords\":{\"Kiln\":true,\"Choir\":true}"));
        drop_all(w, 1);
        buf_free(&b);
    }
    drop_all(v, 3);
}
// Nothing is dropped without a word: what has no field here goes to the notes under its name (745)
static void test_everything(void) {
    static const char s[] =
        "BEGIN:VCARD\r\nVERSION:3.0\r\nPRODID:-//Apple Inc.//iPhone OS 17.0//EN\r\nREV:2024-01-01T00:00:00Z\r\nN:Beridze;Nino;Maria;;\r\nFN:Nino Beridze\r\nORG:Post\r\nORG:Choir\r\nTITLE:Director\r\nROLE:Singer\r\nNICKNAME:Nini\r\nNICKNAME:Nina\r\n"
        "NOTE:one\r\nNOTE:two\r\nitem1.X-ABDATE;type=pref:2015-06-07\r\nitem1.X-ABLabel:_$!<Anniversary>!$_\r\nitem2.X-ABRELATEDNAMES:Giorgi\r\nitem2.X-ABLabel:_$!<Spouse>!$_\r\nANNIVERSARY:20150607\r\nRELATED;TYPE=emergency:tel:112\r\n"
        "X-PHONETIC-FIRST-NAME:Neeno\r\nGENDER:F\r\nTZ:+04:00\r\nGEO:41.7;44.8\r\nX-SHOE-SIZE:38\r\nX-ANDROID-CUSTOM:vnd.android.cursor.item/contact_event;2020-02-02;1;;;;\r\nPHOTO;VALUE=uri:https://x.example/n.jpg\r\nKEY;ENCODING=b:AAAA\r\n"
        "BDAY;VALUE=text:circa 1800\r\nTEL;TYPE=WORK:+1 555 123 4567\r\nTEL;TYPE=FAX:+1 555 123 4567\r\nTEL;TYPE=WORK:+1 555 123 4567\r\nX-MS-OL-DEFAULT-POSTAL-ADDRESS:0\r\nX-ABUID:7\r\nCATEGORIES:myContacts,Climbers\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Gio\r\nCATEGORIES:climbers,Post\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:3.0\r\nURL:https://only.example\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:2.1\r\nLABEL;HOME;ENCODING=QUOTED-PRINTABLE:Street 1=0D=0ATown\r\nEND:VCARD\r\n";
    Contact **v;
    int n = vcard_parse(s, strlen(s), &v);
    CHECK(n == 6);
    SAME(v[0]->notes, "one\ntwo\nCompany: Choir\nNickname: Nina\nAnniversary: 2015-06-07\nSpouse: Giorgi\nAnniversary: 20150607\nEmergency: tel:112\nPhonetic first name: Neeno\nGender: F\nTz: +04:00\nGeo: 41.7, 44.8\nShoe size: 38\nContact event: 2020-02-02\n"
        "Photo: https://x.example/n.jpg\nKey: left out\nBirthday: circa 1800\nName: Nino Maria Beridze\nRole: Singer");
    SAME(v[0]->name, "Nino Beridze"); SAME(v[0]->company, "Post"); SAME(v[0]->title, "Director");
    CHECK(v[0]->phones.n == 2); SAME(v[0]->phones.v[0].label, "work"); SAME(v[0]->phones.v[1].label, "fax");
    SAME(v[2]->name, "https://only.example"); CHECK(v[2]->links.n == 1); SAME(v[3]->name, "Street 1"); CHECK(v[3]->addresses.n == 1);
    CHECK(v[4]->is_group && v[4]->members.n == 2 && v[4]->members.v[1] == -2 && v[5]->is_group && v[5]->members.n == 1); SAME(v[4]->name, "Climbers"); SAME(v[5]->name, "Post");
    // Out and in again it says the same, once
    Buf b = {0};
    Contact **w;
    vcard_write((const Contact *const *)v, 1, &b);
    CHECK(vcard_parse(b.p, b.n, &w) == 1); SAME(w[0]->notes, v[0]->notes); CHECK(w[0]->phones.n == 2);
    drop_all(w, 1); drop_all(v, n);
    buf_free(&b);
}
// A file that does not say its character set (969): it is found out where there is no doubt, else vcard_set says that the person has to look
static bool reads(const char *set, const char *names, bool twice, char read[600]) { // names: one to a card, "Given Family"; true: it is sure
    Buf plain = {0}, raw = {0};
    Contact **v;
    for (const char *p = names; *p;) {
        const size_t k = strcspn(p, "|"), first = strcspn(p, " |");
        buf_fmt(&plain, "BEGIN:VCARD\r\nVERSION:2.1\r\nN:%.*s;%.*s\r\n", (int)(k > first ? k - first - 1 : 0), p + MIN(first + 1, k), (int)first, p);
        if (twice) buf_fmt(&plain, "FN:%.*s\r\n", (int)k, p);
        buf_str(&plain, "TEL:1\r\nEND:VCARD\r\n");
        p += k + (p[k] == '|');
    }
    iconv_t cd = iconv_open(set, "UTF-8");
    char *in = plain.p, out[8192], *o = out;
    size_t left = plain.n, room = sizeof out;
    CHECK(cd != (iconv_t)-1 && iconv(cd, &in, &left, &o, &room) != (size_t)-1);
    iconv_close(cd);
    buf_add(&raw, out, (size_t)(o - out));
    const int n = vcard_parse(raw.p, raw.n, &v);
    const bool sure = vcard_set()->sure;
    *read = 0;
    for (int i = 0; i < n; i++) snprintf(read + strlen(read), 600 - strlen(read), "%s%s", i ? "|" : "", v[i]->name);
    drop_all(v, n);
    if (!sure) { // the person says which it is: a line before the first card
        static const char *const ours[][2] = {{"CP1250", "cp1250"}, {"CP1251", "cp1251"}, {"KOI8-R", "koi8r"}, {"CP1254", "cp1254"}, {"GB18030", "gb18030"}, {"ISO-8859-2", "iso88592"}, {"CP1252", "cp1252"}};
        for (int i = 0; i < COUNT(ours); i++) if (str_eq(ours[i][0], set)) {
            Buf again = {0};
            char now[600] = "";
            buf_fmt(&again, VCARD_AS ":%s\r\n", ours[i][1]);
            buf_add(&again, raw.p, raw.n);
            const int k = vcard_parse(again.p, again.n, &v);
            for (int j = 0; j < k; j++) snprintf(now + strlen(now), sizeof now - strlen(now), "%s%s", j ? "|" : "", v[j]->name);
            CHECK(vcard_set()->sure); SAME(now, names);
            drop_all(v, k);
            buf_free(&again);
        }
    }
    buf_free(&plain); buf_free(&raw);
    return sure;
}
static void test_sets(void) {
    static const char *const sure[][2] = {
        {"KOI8-R", "Иван Петров|Мария Смирнова|Олег Кузнецов"}, {"CP866", "Иван Петров|Мария Смирнова|Олег Кузнецов"}, {"CP1251", "Иван Петров|Мария Смирнова"}, {"ISO-8859-5", "Иван Петров|Мария Смирнова|Олег Кузнецов"},
        {"CP1251", "Олексій Коваленко|Євген Їжак"}, {"CP1253", "Γιώργος Παπαδόπουλος|Μαρία Νικολάου"}, {"ISO-8859-7", "Γιώργος Παπαδόπουλος|Μαρία Νικολάου"}, {"CP1250", "Łukasz Wiśniewski|Małgorzata Dąbrowska"},
        {"ISO-8859-2", "Łukasz Wiśniewski|Małgorzata Dąbrowska"}, {"CP1250", "László Szűcs|Ernő Kovács"}, {"CP1254", "Ayşe Yılmaz|Mustafa Öztürk|Çağlar Şahin"}, {"CP1257", "Jānis Bērziņš|Līga Kalniņa"},
        {"CP1252", "Jürgen Groß|François Lefèvre"}, {"CP1252", "José Müller"}, {"CP1255", "דוד כהן|שרה לוי"}, {"CP1256", "محمد أحمد|فاطمة علي"}, {"CP932", "太郎 田中|花子 佐藤"}, {"EUC-JP", "太郎 田中|花子 佐藤"},
        {"CP949", "철수 김|영희 이|지성 박"}, {"GB18030", "伟 王|德华 刘|震华 欧阳"}, {"BIG5", "志明 陳|美玲 林"}, {"UTF-8", "Şule Yıldız|Иван Петров|Jan Kamiński|철수 김"}};
    char is[600];
    for (int i = 0; i < COUNT(sure); i++) for (int twice = 0; twice < 2; twice++) {
        const bool ok = reads(sure[i][0], sure[i][1], twice, is);
        if (!ok || !str_eq(is, sure[i][1])) printf("%s %s: %s%s\n", sure[i][0], sure[i][1], is, ok ? "" : " (not sure)");
        CHECK(ok); SAME(is, sure[i][1]);
    }
    // Too little to go by: however it is read, the person is asked. Twice the same is no more than once
    static const char *const unsure[][2] = {{"CP1250", "Jan Kamiński"}, {"CP1250", "Jan Kamiński|Ewa Jasińska"}, {"CP1254", "Emre Şahin"}, {"CP1250", "Karel Čapek"}, {"GB18030", "伟 张"}, {"CP1251", "Ян Ли"}};
    for (int i = 0; i < COUNT(unsure); i++) for (int twice = 0; twice < 2; twice++) {
        const bool ok = reads(unsure[i][0], unsure[i][1], twice, is);
        if (ok && !str_eq(is, unsure[i][1])) printf("%s %s: sure of %s\n", unsure[i][0], unsure[i][1], is);
        CHECK(!ok || str_eq(is, unsure[i][1]));
    }
    // UTF-8 with one broken line stays UTF-8
    Contact **v;
    static const char torn[] = "BEGIN:VCARD\r\nFN:Иван Петров\r\nEND:VCARD\r\nBEGIN:VCARD\r\nFN:Мария Смирно\xD0\r\nEND:VCARD\r\n";
    CHECK(vcard_parse(torn, sizeof torn - 1, &v) == 2 && vcard_set()->sure); SAME(v[0]->name, "Иван Петров"); SAME(v[1]->name, "Мария Смирно\uFFFD");
    drop_all(v, 2);
}
static void test_old(void) {
    static const char s[] = // Outlook and old telephones
        "BEGIN:VCARD\nVERSION:2.1\nN;LANGUAGE=ru;CHARSET=windows-1251:\xCF\xE5\xF2\xF0\xEE\xE2;\xC8\xE2\xE0\xED\nFN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:=E1=83=9C=E1=83=98=\n=E1=83=9C=E1=83=9D\n"
        "TEL;CELL;VOICE:+995 1\nTEL;WORK;FAX:2\nEMAIL;PREF;INTERNET:a@x.ge\nADR;WORK;ENCODING=QUOTED-PRINTABLE:;;Street 1=0D=0AFloor 2;Town;Region;123;Land\nBDAY:19960415\nAGENT:\nBEGIN:VCARD\nFN:Agent\nEND:VCARD\n"
        "PHOTO;PNG;BASE64:\n " PNG "\n\nNOTE;ENCODING=QUOTED-PRINTABLE:a=3Db\nEND:VCARD\nBEGIN:VCARD\nVERSION:2.1\nN:\xCF\xE5\xF2\xF0\xEE\xE2;X\nEND:VCARD\nBEGIN:VCARD\nEND:VCARD\nBEGIN:VCARD\nEMAIL:only@x.ge";
    Contact **v;
    int n = vcard_parse(s, strlen(s), &v);
    CHECK(n == 3);
    SAME(v[0]->name, "ნინო"); SAME(v[0]->phones.v[0].label, "mobile"); SAME(v[0]->phones.v[1].label, "workfax"); SAME(v[0]->notes, "a=b\nName: Иван Петров"); CHECK(v[0]->birthday == 19960415 && v[0]->photo);
    SAME(v[0]->addresses.v[0].value, "Street 1\nFloor 2\nTown, Region 123\nLand"); SAME(v[0]->emails.v[0].label, "");
    SAME(v[1]->name, "X Петров"); SAME(v[2]->name, "only@x.ge");
    drop_all(v, n);
    static const char late[] =
        "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:A\r\nUID:urn:uuid:1\r\nBDAY:--0229\r\nTEL;VALUE=uri;TYPE=\"voice,cell\":tel:+1-555\r\nEMAIL;PREF=1;TYPE=work:a@x.ge\r\nPHOTO:data:image/png;base64," PNG "\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:B\r\nEMAIL:b@x.ge\r\nPHOTO;VALUE=uri:https://x.ge/spy.png\r\nIMPP:xmpp:b@x.ge\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:4.0\r\nKIND:group\r\nFN:All\r\nMEMBER:urn:uuid:1\r\nMEMBER:mailto:b@x.ge\r\nMEMBER:urn:uuid:9\r\nEND:VCARD\r\n";
    n = vcard_parse(late, strlen(late), &v);
    CHECK(n == 3); CHECK(v[0]->birthday == 229 && v[0]->photo); SAME(v[0]->phones.v[0].value, "+1-555"); SAME(v[0]->phones.v[0].label, "mobile"); CHECK(!v[1]->photo);
    CHECK(v[2]->is_group && v[2]->members.n == 2 && v[2]->members.v[0] == -1 && v[2]->members.v[1] == -2);
    // Groups find their members again
    for (int i = 0; i < n; i++) v[i]->id = 10 + i;
    v[2]->members.v[0] = 10; v[2]->members.v[1] = 11;
    for (int version = 30; version <= 40; version += 10) {
        Buf b = {0};
        Contact **w;
        vcard_write_version((const Contact *const *)v, n, version, &b);
        CHECK(vcard_parse(b.p, b.n, &w) == 3 && w[2]->is_group && w[2]->members.n == 2 && w[2]->members.v[1] == -2 && w[0]->birthday == 229);
        drop_all(w, 3);
        buf_free(&b);
    }
    drop_all(v, n);
}
static u32 seed = 3;
static u32 rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void test_noise(void) {
    static const char *const bits[] = {"BEGIN:VCARD\n", "END:VCARD\n", "N:", "FN:", "ORG:", "ADR;", "HOME", ";TYPE=", "ENCODING=b", "ENCODING=QUOTED-PRINTABLE:", "CHARSET=utf-7:", "=C3", "=\n", "\\", ";", ",", ":", "\n ", "\n",
        "item1.EMAIL:a", "item1.X-ABLabel:_$!<", ">!$_\n", "BDAY:", "--04", "1999-12-31", "PHOTO;ENCODING=b:", PNG, "MEMBER:", "UID:", "a@b", "\"", "^n", "TEL;PREF:1", "EMAIL;PREF:2\n", "KIND:group\n", "\xE1\x83", "data:image/png;base64,",
        "item1.ADR;PROP-ID=", "a1", ";PROP-ID=1", "\nJSPROP;JSPTR=", "emails/1/", "a1/b", "~", "{\"a\":[1,", "null", "}", "]", "RELATED;TYPE=", "N:;;", "ORG;PROP-ID=:;", "BDAY;PROP-ID=b:", "ANNIVERSARY:", "T101010Z", "X-Y;VALUE=text:", "URL;SERVICE-TYPE=", "HOBBY;LEVEL=low;INDEX=-9:", "PREF=x"};
    Buf b = {0}, o = {0};
    for (int i = 0; i < 30000; i++) {
        b.n = 0;
        buf_str(&b, "BEGIN:VCARD\n");
        for (int k = (int)(rnd() % 40); k > 0; k--) if (rnd() % 10) buf_str(&b, bits[rnd() % COUNT(bits)]); else buf_ch(&b, (char)rnd());
        char *exact = malloc(b.n);
        memcpy(exact, b.p, b.n);
        Contact **v;
        int n = vcard_parse(exact, b.n, &v);
        free(exact);
        o.n = 0;
        vcard_write_version((const Contact *const *)v, n, 21 + (int)(rnd() % 3) * 9 + (rnd() % 2), &o);
        drop_all(v, n);
    }
    buf_free(&b);
    buf_free(&o);
}
// A picture that is nothing but its size, and what it costs to have many of them in one file
static void chunk(Buf *b, const char *name, const void *p, size_t n) {
    u8 be[4] = {(u8)(n >> 24), (u8)(n >> 16), (u8)(n >> 8), (u8)n};
    buf_add(b, be, 4);
    size_t at = b->n;
    buf_add(b, name, 4);
    buf_add(b, p, n);
    u32 crc = crc32_of(b->p + at, b->n - at, 0);
    buf_add(b, (u8[]){(u8)(crc >> 24), (u8)(crc >> 16), (u8)(crc >> 8), (u8)crc}, 4);
}
static void empty_png(int w, int h, Buf *png) { // 1 bit a pixel
    size_t raw = (size_t)(w / 8 + 1) * (size_t)h;
    u8 *zero = xcalloc(raw, 1), head[13] = {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w, (u8)(h >> 24), (u8)(h >> 16), (u8)(h >> 8), (u8)h, 1, 0, 0, 0, 0};
    Buf z = {0};
    zlib_deflate(zero, raw, &z);
    buf_add(png, "\x89PNG\r\n\x1a\n", 8);
    chunk(png, "IHDR", head, 13);
    chunk(png, "IDAT", z.p, z.n);
    chunk(png, "IEND", "", 0);
    free(zero);
    buf_free(&z);
}
static int photos(int cards, int w, int h, double *seconds, int *side) {
    Buf png = {0}, code = {0}, b = {0};
    empty_png(w, h, &png);
    mime_b64_lines(png.p, png.n, "", &code);
    for (int i = 0; i < cards; i++) buf_fmt(&b, "BEGIN:VCARD\r\nFN:Card %d\r\nPHOTO;ENCODING=b;TYPE=PNG:%s\r\nEND:VCARD\r\n", i, code.p);
    Contact **v;
    struct timespec t0, t1;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
    int n = vcard_parse(b.p, b.n, &v), got = 0;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
    *seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    *side = 0;
    CHECK(n == cards); // the cards are all there, whatever became of their photos
    for (int i = 0; i < n; i++) { const Image *im = v[i]->photo; if (im) got++, *side = MAX(*side, MAX(im->w, im->h)); }
    drop_all(v, n);
    buf_free(&png); buf_free(&code); buf_free(&b);
    return got;
}
static void test_photos(void) {
    double s;
    int side, got = photos(500, 96, 96, &s, &side);
    CHECK(got == 500 && side == 96);
    got = photos(1, 3000, 2000, &s, &side);
    CHECK(got == 1 && side == 576); // 576 x 384 covers a stamp
    got = photos(1, 6000, 8, &s, &side);
    CHECK(got == 1 && side <= 1024);
    got = photos(60, 8000, 8000, &s, &side);
    printf("60 cards that say 8000 x 8000: %d photos, %.1f s\n", got, s);
#ifdef __SANITIZE_ADDRESS__
    enum { MOST = 40 }; // five at rest
#else
    enum { MOST = 5 }; // one at rest. A second for each of them would be sixty
#endif
    CHECK(got < 60 && side <= 1024 && s < MOST);
}
static void test_lines(void) { // hostile text stays inside its own line, in each version
    char x[] = "Eve\r\nX-EVIL:1\nX-EVIL:2";
    Contact c = {.name = x, .company = x, .title = x, .nickname = x, .notes = x};
    vec_push(&c.emails, ((Field){x, x})); vec_push(&c.phones, ((Field){x, x})); vec_push(&c.links, ((Field){x, x})); vec_push(&c.addresses, ((Field){x, x}));
    const Contact *p = &c;
    for (int i = 0; i < 3; i++) {
        Buf b = {0};
        vcard_write_version(&p, 1, (const int[]){21, 30, 40}[i], &b);
        for (const char *e = b.p; (e = strstr(e, "\nX-EVIL")); e++) CHECK(e - b.p > 1 && e[-2] == '='); // 2.1 breaks a line so, and joins it again
        Contact **back;
        CHECK(vcard_parse(b.p, b.n, &back) == 1 && back[0]->emails.n == 1 && back[0]->phones.n == 1 && str_starts(back[0]->name, "Eve"));
        vcard_contact_free(back[0]); free(back);
        buf_free(&b);
    }
    vec_free(&c.emails); vec_free(&c.phones); vec_free(&c.links); vec_free(&c.addresses);
}
static void test_preferred(void) { // the address he likes best comes first, for that one is written to; 4.0 counts them (965)
    static const char S[] = "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:Ana\r\nEMAIL;PREF=2:second@x.example\r\nEMAIL:third@x.example\r\nEMAIL;PREF=1:first@x.example\r\nEND:VCARD\r\n";
    Contact **v;
    CHECK(vcard_parse(S, sizeof S - 1, &v) == 1 && v[0]->emails.n == 3);
    SAME(v[0]->emails.v[0].value, "first@x.example"); SAME(v[0]->emails.v[1].value, "second@x.example");
    vcard_contact_free(v[0]); free(v);
}
static Buf came; // the file of the photo
static bool as_it_came(const void *im, Buf *file) { buf_add(file, came.p, came.n); return im != NULL; }
static void test_photo_file(void) { // a photo whose file is at hand is written as it came, and not packed anew; other kinds as before
    u32 px[24 * 24];
    for (int i = 0; i < 24 * 24; i++) px[i] = 0xFF000000u | (u32)i * 40503u;
    for (int kind = 0; kind < 3; kind++)
        for (int i = 0; i < 3; i++) {
            Buf b = {0}, code = {0};
            Contact c = {.name = "Ana", .photo = image_new(24, 24)};
            const Contact *p = &c;
            memcpy(((Image *)c.photo)->px, px, sizeof px);
            came.n = 0;
            if (!kind) jpeg_encode(px, 24, 24, 24, 90, &came); else if (kind == 1) png_encode(px, 24, 24, 24, &came); else buf_str(&came, "GIF89a and more, which not every program reads");
            vcard_write_with(&p, 1, (const int[]){21, 30, 40}[i], as_it_came, &b);
            mime_b64_lines(came.p, came.n, "", &code);
            Buf flat = {0};
            for (const char *s = b.p; *s; s++) if (!strchr("\r\n ", *s)) buf_ch(&flat, *s);
            CHECK((strstr(flat.p, code.p) != NULL) == (kind < 2));
            CHECK((str_ifind(flat.p, "jpeg") != NULL) == (kind == 0) && (str_ifind(flat.p, "png") != NULL) == (kind > 0));
            Contact **back;
            CHECK(vcard_parse(b.p, b.n, &back) == 1 && back[0]->photo && ((Image *)back[0]->photo)->w == 24);
            vcard_contact_free(back[0]); free(back);
            image_free(c.photo); buf_free(&b); buf_free(&code); buf_free(&flat);
        }
    buf_free(&came);
}
static void test_categories(void) { // as many as there are cards: each is a group, and nobody falls out of one
    enum { N = 3000 };
    Buf b = {0};
    for (int i = 0; i < N; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Member %d\r\nCATEGORIES:Kiln %d,ALL,%s\r\nEND:VCARD\r\n", i, i, i % 2 ? "odd" : "Odd");
    Contact **v;
    int n = vcard_parse(b.p, b.n, &v), groups = 0, all = 0, odd = 0, one = 0;
    for (int i = 0; i < n; i++) if (v[i]->is_group) { groups++; if (str_eq(v[i]->name, "ALL")) all = v[i]->members.n; else if (str_ieq(v[i]->name, "odd")) odd += v[i]->members.n; else one += v[i]->members.n == 1; }
    CHECK(n == N + N + 2 && groups == N + 2 && all == N && odd == N && one == N);
    for (int i = 0; i < n; i++) vcard_contact_free(v[i]);
    free(v), b.n = 0;
    // And in one card, also one with a very long name
    buf_str(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:One\r\nCATEGORIES:");
    for (int i = 0; i < 300; i++) buf_ch(&b, 'x');
    for (int i = 0; i < 120; i++) buf_fmt(&b, ",C%d", i);
    buf_str(&b, "\r\nEND:VCARD\r\n");
    n = vcard_parse(b.p, b.n, &v), groups = 0;
    for (int i = 0; i < n; i++) groups += v[i]->is_group && v[i]->members.n == 1;
    CHECK(groups == 121);
    for (int i = 0; i < n; i++) vcard_contact_free(v[i]);
    free(v), buf_free(&b);
}
// ── The whole card: what a server keeps of somebody and is not shown here ──
static bool whole_comes_back(const char *json, int version, Buf *file) { // out and in again
    Contact c = {.name = "Somebody", .card = (char *)json};
    const Contact *p = &c;
    Contact **v = NULL;
    Arena a = {0};
    Buf why = {0};
    file->n = 0;
    vcard_write_with(&p, 1, version, NULL, file);
    char *exact = malloc(file->n);
    memcpy(exact, file->p, file->n);
    const int n = vcard_parse(exact, file->n, &v);
    free(exact);
    const Json *was = json_parse(&a, json, strlen(json)), *is = n == 1 && v[0]->card ? json_parse(&a, v[0]->card, strlen(v[0]->card)) : NULL;
    const bool same_ = n == 1 && (is || !v[0]->card) && (!is || as_said(was, is, 0, &why)) && vcard_set()->sure;
    if (!same_) printf("%d cards, %s\n%s\n%s\n", n, why.p ? why.p : "", json, file->p);
    for (int i = 0; i < n; i++) vcard_contact_free(v[i]);
    free(v), arena_free(&a), buf_free(&why);
    return same_;
}
static void test_whole(void) {
    Buf b = {0};
    for (int version = 30; version <= 40; version += 10) CHECK(whole_comes_back(WHOLE_CARD, version, &b));
    // Other programs find what they know in its own line, whatever the folding
    Contact c = {.name = "Dr. Nino Maria Beridze", .card = (char *)WHOLE_CARD};
    const Contact *p = &c;
    Buf flat = {0};
    b.n = 0;
    vcard_write(&p, 1, &b);
    for (const char *l = b.p; *l;) { const size_t n = strcspn(l, "\n"); CHECK(n && n <= 76 && l[n - 1] == '\r'); l += n + 1; }
    for (const char *s = b.p; *s; s++) if (!strncmp(s, "\r\n ", 3)) s += 2; else buf_ch(&flat, *s);
    static const char *const lines[] = {"FN:Dr. Nino Maria Beridze\r\n", "N:Beridze;Nino;Maria;Dr.;\r\n", "ORG;PROP-ID=o1:Post\\, Ltd\\; Tbilisi;Letters;Stamps\r\n", "ORG;PROP-ID=o2;TYPE=HOME:Choir\r\n", "TITLE;PROP-ID=t1:Director\r\n", "ROLE;PROP-ID=t2:Singer\r\n",
        "EMAIL;PROP-ID=e1;TYPE=INTERNET,HOME,PREF;PREF=1:home@x.example\r\n", "item1.EMAIL;PROP-ID=e2;TYPE=INTERNET,WORK:work@x.example\r\nitem1.X-ABLabel:Boat\\, blue\r\n", "TEL;PROP-ID=p1;TYPE=CELL,TEXT,PREF;PREF=1:+995-599-12-34-56\r\n",
        "NOTE;PROP-ID=n2:a second one\r\n", "BDAY;PROP-ID=b1:1990-05-24\r\n", "RELATED;TYPE=spouse,friend;VALUE=uri:urn:uuid:f81d4fae-7dec-11d0-a765-00a0c91e6bf6\r\n", "HOBBY;PROP-ID=i2;LEVEL=low:reading\r\n", "URL;PROP-ID=s1;SERVICE-TYPE=Mastodon;USERNAME=@nini@x.example:https://x.example/@nini\r\n",
        "TIMEZONE", ":;3;12 Rustaveli Ave;Tbilisi;;0108;Georgia\r\n", "ADR;PROP-ID=a2;TYPE=WORK:;;Somewhere 5\\nUpstairs\\, left;;;;\r\n", "CATEGORIES:old\\, friends,kiln\r\n", "GENDER;VALUE=text:F\r\n", "JSPROP;JSPTR=\"example.com:extra\":{\"deep\":[1\\,2.5\\,{\"x\":null}]"};
    for (int i = 0; i < COUNT(lines); i++) CHECK(strstr(flat.p, lines[i]) || str_eq(lines[i], "TIMEZONE") || (printf("  not there: %s", lines[i]), false));
    CHECK(!strstr(flat.p, "addressBookIds") && !strstr(flat.p, "c7"));
    // What another program has added to such a file comes in too, with a name of its own
    Contact **v;
    static const char more[] = "BEGIN:VCARD\r\nVERSION:4.0\r\nFN:Ana\r\nEMAIL;PROP-ID=1:a@x.example\r\nEMAIL;TYPE=work:b@x.example\r\nEMAIL;PROP-ID=1:c@x.example\r\nANNIVERSARY:20150607\r\nX-SHOE-SIZE:38\r\nEND:VCARD\r\nBEGIN:VCARD\r\nVERSION:4.0\r\nFN:Gio\r\nANNIVERSARY:20150607\r\nEND:VCARD\r\n";
    CHECK(vcard_parse(more, sizeof more - 1, &v) == 2);
    SAME(v[0]->card, "{\"@type\":\"Card\",\"version\":\"1.0\",\"name\":{\"full\":\"Ana\"},\"emails\":{\"1\":{\"@type\":\"EmailAddress\",\"address\":\"a@x.example\"},\"2\":{\"@type\":\"EmailAddress\",\"address\":\"b@x.example\",\"contexts\":{\"work\":true}},\"3\":{\"@type\":\"EmailAddress\",\"address\":\"c@x.example\"}},"
        "\"anniversaries\":{\"1\":{\"@type\":\"Anniversary\",\"kind\":\"wedding\",\"date\":{\"@type\":\"PartialDate\",\"year\":2015,\"month\":6,\"day\":7}}},\"vCardProps\":[[\"x-shoe-size\",{},\"unknown\",\"38\"]]}");
    CHECK(!v[1]->card); SAME(v[1]->notes, "Anniversary: 20150607"); // no such card: as before
    drop_all(v, 2);
    buf_free(&b), buf_free(&flat);
}
static void test_name_parts(void) { // which word is the family's is not guessed where the card says it, however the name is written out
    static const struct { const char *parts, *n; } NAMES[] = {
        {"{\"kind\":\"given\",\"value\":\"Gabriel\"},{\"kind\":\"surname\",\"value\":\"Garcia Marquez\"}", "\r\nN:Garcia Marquez;Gabriel;;;\r\n"}, {"{\"kind\":\"given\",\"value\":\"Gabriel\"},{\"kind\":\"surname\",\"value\":\"Garcia\"},{\"kind\":\"surname2\",\"value\":\"Marquez\"}", "\r\nN:Garcia Marquez;Gabriel;;;\r\n"},
        {"{\"kind\":\"surname\",\"value\":\"Garcia Marquez\"},{\"kind\":\"separator\",\"value\":\", \"},{\"kind\":\"given\",\"value\":\"Gabriel\"},{\"kind\":\"given2\",\"value\":\"Jose\"},{\"kind\":\"generation\",\"value\":\"Jr.\"}", "\r\nN:Garcia Marquez;Gabriel;Jose;;Jr.\r\n"},
        {NULL, "\r\nN;DERIVED=TRUE:Marquez;Gabriel Garcia;;;\r\n"}}; // nobody has said it: 3.0 wants the line all the same, and it is marked
    Buf b = {0}, j = {0};
    for (int i = 0; i < COUNT(NAMES); i++) for (int full = NAMES[i].parts == NULL; full < 2; full++) for (int version = 30; version <= 40; version += 10) {
        j.n = 0;
        buf_fmt(&j, "{\"uid\":\"u1\",\"name\":{%s", full ? "\"full\":\"Gabriel Garcia Marquez\"" : "");
        if (NAMES[i].parts) buf_fmt(&j, "%s\"components\":[%s]", full ? "," : "", NAMES[i].parts);
        buf_str(&j, "}}");
        CHECK(whole_comes_back(j.p, version, &b) && strstr(b.p, NAMES[i].n));
    }
    buf_free(&b), buf_free(&j);
}
static void odd_text(Buf *b) { // as JSON
    static const char *const bits[] = {"a", "Nino", " ", "\\r\\n", "\\n", "\\r", ",", ";", ":", "\\\\", "\\\"", "'", "^", "^n", "\\t", "\\u0001", "\\u007f", "ნინო", "李", "👩‍👩‍👧", "\\u2028", "=", "=3D", "\\\\n", "END:VCARD", "\\nEND:VCARD\\n", "BEGIN:VCARD", "~", "/", "~1", "http://", "tel:", "data:,", "QUOTED-PRINTABLE", "ENCODING=b", "title", "true", "--0229", "\xC3\xA9", "null", "0"};
    buf_ch(b, '"');
    for (u32 n = rnd() % 5; n-- > 0;) buf_str(b, bits[rnd() % COUNT(bits)]);
    if (rnd() % 300 == 0) for (int i = 0; i < 5000; i++) buf_str(b, i % 7 ? "x" : "ქ");
    buf_ch(b, '"');
}
static void odd_value(Buf *b, int deep);
static void odd_object(Buf *b, int deep, bool names) {
    static const char *const keys[] = {"@type", "kind", "name", "full", "address", "number", "uri", "user", "service", "label", "pref", "contexts", "features", "components", "units", "value", "note", "date", "utc", "year", "month", "day", "level", "listAs", "relation", "language", "pronouns", "mediaType", "sortAs", "place", "private", "mobile", "a/b", "~0", "", "x\\u0007", "x\\ny", "created", "coordinates", "blobId2"};
    const u32 from = rnd();
    buf_ch(b, '{');
    for (u32 i = 0, n = rnd() % 5; i < n; i++) { // each name once
        if (i) buf_ch(b, ',');
        if (names) buf_fmt(b, "\"%s%u\":", (const char *const[]){"e", "", "A b;c:", "ქ/~"}[rnd() % 4], i); else buf_fmt(b, "\"%s\":", keys[(from + i * 7) % COUNT(keys)]);
        odd_value(b, deep + 1);
    }
    buf_ch(b, '}');
}
static void odd_value(Buf *b, int deep) {
    const u32 k = rnd() % (deep > 4 ? 6 : 10);
    if (k < 3) odd_text(b);
    else if (k == 3) buf_fmt(b, "%d", (int)(rnd() % 130) - 10);
    else if (k == 4) buf_str(b, rnd() % 3 ? "true" : "false");
    else if (k == 5) buf_str(b, (const char *const[]){"null", "1.5", "1e300", "-0.25"}[rnd() % 4]);
    else if (k < 9) odd_object(b, deep, false);
    else { buf_ch(b, '['); for (u32 n = rnd() % 4, i = 0; i < n; i++) { if (i) buf_ch(b, ','); odd_value(b, deep + 1); } buf_ch(b, ']'); }
}
static void test_whole_odd(void) { // cards as no server would make them: whatever stands in them comes back, and nothing of it leaves its line
    static const struct { const char *top, *prop, *more; } lists[] = {{"emails", "address", ""}, {"phones", "number", ",\"features\":{\"fax\":true,\"own\":true}"}, {"addresses", "full", ",\"countryCode\":\"GE\""}, {"organizations", "name", ""}, {"links", "uri", ",\"kind\":\"contact\""}, {"onlineServices", "uri", ""}, {"onlineServices", "user", ",\"service\":\"X\""},
        {"nicknames", "name", ""}, {"titles", "name", ",\"kind\":\"role\""}, {"notes", "note", ""}, {"personalInfo", "value", ",\"kind\":\"hobby\",\"level\":\"high\""}, {"directories", "uri", ",\"kind\":\"entry\""}, {"cryptoKeys", "uri", ""}, {"calendars", "uri", ",\"kind\":\"freeBusy\""},
        {"preferredLanguages", "language", ""}, {"media", "uri", ",\"kind\":\"sound\""}, {"anniversaries", "label", ",\"kind\":\"wedding\",\"date\":{\"year\":2001,\"month\":2,\"day\":3}"}, {"schedulingAddresses", "uri", ""}};
    static const char *const tops[] = {"name", "speakToAs", "keywords", "relatedTo", "language", "created", "prodId", "kind", "vCardProps", "localizations", "example.com:x", "x/y", "emails", "addresses", "anniversaries", "organizations", "titles", "media"};
    Buf j = {0}, file = {0};
    int lost = 0;
    const int turns = getenv("TURNS") ? atoi(getenv("TURNS")) : 6000;
    if (getenv("SEED")) seed = (u32)atoi(getenv("SEED")) | 1;
    for (int i = 0; i < turns && lost < 3; i++) {
        j.n = 0;
        buf_str(&j, "{\"uid\":\"u1\"");
        const u32 a = rnd() % COUNT(lists), b = rnd() % COUNT(tops);
        buf_fmt(&j, ",\"%s\":{", lists[a].top);
        for (u32 k = 0, n = rnd() % 4; k < n; k++) {
            buf_fmt(&j, "%s\"%s%u\":{\"%s\":", k ? "," : "", rnd() % 4 ? "k" : "", k, lists[a].prop);
            odd_text(&j);
            if (rnd() % 2) buf_str(&j, lists[a].more);
            if (rnd() % 2 && !str_eq(lists[a].prop, "label")) buf_str(&j, ",\"label\":"), odd_text(&j);
            if (rnd() % 2) buf_fmt(&j, ",\"pref\":%u,\"contexts\":{\"work\":true}", rnd() % 103);
            buf_ch(&j, '}');
        }
        buf_ch(&j, '}');
        if (!str_eq(tops[b], lists[a].top)) { buf_fmt(&j, ",\"%s\":", tops[b]); if (rnd() % 3) odd_object(&j, 0, rnd() % 2); else odd_value(&j, 0); }
        buf_ch(&j, '}');
        lost += !whole_comes_back(j.p, rnd() % 2 ? 30 : 40, &file);
    }
    CHECK(!lost);
    // Ways that lead nowhere, lists without an end, depth
    static const char head[] = "BEGIN:VCARD\r\nFN:Eve\r\nEMAIL;PROP-ID=1:e@x.example\r\n";
    for (int kind = 0; kind < 6; kind++) {
        Contact **v;
        file.n = 0;
        buf_str(&file, head);
        if (kind == 0) { buf_str(&file, "JSPROP;JSPTR=\""); for (int i = 0; i < 100000; i++) buf_str(&file, "a/"); buf_str(&file, "\":1\r\n"); }
        if (kind == 1) { buf_str(&file, "JSPROP;JSPTR=x:"); for (int i = 0; i < 100000; i++) buf_ch(&file, '['); buf_str(&file, "\r\n"); }
        if (kind == 2) for (int i = 0; i < 30000; i++) buf_fmt(&file, "TEL;PROP-ID=%d:%d\r\n", i, i);
        if (kind == 3) buf_str(&file, "JSPROP;JSPTR=emails/1/address/x:1\r\nJSPROP;JSPTR=uid:\"mine\"\r\nJSPROP;JSPTR=:1\r\nJSPROP;JSPTR=/emails/1/label:\"L\"\r\nJSPROP:1\r\nJSPROP;JSPTR=y:{\r\nJSPROP;JSPTR=emails/1/pref:null\r\n");
        if (kind == 4) { buf_str(&file, "JSPROP;JSPTR=x:[0"); for (int i = 0; i < 3000000; i++) buf_str(&file, "\\,0"); buf_str(&file, "]\r\n"); }
        if (kind == 5) for (int i = 0; i < 20000; i++) buf_str(&file, "END:VCARD\r\nBEGIN:VCARD\r\nFN:x\r\n");
        if (kind != 5) buf_str(&file, "END:VCARD\r\n");
        const int n = vcard_parse(file.p, file.n, &v);
        CHECK(n == (kind == 5 ? 20001 : 1) && v[0]->card); SAME(v[0]->emails.v[0].value, "e@x.example");
        if (kind == 3) CHECK(strstr(v[0]->card, "\"label\":\"L\"") && !strstr(v[0]->card, "mine"));
        for (int i = 0; i < n; i++) vcard_contact_free(v[i]);
        free(v);
    }
    buf_free(&j), buf_free(&file);
}
int main(void) {
    test_whole(); test_name_parts(); test_whole_odd();
    test_photo_file();
    test_categories();
    test_lines(); test_preferred();
    test_users();
    test_apple(); test_everything(); test_old(); test_sets(); test_noise(); test_photos();
    printf("vcard: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
