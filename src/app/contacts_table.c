// Address books that are no vCards: the tables (.csv) that Gmail, Outlook and
// Thunderbird write, and the .ldif of Thunderbird. They are only rewritten as
// vCards here, so there is one way in for everybody.
#include "app/contacts.h"
#include "pim/pim.h"
#include "sys/box.h"
#include <time.h>

enum { MAX_COLS = 400, MAX_PEOPLE = 200000, MAX_INDEX = 10, PLACES = 3 };
typedef enum {
    NOTHING, FULL, FIRST, MIDDLE, LAST, NICK, COMPANY, JOB, JOB_PERHAPS, NOTE, EMAIL, PHONE, LINK,
    BIRTH, BIRTH_YEAR, BIRTH_MONTH, WHOLE, STREET, TOWN, REGION, CODE, COUNTRY, KIND_OF_EMAIL, KIND_OF_PHONE, KIND_OF_PLACE, KIND_OF_LINK, OBJECT, SELF, MEMBER,
    LABELS, EXCHANGE, MORE, SKIP // MORE: no place for it here, so it goes into the notes. SKIP: says nothing about the person
} What;
enum { HOME, WORK, OTHER, NUMBERED = 8 }; // of an address; from NUMBERED on: the n-th of Google's, which says beside it what it is
static const char *const place_names[PLACES] = {"HOME", "WORK", "OTHER"};
typedef struct { What what; int at; const char *type; bool abroad; } Column; // abroad: named in another language than English

// ── What a column is called ─────────────────────────────────────
static const struct { const char *name; What what; int at; const char *type; } names[] = {
    // Everybody
    {"name", FULL}, {"fullname", FULL}, {"displayname", FULL}, {"cn", FULL}, {"firstname", FIRST}, {"givenname", FIRST}, {"middlename", MIDDLE}, {"additionalname", MIDDLE},
    {"lastname", LAST}, {"familyname", LAST}, {"surname", LAST}, {"sn", LAST}, {"nickname", NICK}, {"mozillanickname", NICK}, {"xmozillanickname", NICK},
    {"company", COMPANY}, {"organization", COMPANY}, {"organisation", COMPANY}, {"organizationname", COMPANY}, {"organization1name", COMPANY}, {"o", COMPANY},
    {"jobtitle", JOB}, {"organizationtitle", JOB}, {"organization1title", JOB}, {"title", JOB_PERHAPS}, {"notes", NOTE}, {"note", NOTE}, {"description", NOTE},
    {"birthday", BIRTH}, {"birthdate", BIRTH}, {"dateofbirth", BIRTH}, {"birthyear", BIRTH_YEAR}, {"birthmonth", BIRTH_MONTH},
    // Addresses to write to
    {"email", EMAIL}, {"mail", EMAIL}, {"emailaddress", EMAIL}, {"primaryemail", EMAIL}, {"secondaryemail", EMAIL}, {"mozillasecondemail", EMAIL}, {"email2address", EMAIL}, {"email3address", EMAIL},
    // Numbers
    {"phone", PHONE}, {"telephone", PHONE}, {"landline", PHONE}, {"phonenumber", PHONE}, {"primaryphone", PHONE}, {"otherphone", PHONE, 0, "OTHER"}, {"mobile", PHONE, 0, "CELL"}, {"mobilephone", PHONE, 0, "CELL"},
    {"mobilenumber", PHONE, 0, "CELL"}, {"cell", PHONE, 0, "CELL"}, {"cellphone", PHONE, 0, "CELL"}, {"homephone", PHONE, 0, "HOME"}, {"homephone2", PHONE, 0, "HOME"},
    {"workphone", PHONE, 0, "WORK"}, {"businessphone", PHONE, 0, "WORK"}, {"businessphone2", PHONE, 0, "WORK"}, {"telephonenumber", PHONE, 0, "WORK"}, {"companymainphone", PHONE, 0, "WORK"},
    {"fax", PHONE, 0, "FAX"}, {"faxnumber", PHONE, 0, "FAX"}, {"facsimiletelephonenumber", PHONE, 0, "FAX"}, {"homefax", PHONE, 0, "HOME,FAX"}, {"businessfax", PHONE, 0, "WORK,FAX"},
    {"pager", PHONE, 0, "PAGER"}, {"pagernumber", PHONE, 0, "PAGER"}, {"pagerphone", PHONE, 0, "PAGER"},
    // Pages
    {"website", LINK}, {"webpage", LINK}, {"url", LINK}, {"webpage1", LINK, 0, "WORK"}, {"webpage2", LINK, 0, "HOME"}, {"mozillaworkurl", LINK, 0, "WORK"}, {"workurl", LINK, 0, "WORK"},
    {"mozillahomeurl", LINK, 0, "HOME"}, {"homeurl", LINK, 0, "HOME"},
    // Where somebody lives and works
    {"address", WHOLE, HOME}, {"mailingaddress", WHOLE, HOME}, {"street", STREET, HOME}, {"city", TOWN, HOME}, {"town", TOWN, HOME}, {"state", REGION, HOME}, {"region", REGION, HOME}, {"zip", CODE, HOME}, {"zipcode", CODE, HOME},
    {"postalcode", CODE, HOME}, {"country", COUNTRY, HOME}, {"l", TOWN, WORK}, {"locality", TOWN, WORK}, {"st", REGION, WORK}, {"c", COUNTRY, WORK}, {"countryname", COUNTRY, WORK},
    // Groups
    {"labels", LABELS}, {"groupmembership", LABELS}, {"categories", LABELS}, {"groups", LABELS}, {"tags", LABELS},
    // What these programs write for themselves, or say a second time
    {"photo", SKIP}, {"fileas", SKIP}, {"phoneticfirstname", SKIP}, {"phoneticmiddlename", SKIP}, {"phoneticlastname", SKIP}, {"emaildisplayname", SKIP}, {"emailtype", SKIP},
    {"email2displayname", SKIP}, {"email2type", SKIP}, {"email3displayname", SKIP}, {"email3type", SKIP}, {"priority", SKIP}, {"sensitivity", SKIP}, {"private", SKIP}, {"gender", SKIP},
    {"initials", SKIP}, {"internetfreebusy", SKIP}, {"directoryserver", SKIP}, {"modifytimestamp", SKIP}, {"mozillausehtmlmail", SKIP}, {"mozillaabphotoname", SKIP},
    // LDIF
    {"dn", SELF}, {"objectclass", OBJECT}, {"member", MEMBER}, {"uniquemember", MEMBER}};
static const struct { const char *name; What what; } parts[] = { // after "home", "business", "address 1"
    {"address", STREET}, {"address2", STREET}, {"street", STREET}, {"street2", STREET}, {"street3", STREET}, {"city", TOWN}, {"localityname", TOWN}, {"state", REGION}, {"region", REGION},
    {"zipcode", CODE}, {"postalcode", CODE}, {"country", COUNTRY}, {"countryregion", COUNTRY}, {"countryname", COUNTRY}, {"formatted", WHOLE}, {"type", KIND_OF_PLACE}, {"label", KIND_OF_PLACE}};

static bool numbered(const char *s, const char *word, int *at, const char **rest) { // "email1value"
    size_t n = strlen(word);
    if (strncmp(s, word, n) || s[n] < '1' || s[n] > '9' || (s[n + 1] >= '0' && s[n + 1] <= '9')) return false;
    *at = s[n] - '0';
    *rest = s + n + 1;
    return true;
}
// ── The same in other languages ─────────────────────────────────
// Outlook writes its table in its own language. Whole names first, then what a longer one is made of:
// "Telefon geschäftlich", "Téléphone (bureau)", "Рабочий телефон". All in small letters, nothing but letters and digits
static const struct { What what; const char *names; } abroad[] = {
    {FIRST, "|vorname|prénom|prenom|nombre|nombres|имя|nome|primeironome|nomepróprio|imię|ad|adı|імя|სახელი|voornaam|förnamn|fornavn|etunimi|jméno|krstnémeno|"},
    {MIDDLE, "|weiterevornamen|zweitervorname|deuxièmeprénom|autresprénoms|segundonombre|отчество|secondonome|segundonome|nomedomeio|побатькові|drugieimię|ikinciad|"},
    {LAST, "|nachname|familienname|nom|nomdefamille|apellidos|apellido|фамилия|cognome|sobrenome|apelido|nazwisko|soyadı|soyad|прізвище|გვარი|achternaam|efternamn|etternavn|efternavn|sukunimi|příjmení|priezvisko|últimonome|"},
    {FULL, "|vollständigername|anzeigename|nomcomplet|nombrecompleto|nomecompleto|полноеимя|фио|піб|სახელიდაგვარი|სახელიგვარი|volledigenaam|"},
    {NICK, "|spitzname|surnom|apodo|псевдоним|прізвисько|soprannome|მეტსახელი|bijnaam|przydomek|"},
    {COMPANY, "|firma|unternehmen|organisation|société|entreprise|organización|empresa|организация|компания|società|azienda|організація|компанія|კომპანია|ორგანიზაცია|bedrijf|şirket|företag|yritys|spoločnosť|společnost|"},
    {JOB, "|position|berufsbezeichnung|fonction|poste|puesto|cargo|должность|posizione|mansione|посада|თანამდებობა|stanowisko|functie|profession|qualifica|funkcia|funkce|"},
    {NOTE, "|notizen|bemerkungen|remarques|notas|заметки|примечания|annotazioni|anotações|observações|нотатки|შენიშვნა|შენიშვნები|notatki|notities|notlar|anteckningar|poznámky|"},
    {BIRTH, "|geburtstag|geburtsdatum|anniversaire|datedenaissance|cumpleaños|fechadenacimiento|деньрождения|датарождения|compleanno|datadinascita|aniversário|datadenascimento|деньнародження|датанародження|დაბადებისდღე|დაბადებისთარიღი|urodziny|dataurodzenia|verjaardag|geboortedatum|doğumgünü|födelsedag|narodeniny|narozeniny|"},
    {LINK, "|webseite|homepage|pageweb|siteweb|páginaweb|вебстраница|вебсайт|вебсторінка|paginaweb|sitoweb|ვებგვერდი|stronasieciweb|webpagina|websayfası|osobistastronasieciweb|webovástránka|"},
    {LABELS, "|kategorien|gruppen|catégories|groupes|categorías|grupos|категории|группы|categorie|gruppi|categorias|категорії|групи|კატეგორიები|ჯგუფები|kategorie|grupy|kategoriler|categorieën|"},
    {SKIP, "|initialen|priorität|vertraulichkeit|privat|geschlecht|initiales|priorité|confidentialité|privé|sexe|iniciales|prioridad|confidencialidad|privado|sexo|инициалы|важность|пометка|частное|пол|iniziali|priorità|riservatezza|privato|sesso|"}};
#define ANY(...) any_of(s, (const char *const[]){__VA_ARGS__, NULL})
static bool any_of(const char *s, const char *const *words) { // "^": it has to begin so
    for (; *words; words++) if (**words == '^' ? str_starts(s, *words + 1) : strstr(s, *words) != NULL) return true;
    return false;
}
static Column column_abroad(const char *s) {
    char key[140];
    snprintf(key, sizeof key, "|%s|", s);
    for (int i = 0; i < COUNT(abroad); i++) if (strstr(abroad[i].names, key)) return (Column){.what = abroad[i].what, .abroad = true};
    if (ANY("assist", "secret", "sekret", "ассист", "секрет", "асист", "vorgesetz", "начальн", "partner", "conjoint", "cónyuge", "супруг")) return (Column){.what = MORE, .abroad = true}; // somebody else's
    if (ANY("mail", "correoelectr", "messagerie", "courriel", "postaelettr", "correioelectr", "correioeletr", "почт", "пошт", "^epost", "sähköposti", "ელფოსტ", "ელექტრონულიფოსტ")) {
        bool aside = ANY("typ", "tipo", "тип", "anzeig", "angezeigt", "nomcomplet", "mostrar", "visualizz", "краткоеимя", "отображ", "відображ", "exibi", "weerga", "wyświetl", "görünen");
        return (Column){.what = aside ? SKIP : EMAIL, .abroad = true};
    }
    bool work = ANY("gesch", "dienst", "bureau", "professionn", "trabajo", "раб", "робоч", "uff", "comercial", "zakel", "werk", "służb", "სამსახ", "lavoro", "biuro", "prác"),
         home = ANY("privat", "domicile", "particular", "personnel", "дом", "residen", "thuis", "casa", "abitaz", "სახლ", "domow", "domov") || str_ends(s, "ab") || str_ends(s, "dom"), other = ANY("weiter", "autre", "otra", "otro", "altra", "altro", "outr", "друг", "інш");
    const char *type = work ? "WORK" : home ? "HOME" : other ? "OTHER" : NULL;
    if (ANY("fax", "faks", "факс", "télécopi", "ფაქს")) return (Column){PHONE, 0, "FAX", true};
    if (ANY("^pager", "^пейджер", "cercapersone", "radiomessagerie")) return (Column){PHONE, 0, "PAGER", true};
    if (ANY("mobil", "móvil", "cellul", "celular", "komórk", "ceptelefon", "переносн", "мобильн", "мобільн", "telemóvel", "handy", "gsm", "მობილ")) return (Column){PHONE, 0, "CELL", true};
    if (ANY("telefon", "téléphone", "teléfono", "телефон", "ტელეფონ", "puhelin", "telefón", "fone") || str_eq(s, "particular")) return (Column){PHONE, 0, type, true};
    // Parts of an address: "Weitere Straße", "Ort geschäftlich", "Code postal (domicile)"
    static const char *const before[] = {"weiterer", "weiteres", "weitere", "otra", "otro", "altra", "altro", "другая", "другой", "outra", "outro"};
    int at = work ? WORK : home ? HOME : other ? OTHER : HOME;
    static const struct { What what; const char *begins[16]; } place[] = {
        {STREET, {"^straße", "^strasse", "^rue", "^calle", "^улица", "^вулиця", "^via", "^rua", "^straat", "^ulica", "^sokak", "^cadde", "^ქუჩა"}},
        {CODE, {"^postleitzahl", "^plz", "^codepostal", "^códigopostal", "^индекс", "^почтовыйиндекс", "^індекс", "^cap", "^kodpocztowy", "^postcode", "^postakodu", "^საფოსტო", "^psč"}},
        {COUNTRY, {"^land", "^pays", "^país", "^страна", "^країна", "^paese", "^kraj", "^ülke", "^ქვეყან", "^nazione", "^regiãopaís"}},
        {TOWN, {"^ort", "^stadt", "^ville", "^ciudad", "^город", "^місто", "^città", "^cidade", "^localidade", "^plaats", "^miasto", "^şehir", "^ქალაქ", "^mesto"}},
        {REGION, {"^bundesland", "^kanton", "^region", "^dép", "^région", "^provinc", "^estado", "^distrito", "^область", "^województ", "^რეგიონ", "^stato", "^okres"}},
        {WHOLE, {"^adresse", "^anschrift", "^dirección", "^адрес", "^indirizzo", "^endereço", "^morada", "^adres", "^მისამართ"}}};
    for (int b = -1; b < COUNT(before); b++) { // "Weitere Straße" begins with "weiteres" as well
        const char *rest = b < 0 ? s : str_starts(s, before[b]) ? s + strlen(before[b]) : NULL;
        for (int i = 0; rest && i < COUNT(place); i++) if (any_of(rest, place[i].begins)) return (Column){place[i].what, at, NULL, true};
    }
    return (Column){0};
}
static Column column_of(const char *title, size_t n, bool ldif) {
    char s[128];
    size_t k = 0;
    for (const char *t = title, *end = title + n; t < end && k < sizeof s - 5;) {
        u32 c = cp_lower(utf8_next(&t, end));
        if (cp_is_word(c) && c != '_') k += (size_t)utf8_put(s + k, c);
    }
    s[k] = 0;
    if (ldif && (str_eq(s, "street") || str_eq(s, "postalcode"))) return (Column){.what = *s == 's' ? STREET : CODE, .at = WORK}; // those of home say so
    if (ldif && str_eq(s, "title")) return (Column){.what = JOB};
    for (int i = 0; i < COUNT(names); i++) if (str_eq(s, names[i].name)) return (Column){.what = names[i].what, .at = names[i].at, .type = names[i].type};
    static const struct { const char *word; int place; } where[] = {{"home", HOME}, {"business", WORK}, {"work", WORK}, {"other", OTHER}, {"mozillahome", HOME}, {"mozillawork", WORK}};
    int at;
    const char *rest = NULL;
    for (int i = 0; i < COUNT(where); i++) {
        if (!str_starts(s, where[i].word)) continue;
        rest = s + strlen(where[i].word);
        for (int p = 0; p < COUNT(parts); p++) if (str_eq(rest, parts[p].name) && parts[p].what != KIND_OF_PLACE) return (Column){.what = parts[p].what, .at = where[i].place};
    }
    if (numbered(s, "address", &at, &rest)) for (int p = 0; p < COUNT(parts); p++) if (str_eq(rest, parts[p].name)) return (Column){.what = parts[p].what, .at = NUMBERED + at};
    static const struct { const char *word; What what, kind; } many[] = {{"email", EMAIL, KIND_OF_EMAIL}, {"phone", PHONE, KIND_OF_PHONE}, {"website", LINK, KIND_OF_LINK}};
    for (int i = 0; i < COUNT(many); i++) {
        if (!numbered(s, many[i].word, &at, &rest)) continue;
        if (str_eq(rest, "value") || !*rest) return (Column){.what = many[i].what, .at = at};
        if (str_eq(rest, "type") || str_eq(rest, "label")) return (Column){.what = many[i].kind, .at = at};
    }
    return ldif ? (Column){0} : column_abroad(s);
}

// ── One person, as a card ───────────────────────────────────────
typedef struct { What what; int at; const char *type; char *value; } Said;
typedef struct { Vec(Said) said; } Person;
typedef struct { char *name; Buf members; } Group; // members: lines of a card
static struct {
    bool day_first;         // 24/5/1990 rather than 5/24/1990: what the file itself shows
    bool order_known;
    int people;
    Vec(Group) groups;
    TableLeft left;
} w;                        // one file at a time

static void put_text(Buf *out, const char *s) {
    for (; *s; s++) {
        if (*s == '\r') continue;
        if (*s == '\n') buf_str(out, "\\n");
        else if (strchr("\\,;", *s)) buf_ch(out, '\\'), buf_ch(out, *s);
        else buf_ch(out, (u8)*s < 32 ? ' ' : *s);
    }
}
static void put_line(Buf *out, const char *key, const char *type, const char *value) {
    buf_str(out, key);
    if (type && *type) buf_fmt(out, ";TYPE=%s", type);
    buf_ch(out, ':');
    put_text(out, value);
    buf_str(out, "\r\n");
}
static const char *value_of(const Person *p, What what, int at) {
    for (int i = 0; i < p->said.n; i++) if (p->said.v[i].what == what && (at < 0 || p->said.v[i].at == at)) return p->said.v[i].value;
    return NULL;
}
static const char *type_said(const char *s) { // "* Work", "Mobile", "Home Fax"
    if (!s) return NULL;
    if (str_ifind(s, "fax")) return str_ifind(s, "work") ? "WORK,FAX" : str_ifind(s, "home") ? "HOME,FAX" : "FAX";
    static const struct { const char *word, *type; } known[] = {{"mobile", "CELL"}, {"cell", "CELL"}, {"home", "HOME"}, {"work", "WORK"}, {"pager", "PAGER"}, {"main", "MAIN"}, {"other", "OTHER"}};
    for (int i = 0; i < COUNT(known); i++) if (str_ifind(s, known[i].word)) return known[i].type;
    return NULL;
}
static bool three_numbers(const char *s, int v[3], char *sep) {
    int used = 0;
    char a = 0, b = 0;
    if (sscanf(s, "%4d%c%2d%c%4d%n", &v[0], &a, &v[1], &b, &v[2], &used) != 5 || a != b || !strchr("-./", a)) return false;
    *sep = a;
    return !s[used] || s[used] == ' ' || s[used] == 'T';
}
static bool a_date(int y, int m, int d) { return y > 1000 && m >= 1 && m <= 12 && d >= 1 && d <= 31; }
static void add_note(Buf *note, const char *title, const char *value) {
    buf_fmt(note, "%s%s%s%s", note->n ? "\n" : "", title ? title : "", title ? ": " : "", value);
}
// "24 May 1990", "May 24, 1990", "24 мая 1990": the month by how its name begins, in the languages of the headings
static int month_said(const char *word) {
    static const char *const MONTHS[12] = {"jan ene gen янв січ sty oca იან styc jän", "feb fév fev фев лют lut şub თებ", "mar mär maa мар бер mrt მარ", "apr avr abr апр кві kwi nis აპრ", "may mai mag май мая тра maj mei მაი", "jun juin giu июн чер cze haz ივნ",
        "jul juil lug июл лип lip tem ივლ", "aug aoû ago авг сер sie ağu აგვ", "sep set сен вер wrz eyl სექ", "oct okt out ott окт жов paź eki ოქტ", "nov ноя лис lis kas ნოე", "dec dez déc dic дек гру gru ara დეკ"};
    int best = 0;
    size_t len = 0;
    for (int i = 0; i < 12; i++) for (const char *s = MONTHS[i]; *s;) {
        const size_t n = strcspn(s, " ");
        if (n > len && !strncmp(word, s, n)) best = i + 1, len = n; // "juin", "juil"
        s += n + (s[n] == ' ');
    }
    return best;
}
static int whole_year(int y) { // "90" is 1990, "05" 2005: nobody is born later than now
    const int now = (int)(1970 + time(NULL) / 31556952);
    return y >= 100 ? y : y + now / 100 * 100 > now ? y + now / 100 * 100 - 100 : y + now / 100 * 100;
}
static bool words_date(const char *s, int *y, int *m, int *d) {
    int n[3], k = 0, month = 0;
    for (const char *end = s + strlen(s); s < end;) {
        if (*s >= '0' && *s <= '9') { char *stop; long v = strtol(s, &stop, 10); if (k == 3 || stop - s > 4) return false; n[k++] = (int)v; s = stop; continue; }
        char word[64];
        size_t len = 0;
        while (s < end && !(*s >= '0' && *s <= '9')) {
            const char *was = s;
            const u32 c = cp_lower(utf8_next(&s, end));
            if (!cp_is_word(c)) { if (len) { s = was; break; } continue; }
            if (len < sizeof word - 5) len += (size_t)utf8_put(word + len, c);
        }
        word[len] = 0;
        if (len < 3) continue; // "24th", "de", "г"
        if (month) return false;
        if (!(month = month_said(word))) return false;
    }
    if (!month || k < 1 || k > 2) return false;
    *m = month, *y = 0, *d = n[0];
    if (k == 2) { if (n[0] > 31) *y = n[0], *d = n[1]; else *y = whole_year(n[1]); }
    return *d >= 1 && *d <= 31 && (k == 1 || *y > 1000);
}
static void put_birthday(Buf *out, Buf *note, const Person *p) {
    const char *s = value_of(p, BIRTH, -1), *ys = value_of(p, BIRTH_YEAR, -1), *ms = value_of(p, BIRTH_MONTH, -1);
    int v[3], y = ys ? atoi(ys) : 0, m = ms ? atoi(ms) : 0, d = 0;
    char sep;
    bool known = false;
    if (ms) d = s ? atoi(s) : 0; // Thunderbird: three columns, "birthday" is the day
    else if (!s) return;
    else if (three_numbers(s, v, &sep)) {
        if (v[0] > 31) y = v[0], m = v[1], d = v[2];
        else if (sep == '.' || v[0] > 12 || (w.order_known && w.day_first)) d = v[0], m = v[1], y = v[2];
        else if (v[1] > 12 || w.order_known) m = v[0], d = v[1], y = v[2];
        else { // 4/5/1990 can be either: rather in the notes than wrong
            if (v[2]) add_note(note, "Birthday", s);
            return; // said
        }
    } else if (sscanf(s, "--%2d-%2d", &m, &d) == 2 || sscanf(s, " --%2d-%2d", &m, &d) == 2) y = 0;
    else words_date(s, &y, &m, &d);
    if (!ms && y > 0 && y < 100) y = whole_year(y);
    if (y > 0 && a_date(y, m, d)) buf_fmt(out, "BDAY:%04d-%02d-%02d\r\n", y, m, d), known = true;
    else if (a_date(2000, m, d)) buf_fmt(out, "BDAY:--%02d%02d\r\n", m, d), known = true;
    if (known || !s || !strpbrk(s, "123456789")) return; // "0/0/00" is Outlook's word for nothing
    if (ms || ys) { char t[80]; snprintf(t, sizeof t, "%.20s.%.20s.%.20s", s, ms ? ms : "", ys ? ys : ""); add_note(note, "Birthday", t); } else add_note(note, "Birthday", s);
}
static void put_place(Buf *out, const Person *p, int at) {
    static const What order[] = {STREET, TOWN, REGION, CODE, COUNTRY};
    const char *whole = value_of(p, WHOLE, at), *road = value_of(p, STREET, at);
    const bool town = value_of(p, TOWN, at);
    bool rest = false;
    for (int i = 0; i < COUNT(order); i++) rest |= value_of(p, order[i], at) != NULL;
    if (!whole && !rest) return;
    const char *type = at < PLACES ? place_names[at] : type_said(value_of(p, KIND_OF_PLACE, at));
    buf_str(out, "ADR");
    if (type) buf_fmt(out, ";TYPE=%s", type);
    buf_str(out, ":;;");
    if (whole && !town && (at >= PLACES || !rest)) { put_text(out, whole); buf_str(out, ";;;;\r\n"); return; }
    for (int i = 0; i < COUNT(order); i++) {
        if (i) buf_ch(out, ';');
        bool more = false;
        for (int k = 0; k < p->said.n; k++) { // a street may have several lines. Of the rest there is one; if two columns say it, both stand there
            const Said *s = &p->said.v[k];
            const bool street = !i && s->what == WHOLE && at < PLACES && (!road || !town); // "Indirizzo di casa", with the town or only the code in a column of its own
            if ((s->what != order[i] && !street) || s->at != at) continue;
            if (!i && s->what == STREET && whole && !town && strstr(whole, s->value)) continue; // it says that as well
            if (more) buf_str(out, i ? "\\, " : "\\n");
            put_text(out, s->value);
            more = true;
        }
    }
    buf_str(out, "\r\n");
}
// "ana@post.example", also out of "Ana <ana@post.example>"; NULL when it is none
static char *address_in(const char *s) {
    const char *open = strrchr(s, '<'), *close = open ? strchr(open, '>') : NULL;
    if (close) s = open + 1;
    size_t n = close ? (size_t)(close - s) : strlen(s);
    if (n > 7 && !strncasecmp(s, "mailto:", 7)) s += 7, n -= 7;
    const char *at = memchr(s, '@', n);
    if (!at || at == s || at + 1 == s + n || memchr(at + 1, '@', n - (size_t)(at + 1 - s))) return NULL;
    for (size_t i = 0; i < n; i++) if ((u8)s[i] <= ' ' || strchr("\",;<>/", s[i])) return NULL;
    return xstrndup(s, n);
}
static char *next_piece(const char **s, const char *by) { // Google puts several into one field
    if (!*s) return NULL;
    const char *stop = strstr(*s, by);
    char *one = stop ? xstrndup(*s, (size_t)(stop - *s)) : xstrdup(*s);
    *s = stop ? stop + strlen(by) : NULL;
    size_t n = strlen(one), a = 0;
    while (n && (u8)one[n - 1] <= 32) one[--n] = 0;
    while ((u8)one[a] && (u8)one[a] <= 32) a++;
    memmove(one, one + a, n - MIN(a, n) + 1);
    return one;
}
// Labels of Google ("* myContacts ::: Climbers"), categories of Outlook ("Work;Friends"): groups. true: it has the star
static bool put_groups(const Person *p, const char *uid) {
    enum { MOST = 500 };
    bool star = false;
    for (int i = 0; i < p->said.n; i++) {
        const char *v = p->said.v[i].value, *by = strstr(v, ":::") ? ":::" : strchr(v, ';') ? ";" : ",";
        if (p->said.v[i].what != LABELS) continue;
        for (char *one; (one = next_piece(&v, by)); free(one)) {
            char *name = one;
            if (str_starts(name, "* ")) { // Google's own
                name += 2;
                star |= str_ieq(name, "starred");
                if (str_ieq(name, "starred") || str_ieq(name, "myContacts")) continue;
                if (*name >= 'a' && *name <= 'z') *name = (char)(*name - 32);
            }
            int g = 0;
            while (g < w.groups.n && !str_ieq(w.groups.v[g].name, name)) g++;
            if (!*name || g >= MOST) continue;
            if (g == w.groups.n) vec_push(&w.groups, ((Group){.name = xstrdup(name)}));
            put_line(&w.groups.v[g].members, "X-ADDRESSBOOKSERVER-MEMBER", NULL, uid);
        }
    }
    return star;
}
static void put_the_groups(Buf *out) {
    for (int i = 0; i < w.groups.n; i++) {
        Group *g = &w.groups.v[i];
        buf_str(out, "BEGIN:VCARD\r\nVERSION:3.0\r\nX-ADDRESSBOOKSERVER-KIND:group\r\n");
        put_line(out, "FN", NULL, g->name);
        buf_add(out, g->members.p, g->members.n);
        buf_str(out, "END:VCARD\r\n");
        free(g->name);
        buf_free(&g->members);
    }
    vec_free(&w.groups);
}
static void put_person(Buf *out, const Person *p) {
    if (!p->said.n) return; // an empty line of the table
    size_t begin = out->n;
    buf_str(out, "BEGIN:VCARD\r\nVERSION:3.0\r\n");
    size_t head = out->n;
    const char *full = value_of(p, FULL, -1), *company = value_of(p, COMPANY, -1), *job = value_of(p, JOB, -1), *self = value_of(p, SELF, -1), *nick = value_of(p, NICK, -1);
    bool group = false;
    for (int i = 0; i < p->said.n; i++) group |= p->said.v[i].what == OBJECT && (str_ieq(p->said.v[i].value, "groupOfNames") || str_ieq(p->said.v[i].value, "groupOfUniqueNames"));
    if (full) put_line(out, "FN", NULL, full);
    else {
        static const What order[] = {FIRST, MIDDLE, LAST};
        Buf name = {0};
        for (int i = 0; i < 3; i++) { const char *s = value_of(p, order[i], -1); if (s) buf_fmt(&name, "%s%s", name.n ? " " : "", s); }
        if (name.n) put_line(out, "FN", NULL, name.p);
        buf_free(&name);
    }
    if (company) put_line(out, "ORG", NULL, company);
    if (nick) put_line(out, "NICKNAME", NULL, nick);
    Buf note = {0};
    int exchange = 0;
    for (int i = 0; i < p->said.n; i++) if (p->said.v[i].what == NOTE) add_note(&note, NULL, p->said.v[i].value);
    static const struct { What what, kind; const char *key; } several[] = {{EMAIL, KIND_OF_EMAIL, "EMAIL"}, {PHONE, KIND_OF_PHONE, "TEL"}, {LINK, KIND_OF_LINK, "URL"}};
    bool somebody = out->n > head;
    for (int k = 0; k < COUNT(several); k++)
        for (int i = 0; i < p->said.n; i++) {
            const Said *s = &p->said.v[i];
            if (s->what != several[k].what) continue;
            const char *type = s->at ? type_said(value_of(p, several[k].kind, s->at)) : s->type, *v = s->value;
            for (char *one; (one = next_piece(&v, ":::")); free(one)) {
                char *mail = k == 0 && *one ? address_in(one) : NULL;
                if (!*one) continue;
                if (k || mail) put_line(out, several[k].key, type, mail ? mail : one), somebody |= k < 2;
                else if (!strncasecmp(one, "/o=", 3)) exchange++; // "/o=ExchangeLabs/.../cn=abc" means nothing outside of that company's server
                else add_note(&note, NULL, one); // words in the column for addresses
                free(mail);
            }
        }
    if (!somebody) { // neither a name nor a way to reach them
        out->n = begin;
        w.left.lines++;
        buf_free(&note);
        return;
    }
    w.left.exchange += exchange;
    if (!job) job = value_of(p, JOB_PERHAPS, -1);
    if (job) put_line(out, "TITLE", NULL, job);
    for (int at = 0; at < NUMBERED + MAX_INDEX; at++) put_place(out, p, at);
    put_birthday(out, &note, p);
    for (int i = 0; i < p->said.n; i++) if (p->said.v[i].what == MORE) add_note(&note, p->said.v[i].type, p->said.v[i].value);
    if (note.n) put_line(out, "NOTE", NULL, note.p);
    buf_free(&note);
    if (group) buf_str(out, "X-ADDRESSBOOKSERVER-KIND:group\r\n");
    char uid[40];
    snprintf(uid, sizeof uid, "fosta-line-%d", ++w.people);
    put_line(out, "UID", NULL, self ? self : uid);
    if (put_groups(p, self ? self : uid)) buf_str(out, "X-FAVORITE:true\r\n");
    for (int i = 0; group && i < p->said.n; i++) if (p->said.v[i].what == MEMBER) put_line(out, "X-ADDRESSBOOKSERVER-MEMBER", NULL, p->said.v[i].value);
    buf_str(out, "END:VCARD\r\n");
}
static void say(Person *p, Column c, char *value) { // takes over value
    size_t n = strlen(value), a = 0;
    while (n && (u8)value[n - 1] <= 32) value[--n] = 0;
    while ((u8)value[a] && (u8)value[a] <= 32) a++;
    memmove(value, value + a, n - MIN(a, n) + 1);
    static const char *const empty[] = {"normal", "false", "falsch", "faux", "falso", "ложь", "unspecified", "0/0/00", "0.0.00"}; // Outlook fills in everybody
    bool says = *value;
    for (int i = 0; c.what == MORE && i < COUNT(empty); i++) says &= !str_ieq(value, empty[i]);
    if (!c.what || c.what == SKIP || !says || p->said.n >= 2 * MAX_COLS) { free(value); return; }
    vec_push(&p->said, ((Said){c.what, c.at, c.type, value}));
}
static void person_clear(Person *p) {
    for (int i = 0; i < p->said.n; i++) free(p->said.v[i].value);
    p->said.n = 0;
}

// ── Tables ──────────────────────────────────────────────────────
// Where the quote that was opened before p is closed, or NULL when it never is: then it is no more than a slip of
// somebody's finger and must not swallow the people after it (defect 373). Inside of quotes there may be line ends and
// separators, but no quote at the beginning of a field, and no whole line that looks like one of the table
static const char *quote_end(const char *p, const char *end, char sep, int cols) {
    int seps = -1; // in the line that q is in; -1: the one with the opening quote
    for (const char *q = p; q < end; q++) {
        if (*q == '\n') {
            if (cols >= 3 && seps == cols - 1) return NULL;
            seps = 0;
        } else if (*q == sep && seps >= 0) seps++;
        if (*q != '"') continue;
        if (q + 1 < end && q[1] == '"') { q++; continue; }
        const char *after = q + 1;
        while (after < end && *after == ' ') after++;
        if (after >= end || *after == sep || *after == '\n' || *after == '\r') return q;
        if (q > p && (q[-1] == sep || q[-1] == '\n')) return NULL;
    }
    return NULL;
}
// The next field. *row: it was the last of its line. cols: how many the table has, 0: not known yet
static char *field_next(const char **s, const char *end, char sep, int cols, bool *row) {
    Buf b = {0};
    const char *p = *s;
    buf_add(&b, "", 0);
    while (p < end && *p == ' ') p++;
    const char *close = p < end && *p == '"' ? quote_end(p + 1, end, sep, cols) : NULL;
    if (close) {
        for (p++; p < close; p++) {
            if (*p == '"' && p[1] == '"' && p + 1 < close) p++;
            if (*p) buf_ch(&b, *p);
        }
        p = close + 1;
        while (p < end && *p != sep && *p != '\n') p++;
    } else {
        if (p < end && *p == '"') p++;
        for (; p < end && *p != sep && *p != '\n' && *p != '\r'; p++) if (*p) buf_ch(&b, *p);
        while (b.n && b.p[b.n - 1] == '"' && !memchr(b.p, '"', b.n - 1)) b.n--; // the other one of the pair was missing
        while (p < end && *p == '\r') p++;
    }
    b.p[b.n] = 0;
    *row = p >= end || *p == '\n';
    *s = p < end ? p + 1 : end;
    return b.p;
}
static char separator(const char *p, const char *end) { // what the first line has most of
    int n[3] = {0}, best = 0;
    for (; p < end && *p != '\n'; p++) n[0] += *p == ',', n[1] += *p == ';', n[2] += *p == '\t';
    for (int i = 1; i < 3; i++) if (n[i] > n[best]) best = i;
    return ",;\t"[best];
}
// What stands in a column, for those whose name says nothing
typedef struct { int filled, mails, words, numbers; bool same; char *first; } Seen;
static void see(Seen *s, const char *t) {
    if (!*t) return;
    int letters = 0, digits = 0, others = 0;
    for (const char *p = t, *end = t + strlen(t); p < end;) {
        u32 c = utf8_next(&p, end);
        if (c >= '0' && c <= '9') digits++;
        else if (cp_is_word(c)) letters++;
        else others += !strchr(" +-()./'", (int)MIN(c, 127));
    }
    char *mail = address_in(t);
    s->mails += mail != NULL;
    s->numbers += digits >= 6 && !letters && !others;
    s->words += letters && !digits && !others && strlen(t) < 80;
    free(mail);
    if (!s->filled++) s->first = xstrdup(t), s->same = true;
    else s->same &= str_eq(s->first, t);
}
static void by_content(Column *cols, const Seen *seen, int n, int rows) {
    bool mail = false, known = false;
    for (int i = 0; i < n; i++) mail |= cols[i].what == EMAIL, known |= cols[i].what && cols[i].what != MORE && cols[i].what != SKIP;
    for (int i = 0; i < n; i++) if (cols[i].what == MORE && seen[i].filled == rows && rows > 2 && seen[i].same) cols[i].what = SKIP; // the same for everybody
    for (int i = 0; i < n && !mail; i++) if (cols[i].what == MORE && seen[i].mails && 2 * seen[i].mails >= seen[i].filled) cols[i].what = EMAIL, cols[i].type = NULL, mail = true;
    if (known || !mail) return;
    // Not one title is known: the first two columns of words are the name, those of numbers telephones
    int named = 0;
    for (int i = 0; i < n; i++) {
        if (cols[i].what != MORE || 2 * seen[i].filled < rows) continue;
        if (2 * seen[i].words >= seen[i].filled && named < 2) cols[i] = (Column){.what = named++ ? LAST : FIRST};
        else if (2 * seen[i].numbers >= seen[i].filled) cols[i] = (Column){.what = PHONE};
    }
}
static bool table_cards(const char *p, const char *end, Buf *out) {
    Column *cols = xcalloc(MAX_COLS, sizeof *cols);
    char **titles = xcalloc(MAX_COLS, sizeof *titles);
    Seen *seen = xcalloc(MAX_COLS, sizeof *seen);
    const char *begin = p;
    char sep = separator(p, end);
    int n = 0, rows = 0;
    bool row = false, no_titles = false, somebody = false;
    while (!row) {
        char *t = field_next(&p, end, sep, 0, &row), *mail = address_in(t);
        no_titles |= mail != NULL;
        free(mail);
        if (n >= MAX_COLS) { free(t); continue; }
        cols[n] = column_of(t, strlen(t), false);
        if (!cols[n].what) cols[n].what = MORE;
        if (cols[n].what == MORE) cols[n].type = *t ? t : NULL;
        titles[n++] = t;
    }
    if (no_titles) { // the first line is somebody already
        p = begin;
        for (int i = 0; i < n; i++) cols[i] = (Column){.what = MORE};
    }
    for (int pass = 0; pass < 2; pass++) { // first only to see what this file is like
        const char *s = p;
        Person one = {0};
        while (s < end) {
            bool any = false;
            row = false;
            for (int c = 0; !row; c++) {
                char *t = field_next(&s, end, sep, n, &row);
                int v[3];
                char mark;
                any |= *t != 0;
                if (pass) { say(&one, c < n ? cols[c] : (Column){.what = MORE}, t); continue; }
                if (c < n) see(&seen[c], t);
                if (c < n && cols[c].what == BIRTH && three_numbers(t, v, &mark) && mark != '.' && v[0] <= 31 && (v[0] > 12) != (v[1] > 12)) w.order_known = true, w.day_first = v[0] > 12;
                free(t);
            }
            rows += !pass && any;
            if (!pass) continue;
            if (w.people < MAX_PEOPLE) put_person(out, &one);
            else w.left.lines += any;
            person_clear(&one);
        }
        vec_free(&one.said);
        if (pass) break;
        by_content(cols, seen, n, rows);
        for (int i = 0; i < n; i++) {
            somebody |= cols[i].what == FULL || cols[i].what == FIRST || cols[i].what == LAST || cols[i].what == EMAIL || cols[i].what == PHONE || cols[i].what == COMPANY;
            if (cols[i].what == BIRTH && cols[i].abroad && !w.order_known) w.order_known = w.day_first = true; // nobody but English writes the month first
        }
        if (!somebody) break;
    }
    put_the_groups(out);
    for (int i = 0; i < n; i++) free(titles[i]), free(seen[i].first);
    free(cols);
    free(titles);
    free(seen);
    return somebody;
}

// ── LDIF, RFC 2849 ──────────────────────────────────────────────
static char *unbase64(const char *s) {
    Buf raw = {0}, text = {0};
    u32 bits = 0;
    int n = 0;
    for (; *s && *s != '='; s++) {
        int v = *s >= 'A' && *s <= 'Z' ? *s - 'A' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 26 : *s >= '0' && *s <= '9' ? *s - '0' + 52 : *s == '+' ? 62 : *s == '/' ? 63 : -1;
        if (v < 0) continue;
        bits = bits << 6 | (u32)v;
        if ((n += 6) >= 8) n -= 8, buf_ch(&raw, (char)(bits >> n & 255));
    }
    charset_to_utf8("utf-8", raw.p ? raw.p : "", raw.n, &text);
    buf_free(&raw);
    size_t k = 0;
    for (size_t i = 0; i < text.n; i++) if (text.p[i]) text.p[k++] = text.p[i];
    text.p[k] = 0;
    return text.p;
}
static bool ldif_cards(const char *p, const char *end, Buf *out) {
    Person one = {0};
    int people = 0;
    while (p < end && people < MAX_PEOPLE) {
        Buf line = {0};
        buf_add(&line, "", 0);
        for (;;) { // a line that begins with a space belongs to the one before
            const char *stop = memchr(p, '\n', (size_t)(end - p));
            size_t n = (size_t)((stop ? stop : end) - p);
            while (n && p[n - 1] == '\r') n--;
            for (size_t i = 0; i < n; i++) if (p[i]) buf_ch(&line, p[i]);
            p = stop ? stop + 1 : end;
            if (p >= end || *p != ' ') break;
            p++;
        }
        char *colon = strchr(line.p, ':');
        if (!line.p[0]) {
            if (one.said.n) people++, put_person(out, &one), person_clear(&one);
        } else if (colon && line.p[0] != '#') {
            const char *v = colon + 1;
            bool coded = *v == ':', elsewhere = *v == '<'; // a file on the computer it came from: not ours to open
            if (coded) v++;
            while (*v == ' ') v++;
            if (!elsewhere) say(&one, column_of(line.p, (size_t)(colon - line.p), true), coded ? unbase64(v) : xstrdup(v));
        }
        buf_free(&line);
    }
    if (one.said.n) people++, put_person(out, &one), person_clear(&one);
    vec_free(&one.said);
    return people > 0;
}

// ── The file ────────────────────────────────────────────────────
// Outlook writes in the character set of its Windows and does not say which. The right one is that in which the first line says what its columns are, and among several of those, or
// where the first line is plain, the one in which the names are names. vcard_set says which it was, and whether that is sure; whoever asks for one himself writes VCARD_AS before it
static void table_charset(const char *data, size_t size, bool ldif) {
    VcardSet *is = vcard_set();
    const char *nl = memchr(data, '\n', size);
    const size_t line = nl ? (size_t)(nl - data) : size;
    CharsetWords words = {0};
    u32 fit = 0;
    int most = 0;
    *is = (VcardSet){.set = "utf-8", .sure = true};
    if (str_eq(charset_likely(data, size), "utf-8")) return;
    const char *set;
    for (int i = 0; !ldif && (set = charset_way(i)); i++) {
        Buf t = {0};
        charset_to_utf8(set, data, line, &t);
        const char *p = t.p, *end = t.p + t.n;
        const char sep = separator(p, end);
        int known = 0;
        for (bool row = false; !row;) { char *title = field_next(&p, end, sep, 0, &row); known += column_of(title, strlen(title), false).what != NOTHING; free(title); }
        buf_free(&t);
        if (known > most) most = known, fit = 0;
        if (known == most) fit |= 1u << i;
    }
    for (const char *p = data, *end = data + size; p < end;) {
        const char *stop = memchr(p, '\n', (size_t)(end - p));
        if (!stop) stop = end;
        charset_words_add(&words, p, (size_t)(stop - p));
        if (words.all.n >= 1 << 15) break;
        p = stop + 1;
    }
    set = charset_of_words(&words, fit, &is->sure); // before the next line writes into the same place
    snprintf(is->set, sizeof is->set, "%s", set);
}
bool contacts_table_cards(const char *data, size_t size, bool ldif, Buf *out, TableLeft *left) {
    Buf text = {0};
    static const char as[] = VCARD_AS ":";
    const bool wide = size >= 2 && (!memcmp(data, "\xFF\xFE", 2) || !memcmp(data, "\xFE\xFF", 2));
    const char *nl = size > sizeof as && !memcmp(data, as, sizeof as - 1) ? memchr(data, '\n', size) : NULL;
    if (nl) {
        *vcard_set() = (VcardSet){.sure = true};
        snprintf(vcard_set()->set, sizeof vcard_set()->set, "%.*s", (int)MIN(strcspn(data + sizeof as - 1, "\r\n"), 15), data + sizeof as - 1);
        size -= (size_t)(nl + 1 - data), data = nl + 1;
    } else if (wide) *vcard_set() = (VcardSet){.set = "utf-16", .sure = true};
    else table_charset(data, size, ldif);
    charset_to_utf8(vcard_set()->set, data, size, &text);
    w = (typeof(w)){0};
    const bool ok = ldif ? ldif_cards(text.p, text.p + text.n, out) : table_cards(text.p, text.p + text.n, out);
    buf_free(&text);
    *left = w.left;
    return ok && out->n;
}
static bool ends(const char *path, const char *with) { // CONTACTS.CSV too
    size_t n = strlen(path), k = strlen(with);
    return n > k && str_ieq(path + n - k, with);
}
static bool is_ldif(const char *path) { return ends(path, ".ldif") || ends(path, ".ldi"); }
static bool is_table(const char *path) { return ends(path, ".csv") || ends(path, ".tsv"); }
// In the box, docs/sandbox.md. The first byte says .ldif or not. The answer: 1, or 0 when nobody is in the file, what was
// left out, the character set, and the cards
void box_do_table(const u8 *p, size_t n, Buf *out) {
    Buf cards = {0};
    TableLeft left = {0};
    bool any = n > 1 && contacts_table_cards((const char *)p + 1, n - 1, p[0], &cards, &left);
    buf_ch(out, any);
    buf_add(out, &left, sizeof left);
    buf_add(out, vcard_set(), sizeof(VcardSet));
    if (any) buf_add(out, cards.p, cards.n);
    buf_free(&cards);
}
bool contacts_file(const char *path) { return ends(path, ".vcf") || is_table(path) || is_ldif(path); }
static struct { int fresh, known; TableLeft left; } brought; // since contacts_brought was asked last
static void count_in(const TableLeft *left) {
    int fresh = 0, known = 0;
    contacts_imported(&fresh, &known);
    brought.fresh += fresh, brought.known += known;
    if (left) brought.left.lines += CLAMP(left->lines, 0, 1 << 28), brought.left.exchange += CLAMP(left->exchange, 0, 1 << 28); // it came out of the box
}
typedef struct { ContactFile f; TableLeft left; bool table; } PeopleRead;
ContactFile *contacts_read_in(void *read) { return &((PeopleRead *)read)->f; }
void contacts_read_drop(void *read) { contacts_read_free(contacts_read_in(read)); free(read); }
void *contacts_bring_read_as(const char *path, const char *set) { // NULL: whatever it is
    PeopleRead *r = xcalloc(1, sizeof *r);
    const bool ldif = is_ldif(path);
    r->table = ldif || is_table(path);
    Map m = r->table || set ? map_file(path) : (Map){0};
    if (!m.p) { contacts_read(path, &r->f); return r; } // of one that is not there it says why
    r->f.n = -1;
    Buf in = {0}, cards = {0};
    enum { HEAD = 1 + sizeof(TableLeft) + sizeof(VcardSet) };
    bool read = m.n <= 200u << 20;
    if (r->table) buf_ch(&in, ldif);
    if (set) buf_fmt(&in, VCARD_AS ":%s\r\n", set);
    if (read) buf_add(&in, m.p, m.n);
    double seconds = 2 + (double)m.n / (20 << 20);
    unmap(m);
    if (read && !r->table) contacts_read_text(in.p, in.n, &r->f);
    read = read && r->table && box_work(JOB_TABLE, in.p, in.n, seconds, &cards) && cards.n >= HEAD;
    buf_free(&in);
    if (!r->table) return r;
    if (!read) snprintf(r->f.err, sizeof r->f.err, "%s", tr("This file could not be read."));
    else if (cards.p[0]) {
        VcardSet is;
        memcpy(&r->left, cards.p + 1, sizeof r->left);
        memcpy(&is, cards.p + 1 + sizeof r->left, sizeof is);
        contacts_read_text(cards.p + HEAD, cards.n - HEAD, &r->f);
        r->f.unsure = !*(const u8 *)&is.sure;
        is.set[sizeof is.set - 1] = 0;
        snprintf(r->f.set, sizeof r->f.set, "%s", str_line(is.set));
    } else snprintf(r->f.err, sizeof r->f.err, "%s", tr("No names or addresses were found in this file. The first line of a table has to say what its columns are, for example Name and Email."));
    buf_free(&cards);
    return r;
}
void *contacts_bring_read(const char *path) { return contacts_bring_read_as(path, NULL); }
typedef struct { char *path; PeopleRead *read; } AtHand;
static Vec(AtHand) at_hand;
void contacts_bring_at_hand(const char *path, void *read) {
    if (path) { vec_push(&at_hand, ((AtHand){xstrdup(path), read})); return; }
    for (int i = 0; i < at_hand.n; i++) free(at_hand.v[i].path), contacts_read_free(&at_hand.v[i].read->f), free(at_hand.v[i].read);
    vec_free(&at_hand);
}
bool contacts_bring(const char *path, char err[256]) {
    PeopleRead *r = NULL;
    for (int i = 0; i < at_hand.n && !r; i++) if (!strcmp(at_hand.v[i].path, path)) { r = at_hand.v[i].read; free(at_hand.v[i].path); vec_del(&at_hand, i); }
    if (!r) r = contacts_bring_read(path);
    const bool ok = contacts_import_read(&r->f, err);
    if (ok) count_in(r->table ? &r->left : NULL);
    free(r);
    return ok;
}
static void counted(Buf *b, const char *before, int n, const char *one, const char *many) {
    if (!n) return;
    buf_str(b, before);
    if (n == 1) buf_str(b, one);
    else buf_fmt(b, many, n); // NOLINT: the callers' formats
}
void contacts_brought(char *out, int n) {
    Buf b = {0};
    if (!brought.fresh) buf_str(&b, tr("There were no new contacts in this file."));
    else {
        counted(&b, "", brought.fresh, tr("Imported 1 contact"), tr("Imported %d contacts"));
        counted(&b, ", ", brought.known, tr("1 was there already"), tr("%d were there already"));
        if (brought.left.lines || brought.left.exchange) buf_ch(&b, '.');
    }
    counted(&b, " ", brought.left.lines, tr("1 line had no name, address or number."), tr("%d lines had no name, address or number."));
    counted(&b, " ", brought.left.exchange, tr("1 address was left out: it works only inside its own company."), tr("%d addresses were left out: they work only inside their own company."));
    if (out) snprintf(out, (size_t)n, "%s", b.p);
    buf_free(&b);
    memset(&brought, 0, sizeof brought);
}
