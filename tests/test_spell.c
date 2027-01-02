// uses: base/base.c pim/spell.c pim/spell_load.c pim/spell_check.c pim/charset.c
// Small dictionaries that use what the large ones use. Every verdict below is
// hunspell's own (1.7.5); with the real en_US, de_DE and ru_RU lists the two
// agreed on more than 99.9 % of 100 000 words each.
#include "steady.h"
static double wall;
[[maybe_unused]] static double held_up_s(void) { return wall += 1; } // a machine so busy that a second goes by between any two looks at the clock: what is found must not depend on it
#define now_s held_up_s
#include "../src/pim/spell_suggest.c"
#undef now_s
#include "pim/pim.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))

typedef struct { const char *name, *aff, *dic, *yes, *no; } Case;
static const Case cases[] = {
    {"en_XX", // affixes, two of them crossed, compounds by rule, apostrophes, capitals
     "SET UTF-8\nTRY esianrtolcdugmphbyfvkwzESIANRTOLCDUGMPHBYFVKWZ'\nICONV 1\nICONV ’ '\nNOSUGGEST !\nCOMPOUNDMIN 1\nONLYINCOMPOUND c\nCOMPOUNDRULE 2\nCOMPOUNDRULE n*1t\nCOMPOUNDRULE n*mp\n"
     "PFX U Y 1\nPFX U 0 un .\nSFX S Y 4\nSFX S y ies [^aeiou]y\nSFX S 0 s [aeiou]y\nSFX S 0 es [sxzh]\nSFX S 0 s [^sxzhy]\nSFX M Y 1\nSFX M 0 's .\n"
     "SFX P Y 3\nSFX P y iness [^aeiou]y\nSFX P 0 ness [aeiou]y\nSFX P 0 ness [^y]\nREP 2\nREP alot a_lot\nREP f ph\n",
     "24\n0/nm\n1/n1\n1st/p\n1th/tc\n2/nm\n2nd/p\n2th/tc\n3/nm\nbox/S\ncity/SM\nParis/M\nNATO/M\nhappy/UP\nboy/SM\nphone/S\na\nlot/S\nwell\nknown/U\nfuck/!\nletter/SM\nhello\ne.g.\nMcDonald/SM\n",
     "box boxes city cities city's city’s Paris PARIS Paris's PARIS'S NATO NATO's happy unhappy unhappiness Unhappiness UNHAPPINESS boys 21st 12th 102nd 11th well-known Well-Known hello. Hello HELLO 3.14 1,000 -hello e.g. "
     "McDonald MCDONALD fuck unknown",
     "boxs citys citys' paris nato Nato's hapiness unbox 1th 11st 21th alot a-lott hELLO mcdonald Mcdonald helo fone uncity"},
    {"de_XX", // compounds of begin, middle and end, sharp s, forbidden and must-keep words
     "SET ISO8859-1\nTRY esijanrtolcdugmphbyfvkwqxz\xE4\xFC\xF6\xDF\nCHECKSHARPS\nCOMPOUNDBEGIN x\nCOMPOUNDMIDDLE y\nCOMPOUNDEND z\nFORBIDDENWORD d\nCOMPOUNDPERMITFLAG c\nONLYINCOMPOUND o\nNEEDAFFIX h\nKEEPCASE w\nCOMPOUNDMIN 2\n"
     "BREAK 2\nBREAK -\nBREAK .\nSFX N Y 1\nSFX N 0 n .\nSFX E Y 1\nSFX E 0 e .\nSFX j Y 1\nSFX j 0 s/xoc .\nPFX i Y 1\nPFX i 0 -/coy .\n",
     "14\nArbeit/x\nArbeit/jh\narbeit/zoy\nHaus/xE\nhaus/zoyE\nTag/x\ntag/zoE\nStra\xDF" "e/xN\nstra\xDF" "e/zoyN\ngr\xFCn\nHaustag/d\nist\nQm/w\ngut/x\nT\xFCr\n",
     "Arbeit Haus Hause Arbeitshaus Arbeithaus Haustage Straße STRASSE STRAßE Hausstraße HAUSSTRASSE grün Grün GRÜN Tür Tag-Haus gut Qm Arbeitstag Arbeitstage Hausarbeittag Haushaus",
     "haus arbeitshaus Haustag Straßenhaus Strassen tür Türhaus grünhaus QM qm Arbeits hausTag istgut"},
    {"num", // numbers as flags, aliases for sets of them, suffixes on suffixes
     "SET UTF-8\nFLAG num\nTRY aeiou\nNEEDAFFIX 900\nCIRCUMFIX 901\nAF 3\nAF 1,2\nAF 3\nAF 10,900\nSFX 1 Y 1\nSFX 1 0 er/2 .\nSFX 2 Y 1\nSFX 2 0 s .\nSFX 3 Y 2\nSFX 3 a ata .\nSFX 3 0 x/901 .\nPFX 10 Y 1\nPFX 10 0 ge .\n",
     "3\nwork/1\nmala/2\nmacht/3\n", "work worker works malax mala malata gemacht", "worke workss macht malatas gework workers"},
    {"ru_XX", // another alphabet and another character set
     "SET KOI8-R\nTRY \xC9\xC1\xCF\xC5\nSFX A Y 2\nSFX A \xC1 \xD9 \xC1\nSFX A \xC1 \xC5 \xC1\n", "3\n\xCD\xC1\xCD\xC1/A\n\xCD\xCF\xD3\xCB\xD7\xC1\n\xED\xCF\xD3\xCB\xD7\xC1/A\n",
     "мама мамы маме Мама МАМА МАМЫ Москва Москве МОСКВЕ мама-мама", "мам мамо москве мАма мамма"},
    {"long", // two letters to a flag, three equal letters at a seam, a part twice
     "SET UTF-8\nFLAG long\nCOMPOUNDFLAG Zz\nCHECKCOMPOUNDTRIPLE\nSIMPLIFIEDTRIPLE\nCHECKCOMPOUNDDUP\nCHECKCOMPOUNDREP\nREP 1\nREP y ie\nCOMPOUNDMIN 2\nSFX Aa Y 1\nSFX Aa 0 en .\nIGNORE \xC2\xAD\n",
     "6\nschiff/Zz\nfahrt/ZzAa\nroll/Zz\nladen/Zz\nspy/Zz\nspieladen\n", "schiff schiffahrt rolladen schiffladen fahrten", "schifffahrt schifffahrten rollladen fahrtfahrt spyladen schif"},
};
static char dir[] = "/tmp/fosta-spell-XXXXXX";
static void put(const char *name, const char *ending, const char *text) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s%s", dir, name, ending);
    CHECK(write_file(path, text, strlen(text), 0600));
}
static void words(const Case *c, bool want) {
    for (const char *s = want ? c->yes : c->no; *s;) {
        size_t n = strcspn(s, " ");
        checks++;
        if (spell_ok(s, (int)n) != want) bad++, printf("%s: %.*s should be %s\n", c->name, (int)n, s, want ? "right" : "wrong");
        s += n + (s[n] == ' ');
    }
}
static void first(const char *word, const char *want) {
    char out[8][64];
    int n = spell_suggest(word, (int)strlen(word), out, 8);
    checks++;
    if (!n || strcmp(out[0], want)) bad++, printf("for %s: %s instead of %s (%d)\n", word, n ? out[0] : "nothing", want, n);
}
static u32 seed = 11;
static u32 rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

static int unread(void) { // the list is there, and cannot be read when the first word is learned (646)
    char path[300];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/fosta/words.txt", dir);
    CHECK(!chmod(path, 0) && spell_load("en-xx"));
    spell_learn("Batumi");
    CHECK(spell_ok("Batumi", 6) && !chmod(path, 0600) && read_file(path, &b) && !strstr(b.p, "Batumi") && strstr(b.p, "Fosta"));
    spell_learn("Poti");
    b.n = 0;
    CHECK(read_file(path, &b) && !strcmp(b.p, "Batumi\nFosta\nPoti\nფოსტა\n"));
    buf_free(&b);
    return bad != 0;
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1) { snprintf(dir, sizeof dir, "%s", argv[1]); return unread(); }
    CHECK(mkdtemp(dir) != NULL);
    char path[300];
    setenv("HOME", dir, 1); setenv("XDG_CONFIG_HOME", dir, 1); setenv("DICPATH", dir, 1); setenv("XDG_DATA_DIRS", "/nonexistent", 1); setenv("XDG_DATA_HOME", "/nonexistent", 1);
    CHECK(spell_ok("anythng", 7)); // no dictionary, no complaints
    for (int i = 0; i < COUNT(cases); i++) { put(cases[i].name, ".aff", cases[i].aff); put(cases[i].name, ".dic", cases[i].dic); }
    char names[20][16];
    int n = spell_available(names, 20), found = 0;
    for (int i = 0; i < n; i++) for (int k = 0; k < COUNT(cases); k++) found += !strcmp(names[i], cases[k].name);
    CHECK(found == COUNT(cases));
    if (getenv("KEEP")) { puts(dir); return 0; }
    for (int i = 0; i < COUNT(cases); i++) { CHECK(spell_load(cases[i].name)); words(&cases[i], true); words(&cases[i], false); }

    CHECK(spell_load("en-xx,ru_XX") && spell_ok("happy", 5) && spell_ok("мамы", 8) && !spell_ok("мамк", 8) && spell_ok("გამარჯობა", 27)); // no Georgian list: nothing said
    first("fone", "phone"); first("alot", "a lot"); first("leter", "letter"); first("Leter", "Letter"); first("LETER", "LETTER"); first("lettre", "letter"); first("paris", "Paris"); first("hELLO", "hello");
    first("unhapy", "unhappy"); first("citties", "cities"); first("мамо", "мама"); first("helllo", "hello"); first("city’z", "city’s"); first("knwn", "known"); first("wellknown", "well known");
    char out[8][64];
    n = spell_suggest("fuk", 3, out, 8);
    for (int i = 0; i < n; i++) CHECK(!strstr(out[i], "fuck"));
    CHECK(spell_suggest("", 0, out, 8) == 0);

    CHECK(!spell_ok("Fosta", 5));
    spell_learn("Fosta"); spell_learn("ფოსტა"); spell_learn("Fosta");
    CHECK(spell_ok("Fosta", 5) && spell_ok("FOSTA", 5) && !spell_ok("fosta", 5));
    first("Fsota", "Fosta");
    snprintf(path, sizeof path, "%s/fosta/words.txt", dir);
    Buf b = {0};
    CHECK(read_file(path, &b) && !strcmp(b.p, "Fosta\nფოსტა\n"));
    // The list is a link to one kept elsewhere: it stays one, and what is learned goes there (646)
    char real[300];
    struct stat st;
    snprintf(real, sizeof real, "%s/dotwords", dir);
    CHECK(!rename(path, real) && !symlink(real, path));
    spell_learn("Zugdidi");
    b.n = 0;
    CHECK(!lstat(path, &st) && S_ISLNK(st.st_mode) && read_file(real, &b) && !strcmp(b.p, "Fosta\nZugdidi\nფოსტა\n"));
    CHECK(!unlink(path) && !rename(real, path) && write_file(path, "Fosta\nფოსტა\n", 22, 0600));
    if (geteuid()) {
        fflush(stdout);
        pid_t p = fork();
        if (!p) { execl("/proc/self/exe", "spell", dir, NULL); _exit(9); }
        int how = 9;
        CHECK(p > 0 && waitpid(p, &how, 0) == p && !how);
    }
    CHECK(!spell_load("xx_YY,../../etc/passwd") && spell_ok("qqq", 3));

    // Noise: words, and dictionaries with holes in them
    static const char *const bits[] = {"un", "arbeit", "s", "haus", "-", ".", "'", "ß", "SS", "1", "2nd", "мама", "\xFF", "\xE1\x83", "’", " ", "A", "y", "schiff", "fahrt"};
    for (int i = 0; i < COUNT(cases); i++) {
        spell_load(cases[i].name);
        for (int k = 0; k < 200; k++) {
            b.n = 0;
            buf_add(&b, "", 0);
            for (int j = (int)(rnd() % 9); j >= 0; j--) buf_str(&b, bits[rnd() % COUNT(bits)]);
            char *exact = malloc(b.n);
            memcpy(exact, b.p, b.n);
            spell_ok(exact, (int)b.n);
            if (k % 10 == 0) spell_suggest(exact, (int)b.n, out, 8);
            free(exact);
        }
    }
    for (int k = 0; k < 120; k++) {
        const Case *c = &cases[rnd() % COUNT(cases)];
        for (int part = 0; part < 2; part++) {
            b.n = 0;
            buf_str(&b, part ? c->dic : c->aff);
            for (int j = (int)(rnd() % 12); j > 0; j--) b.p[rnd() % b.n] = rnd() % 3 ? "/ \n0-.[]^*?,"[rnd() % 12] : (char)rnd();
            b.n -= rnd() % 4 ? 0 : rnd() % b.n;
            snprintf(path, sizeof path, "%s/noise.%s", dir, part ? "dic" : "aff");
            FILE *f = fopen(path, "w"); // not write_file: that waits for the disk
            fwrite(b.p, 1, b.n, f);
            fclose(f);
        }
        spell_load("");
        spell_load("noise");
        words(&(Case){.name = "", .yes = "", .no = ""}, true);
        for (const char *s = c->yes; *s;) { size_t w = strcspn(s, " "); spell_ok(s, (int)w); if (rnd() % 8 == 0) spell_suggest(s, (int)w, out, 4); s += w + (s[w] == ' '); }
    }
    spell_load("");
    buf_free(&b);
    snprintf(path, sizeof path, "%s/noise.aff", dir); unlink(path);
    snprintf(path, sizeof path, "%s/noise.dic", dir); unlink(path);
    snprintf(path, sizeof path, "%s/fosta/words.txt", dir); unlink(path);
    snprintf(path, sizeof path, "%s/fosta", dir); rmdir(path);
    for (int i = 0; i < COUNT(cases); i++) { snprintf(path, sizeof path, "%s/%s.aff", dir, cases[i].name); unlink(path); snprintf(path, sizeof path, "%s/%s.dic", dir, cases[i].name); unlink(path); }
    rmdir(dir);
    printf("spell: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
