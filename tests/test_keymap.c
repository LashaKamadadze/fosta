// uses: base/base.c wl/keymap.c wl/keysym.c wl/compose.c
// The expected results in tests/data/keymap/*.txt are libxkbcommon's own,
// written by tests/tools/wl_keymap_compare.c, which compares far more.
#include "wl/keymap.h"
#include "wl/wl.h"
#include <unistd.h>
#include <assert.h>

#define DATA "tests/data/keymap/"

static Keymap *load(const char *name) {
    Buf b = {0};
    char path[256];
    snprintf(path, sizeof path, DATA "%s.xkb", name);
    if (!read_file(path, &b)) die("%s is missing", path);
    Keymap *k = keymap_parse(b.p, b.n);
    if (!k) die("%s was not understood", path);
    buf_free(&b);
    return k;
}
static int compare(const char *map, const char *expected) {
    Keymap *k = load(map);
    Buf b = {0};
    char path[256], *save = NULL;
    snprintf(path, sizeof path, DATA "%s.txt", expected);
    if (!read_file(path, &b)) die("%s is missing", path);
    int lines = 0, wrong = 0;
    for (char *l = strtok_r(b.p, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        unsigned code, group, mods, used, got;
        char what[64];
        if (sscanf(l, "%u %u %x: %63s %x", &code, &group, &mods, what, &used) != 5) continue;
        lines++;
        Sym s = keymap_sym(k, code, mods, group, &got);
        bool ok;
        if (!strncmp(what, "U+", 2)) ok = !(s & (SYM_OTHER | SYM_DEAD | SYM_COMPOSE)) && SYM_VALUE(s) == strtoul(what + 2, NULL, 16);
        else {
            Sym want = sym_from_name(what, strlen(what));
            ok = s == want || (s & want & SYM_OTHER); // one may have been given by number
        }
        if (ok && got == used) continue;
        if (wrong++ < 5) printf("%s: %s, got %x used %x\n", map, l, s, got);
    }
    printf("%s: %d of %d as libxkbcommon says\n", map, lines - wrong, lines);
    buf_free(&b);
    keymap_free(k);
    return wrong + (lines < 100);
}

static void shortcuts(void) {
    Keymap *k = load("us_ge");
    assert(keymap_base(k, 38, 0) == 'a' && keymap_base(k, 38, 1) == 0x10D0); // ა
    assert(keymap_latin(k, 38, 1) == 'a' && keymap_latin(k, 54, 1) == 'c');
    assert(keymap_latin(k, 61, 0) == '/');
    assert(keymap_mods(k, 1) == MOD_SHIFT && keymap_mods(k, 4) == MOD_CTRL && keymap_mods(k, 8) == MOD_ALT && keymap_mods(k, 64) == MOD_SUPER);
    assert(!keymap_mods(k, 0x92)); // Caps Lock, Num Lock, AltGr
    assert(keymap_repeats(k, 38) && keymap_repeats(k, 116) && !keymap_repeats(k, 50) && !keymap_repeats(k, 37));
    keymap_free(k);
    k = load("de_fr_ru_il");
    assert(keymap_latin(k, 29, 0) == 'z' && keymap_latin(k, 38, 1) == 'q'); // each Latin layout keeps its own letters
    assert(keymap_latin(k, 29, 2) == 'z' && keymap_latin(k, 29, 3) == 'z'); // Russian and Hebrew take the first one's
    keymap_free(k);
    // No Latin layout at all
    static const char ru[] = "xkb_keymap { xkb_keycodes { <A> = 38; }; xkb_symbols { key <A> { [ Cyrillic_ef, Cyrillic_EF ] }; }; };";
    k = keymap_parse(ru, sizeof ru - 1);
    assert(k && keymap_base(k, 38, 0) == 0x444 && keymap_latin(k, 38, 0) == 'a' && keymap_sym(k, 38, 2, 0, NULL) == 0x424);
    keymap_free(k);
    // The few keys of a tool like wtype, numbered as they come: 'c' stands where others have 'w'
    static const char few[] = "xkb_keymap { xkb_keycodes { <A> = 25; <B> = 24; }; xkb_symbols { key <A> { [ c ] }; key <B> { [ 7 ] }; }; };";
    k = keymap_parse(few, sizeof few - 1);
    assert(k && keymap_latin(k, 25, 0) == 'c' && keymap_latin(k, 24, 0) == '7');
    keymap_free(k);
}
static void odd_forms(void) {
    static const char t[] =
        "xkb_keymap {\n// a comment\nxkb_keycodes \"x\" { minimum = 8; <Q> = 24; <W> = 25; <E>=26; <L>=27; alias <X> = <W>; <BIG> = 4294967295; };\n"
        "xkb_types \"x\" { virtual_modifiers LevelThree; type \"ODD\" { modifiers = Shift+LevelThree; map[Shift] = Level2; map[LevelThree] = 3; }; };\n"
        "xkb_compatibility \"x\" { interpret ISO_Level3_Shift+AnyOf(all) { virtualModifier = LevelThree; useModMapMods = level1; action = SetMods(modifiers=LevelThree); }; };\n"
        "xkb_symbols \"x\" { key.repeat = Yes; key <Q> { type = \"ODD\", [ q, Q, at ] };\n"
        "  key <X> { repeat = No, symbols[Group1] = [ { a, b }, U10D0 ], actions[Group1] = [ NoAction(), SetMods(modifiers = Shift) ] };\n"
        "  key <E> { [ 0x65, 0x100010d0 ], [ dead_acute, Multi_key ] };\n"
        "  key <L> { [ ISO_Level3_Shift ] }; modifier_map Mod5 { <L> }; key <NONE> { [ x ] }; };\n};\n";
    Keymap *k = keymap_parse(t, sizeof t - 1);
    assert(k);
    assert(keymap_sym(k, 24, 0, 0, NULL) == 'q' && keymap_sym(k, 24, 1, 0, NULL) == 'Q' && keymap_sym(k, 24, 0x80, 0, NULL) == '@');
    Sym s[4];
    assert(keymap_syms(k, 25, 0, 0, s, 4, NULL) == 2 && s[0] == 'a' && s[1] == 'b' && keymap_sym(k, 25, 1, 0, NULL) == 0x10D0);
    assert(!keymap_repeats(k, 25) && keymap_repeats(k, 24));
    assert(keymap_sym(k, 26, 0, 1, NULL) == (SYM_DEAD | 0x301) && keymap_sym(k, 26, 1, 1, NULL) == SYM_COMPOSE);
    assert(keymap_sym(k, 26, 0, 2, NULL) == 'e'); // groups wrap
    assert(!keymap_sym(k, 4000000000u, 0, 0, NULL) && !keymap_sym(k, 99, 0, 4000000000u, NULL));
    keymap_free(k);
}

// Feeds the names, separated by spaces, and compares everything typed
static void types(const char *names, const char *want) {
    Compose c = {0};
    Buf got = {0};
    char copy[128], *save = NULL;
    snprintf(copy, sizeof copy, "%s", names);
    for (char *n = strtok_r(copy, " ", &save); n; n = strtok_r(NULL, " ", &save)) {
        char out[32] = "";
        Sym s = sym_from_name(n, strlen(n));
        int r = compose_feed(&c, s, out);
        if (r == COMPOSE_TEXT) buf_str(&got, out);
        if (r == COMPOSE_NONE && SYM_VALUE(s) >= 0x20 && !(s & SYM_OTHER)) buf_utf8(&got, SYM_VALUE(s));
    }
    if (strcmp(got.p ? got.p : "", want)) die("%s typed %s, not %s", names, got.p ? got.p : "nothing", want);
    buf_free(&got);
}
static void compose(void) {
    types("dead_acute e", "é");
    types("dead_acute E x", "Éx");
    types("dead_diaeresis Shift_L U", "Ü");
    types("dead_acute dead_acute", "´");
    types("dead_circumflex space", "^");
    types("dead_circumflex dead_acute a", "ấ");
    types("dead_acute dead_circumflex A", "Ấ");
    types("dead_acute x", "'x");
    types("dead_tilde Greek_alpha", "ᾶ");
    types("dead_acute dead_diaeresis Greek_iota", "ΐ");
    types("dead_acute Escape e", "e");
    types("dead_abovedot i dead_abovedot I", "\xCB\x99iİ");
    types("Multi_key apostrophe e", "é");
    types("Multi_key e apostrophe", "é");
    types("Multi_key o c", "©");
    types("Multi_key minus minus minus", "—");
    types("Multi_key equal e", "€");
    types("Multi_key less 3", "♥");
    types("Multi_key space space", " ");
    types("Multi_key q z a", "a");
    types("Multi_key dead_acute e", "é");
}
static void write_text(const char *dir, const char *name, const char *text) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    *strrchr(path, '/') = 0;
    make_dirs(path);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    write_file(path, text, strlen(text), 0600);
}
static void compose_files(void) {
    char dir[] = "/tmp/fosta-compose-XXXXXX", cmd[64];
    if (!mkdtemp(dir)) die("no temporary directory");
    write_text(dir, "x/compose.dir", "# a comment\nother/Compose: ka_GE.GEORGIAN-PS\nka/Compose\t\tka_GE.UTF-8\nen_US.UTF-8/Compose: en_US.UTF-8\n");
    write_text(dir, "x/ka/Compose", "<Multi_key> <l> <a> : \"ლარი\" # ლ\n<dead_acute> <e> : \"\\303\\251!\" eacute\n<Multi_key> <1> <2> : \"\\xc2\\xbd\"\n");
    write_text(dir, "x/en_US.UTF-8/Compose", "<Multi_key> <l> <a> : \"en\"\n");
    setenv("HOME", dir, 1);
    setenv("XLOCALEDIR", (snprintf(cmd, sizeof cmd, "%s/x", dir), cmd), 1);
    unsetenv("XCOMPOSEFILE");
    setenv("LC_ALL", "ka_GE.utf8", 1);
    compose_forget();
    types("Multi_key l a x", "ლარიx");
    types("dead_acute e", "é!");        // the file wins
    types("dead_acute a", "á");         // and where it says nothing, our rules
    types("Multi_key KP_1 KP_2", "½");
    types("Multi_key l Shift_L a", "ლარი");
    types("Multi_key l q a", "a");
    setenv("LC_ALL", "xx_YY", 1);       // unknown: the common one
    compose_forget();
    types("Multi_key l a", "en");
    setenv("LC_ALL", "ka_GE.UTF-8", 1);
    // The user's own, which includes the system's and changes it; and one that includes itself
    write_text(dir, ".XCompose", "include \"%L\"\ninclude \"%H/.XCompose\"\n<Multi_key> <l> <a> : \"\\\"mine\\\"\"\n<Multi_key> <o> : U263A\n"
        "<Multi_key> <o> <o> <o> : \"three\"\n<Multi_key> <b> : \"never closed\n<Multi_key> <c\n<Multi_key> <NoSuchKey> : \"x\"\n: \"x\"\n<Multi_key> : \"\"\n");
    compose_forget();
    types("Multi_key l a", "\"mine\"");
    types("Multi_key 1 2", "½");
    types("Multi_key o o o", "three");
    types("UFEFB", "لا");
    setenv("XCOMPOSEFILE", (snprintf(cmd, sizeof cmd, "%s/x/ka/Compose", dir), cmd), 1);
    compose_forget();
    types("Multi_key l a", "ლარი");
    // Rubbish
    Buf b = {0};
    for (int i = 0; i < 20000; i++) buf_fmt(&b, "<Multi_key> <%c> <U%04X> <\\\"\\x : \"%c\\%o\n", 'a' + i % 26, 0x100 + i, i % 255 + 1, i);
    write_text(dir, "bad", b.p);
    buf_free(&b);
    setenv("XCOMPOSEFILE", (snprintf(cmd, sizeof cmd, "%s/bad", dir), cmd), 1);
    setenv("HOME", "/nonexistent", 1);
    setenv("XLOCALEDIR", "/nonexistent", 1);
    compose_forget();
    types("dead_acute e", "é");
    compose_forget();
    static const char *const made[] = {"x/compose.dir", "x/ka/Compose", "x/en_US.UTF-8/Compose", ".XCompose", "bad", "x/ka", "x/en_US.UTF-8", "x", ""};
    for (int i = 0; i < COUNT(made); i++) {
        char path[300];
        snprintf(path, sizeof path, "%s/%s", dir, made[i]);
        remove(path);
    }
}
static void hostile(void) {
    // Cut short, bytes changed, pieces repeated: nothing may crash or take long
    Buf b = {0};
    if (!read_file(DATA "us_ge_numbers.xkb", &b)) die("no keymap");
    u32 seed = 1;
    char *copy = xmalloc(b.n);
    double start = now_s();
    for (int round = 0; round < 300 && now_s() - start < 3; round++) {
        memcpy(copy, b.p, b.n);
        size_t n = b.n;
        for (int i = 0; i < 1 + round % 40; i++) {
            seed = seed * 1103515245 + 12345;
            size_t at = (seed >> 8) % n;
            static const char odd[] = "{}[]();<>\"+=0,\0\xff";
            copy[at] = odd[seed % (sizeof odd - 1)];
        }
        if (round % 3 == 0) n = (seed >> 4) % n;
        Keymap *k = keymap_parse(copy, n);
        for (u32 c = 0; k && c < 800; c++) { u32 used; Sym s[4]; keymap_syms(k, c, seed ^ c, c % 5, s, 4, &used); keymap_latin(k, c, c % 3); }
        keymap_free(k);
    }
    free(copy);
    buf_free(&b);
    Buf deep = {0};
    buf_str(&deep, "xkb_symbols {");
    for (int i = 0; i < 300000; i++) buf_str(&deep, "key <A> {[{(");
    assert(!keymap_parse(deep.p, deep.n));
    buf_free(&deep);
    assert(!keymap_parse("", 0) && !keymap_parse("xkb_keymap", 10));
}

int main(void) {
    int wrong = compare("us_ge", "us_ge") + compare("us_ge_numbers", "us_ge") + compare("de_fr_ru_il", "de_fr_ru_il") + compare("es_dvorak_gr", "es_dvorak_gr");
    shortcuts();
    odd_forms();
    setenv("XCOMPOSEFILE", "/nonexistent", 1); // our own rules
    setenv("HOME", "/nonexistent", 1);
    char none[] = "/tmp/fosta-no-compose-XXXXXX", list[60];
    if (!mkdtemp(none) || !write_file((snprintf(list, sizeof list, "%s/compose.dir", none), list), "", 0, 0600)) die("no temporary directory");
    setenv("XLOCALEDIR", none, 1); // a list that names nothing: where the system has files of its own they are not looked for
    compose();
    unlink(list), rmdir(none);
    compose_files();
    hostile();
    return wrong != 0;
}
