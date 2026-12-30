// uses: base/base.c pim/vcard.c pim/ics_line.c pim/mime_code.c pim/charset.c draw/image*.c draw/inflate.c
#include "pim/pim.h"
#include "pim/mime_code.h"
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
    CHECK(vcard_parse(s, strlen(s), &v) == 1);
    Contact *c = v[0];
    SAME(c->name, "Dr. Nino Maria Beridze"); SAME(c->nickname, "Nini"); SAME(c->company, "Post, Ltd, Letters"); SAME(c->title, "Director"); SAME(c->notes, "one\ntwo, three;");
    CHECK(c->emails.n == 3); SAME(c->emails.v[0].value, "work@x.ge"); SAME(c->emails.v[0].label, "work"); SAME(c->emails.v[1].label, "home"); SAME(c->emails.v[2].label, "Boat");
    CHECK(c->phones.n == 3); SAME(c->phones.v[0].label, "mobile"); SAME(c->phones.v[1].label, "fax"); SAME(c->phones.v[2].label, "main");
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
    drop_all(v, 1);
}
static void test_old(void) {
    static const char s[] = // Outlook and old telephones
        "BEGIN:VCARD\nVERSION:2.1\nN;LANGUAGE=ru;CHARSET=windows-1251:\xCF\xE5\xF2\xF0\xEE\xE2;\xC8\xE2\xE0\xED\nFN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:=E1=83=9C=E1=83=98=\n=E1=83=9C=E1=83=9D\n"
        "TEL;CELL;VOICE:+995 1\nTEL;WORK;FAX:2\nEMAIL;PREF;INTERNET:a@x.ge\nADR;WORK;ENCODING=QUOTED-PRINTABLE:;;Street 1=0D=0AFloor 2;Town;Region;123;Land\nBDAY:19960415\nAGENT:\nBEGIN:VCARD\nFN:Agent\nEND:VCARD\n"
        "PHOTO;PNG;BASE64:\n " PNG "\n\nNOTE;ENCODING=QUOTED-PRINTABLE:a=3Db\nEND:VCARD\nBEGIN:VCARD\nVERSION:2.1\nN:\xCF\xE5\xF2\xF0\xEE\xE2;X\nEND:VCARD\nBEGIN:VCARD\nEND:VCARD\nBEGIN:VCARD\nEMAIL:only@x.ge";
    Contact **v;
    int n = vcard_parse(s, strlen(s), &v);
    CHECK(n == 3);
    SAME(v[0]->name, "ნინო"); SAME(v[0]->phones.v[0].label, "mobile"); SAME(v[0]->phones.v[1].label, "fax"); SAME(v[0]->notes, "a=b"); CHECK(v[0]->birthday == 19960415 && v[0]->photo);
    SAME(v[0]->addresses.v[0].value, "Street 1\nFloor 2\nTown, Region 123\nLand"); SAME(v[0]->emails.v[0].label, "");
    SAME(v[1]->name, "X Ïåòðîâ"); SAME(v[2]->name, "only@x.ge");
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
        "item1.EMAIL:a", "item1.X-ABLabel:_$!<", ">!$_\n", "BDAY:", "--04", "1999-12-31", "PHOTO;ENCODING=b:", PNG, "MEMBER:", "UID:", "a@b", "\"", "^n", "TEL;PREF:1", "EMAIL;PREF:2\n", "KIND:group\n", "\xE1\x83", "data:image/png;base64,"};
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
int main(void) {
    test_lines();
    test_apple(); test_old(); test_noise(); test_photos();
    printf("vcard: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
