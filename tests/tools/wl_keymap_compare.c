// Compares src/wl/keymap.c with libxkbcommon itself, on keymaps given as files.
// nix shell nixpkgs#libxkbcommon.dev nixpkgs#libxkbcommon: see tests/tools/wl_keymap_compare.sh
#include "wl/keymap.h"
#include "wl/wl.h"
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <locale.h>

static u32 mine_utf32(Sym s) {
    if (s & (SYM_OTHER | SYM_DEAD | SYM_COMPOSE)) return 0;
    s = SYM_VALUE(s);
    return s >= 0x20 && s != 127 && s < 0x110000 ? s : 0;
}
static u32 utf32(xkb_keysym_t s) { u32 c = xkb_keysym_to_utf32(s); return c < 0x20 || c == 127 ? 0 : c; }
static int bad;
static struct xkb_context *ctx;

static void names(const char *header) {
    Buf b = {0};
    read_file(header, &b);
    int n = 0, miss = 0;
    char *save = NULL;
    for (char *l = strtok_r(b.p, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char name[128];
        if (sscanf(l, "#define XKB_KEY_%127s", name) != 1) continue;
        xkb_keysym_t ks = xkb_keysym_from_name(name, 0);
        if (!ks) continue;
        u32 want = strncmp(name, "XF86", 4) ? utf32(ks) : 0, got = mine_utf32(sym_from_name(name, strlen(name)));
        char canon[128];
        xkb_keysym_get_name(ks, canon, sizeof canon);
        n++;
        if (want != got) { miss++; printf("name %s (%s): want U+%04X got U+%04X\n", name, canon, want, got); }
        if (want && cp_upper(want) != xkb_keysym_to_utf32(xkb_keysym_to_upper(ks))) printf("upper %s U+%04X: want %04X got %04X\n", name, want, xkb_keysym_to_utf32(xkb_keysym_to_upper(ks)), cp_upper(want));
    }
    for (u32 c = 0xA0; c < 0x2C00; c++) {
        u32 want = xkb_keysym_to_utf32(xkb_keysym_to_upper(xkb_utf32_to_keysym(c)));
        if (want && cp_upper(c) != want) printf("upper U+%04X: want %04X got %04X\n", c, want, cp_upper(c));
    }
    printf("%d names, %d differ\n", n, miss);
    for (u32 v = 1; v < 0x1010000; v = v == 0x2FFF ? 0xFE00 : v == 0xFFFF ? 0x1000100 : v + 1) {
        char name[64], number[16];
        if (xkb_keysym_get_name(v, name, sizeof name) <= 0) continue;
        snprintf(number, sizeof number, "0x%x", v);
        Sym by_name = sym_from_name(name, strlen(name)), by_number = sym_from_name(number, strlen(number));
        bool same = by_name == by_number || (by_name & by_number & SYM_OTHER) || (name[0] == '0' && !mine_utf32(by_number)) || !strncmp(name, "Hangul", 6);
        if (!same || mine_utf32(by_number) != utf32(v)) { bad++; printf("number %x %s: %x by number, %x by name, U+%04X\n", v, name, by_number, by_name, utf32(v)); }
    }
}

static void file(const char *path, bool few) {
    Buf b = {0};
    if (!read_file(path, &b)) die("%s", path);
    struct xkb_keymap *x = xkb_keymap_new_from_string(ctx, b.p, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    if (!x) die("xkbcommon cannot read %s", path);
    struct xkb_state *st = xkb_state_new(x);
    double t = now_s();
    Keymap *k = keymap_parse(b.p, b.n);
    t = now_s() - t;
    if (!k) { printf("%s: not parsed\n", path); bad++; return; }
    int checks = 0, wrong = 0;
    for (u32 c = xkb_keymap_min_keycode(x); c <= xkb_keymap_max_keycode(x); c++) {
        if (keymap_repeats(k, c) != xkb_keymap_key_repeats(x, c)) { if (wrong++ < 10) printf("  repeat %u differs\n", c); }
        for (u32 g = 0; g < xkb_keymap_num_layouts(x) + 1; g++) {
            for (u32 mods = 0; mods < 256; mods += few ? 1 + (mods >= 4) * 12 : 1) {
                xkb_state_update_mask(st, mods, 0, 0, 0, 0, g);
                u32 used = 0;
                Sym mine[8];
                int n = keymap_syms(k, c, mods, g, mine, 8, &used);
                const xkb_keysym_t *syms;
                int xn = xkb_state_key_get_syms(st, c, &syms);
                xkb_keysym_t one = xkb_state_key_get_one_sym(st, c);
                if (xn == 1) syms = &one;
                if (xn == 1 && one == XKB_KEY_VoidSymbol) one = 0;
                u32 xused = xkb_state_key_get_consumed_mods2(st, c, XKB_CONSUMED_MODE_XKB) & 0xFF;
                checks++;
                bool ok = (n == xn || (xn == 1 && syms[0] == 0 && n == 0)) && (used & 0xFF) == xused;
                for (int i = 0; ok && i < n; i++) {
                    char name[64];
                    xkb_keysym_get_name(syms[i], name, sizeof name);
                    ok = mine_utf32(mine[i]) == (strncmp(name, "XF86", 4) ? utf32(syms[i]) : 0) && (mine[i] == sym_from_name(name, strlen(name)) || !strncmp(name, "0x", 2));
                }
                if (!ok && wrong++ < 10) {
                    char name[64] = "-";
                    if (xn) xkb_keysym_get_name(syms[0], name, sizeof name);
                    printf("  code %u group %u mods %02x: want %d %s used %02x, got %d %x used %02x\n", c, g, mods, xn, name, xused, n, n ? mine[0] : 0, used);
                }
            }
        }
    }
    printf("%-24s %8d checks, %d wrong, parsed in %.1f ms\n", strrchr(path, '/') ? strrchr(path, '/') + 1 : path, checks, wrong, t * 1000);
    bad += wrong;
    keymap_free(k);
    buf_free(&b);
    xkb_state_unref(st);
    xkb_keymap_unref(x);
}

// What libxkbcommon says, in lines that tests/test_keymap.c checks without it
static void dump(const char *path) {
    Buf b = {0};
    if (!read_file(path, &b)) die("%s", path);
    struct xkb_keymap *x = xkb_keymap_new_from_string(ctx, b.p, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
    struct xkb_state *st = xkb_state_new(x);
    static const u32 mods[] = {0, 1, 2, 3, 4, 0x10, 0x80, 0x81, 0x82};
    printf("# code group modifiers: character or name, consumed modifiers\n");
    for (u32 c = 9; c <= 135; c++) for (u32 g = 0; g < xkb_keymap_num_layouts_for_key(x, c); g++) for (int i = 0; i < COUNT(mods); i++) {
        xkb_state_update_mask(st, mods[i], 0, 0, 0, 0, g);
        xkb_keysym_t s = xkb_state_key_get_one_sym(st, c);
        char name[64] = "NoSymbol";
        if (s) xkb_keysym_get_name(s, name, sizeof name);
        u32 used = xkb_state_key_get_consumed_mods2(st, c, XKB_CONSUMED_MODE_XKB) & 0xFF;
        if (utf32(s) > ' ') printf("%u %u %x: U+%04X %x\n", c, g, mods[i], utf32(s), used);
        else printf("%u %u %x: %s %x\n", c, g, mods[i], name, used);
    }
}

// Every single dead key with every letter, and pairs of dead keys, against the system's Compose file
static void compose_with(const char *path, bool file) {
    Buf b = {0};
    setenv("XCOMPOSEFILE", file ? path : "/nonexistent", 1);
    setenv("HOME", "/nonexistent", 1);
    compose_forget();
    if (!read_file(path, &b)) return;
    struct xkb_compose_table *t = xkb_compose_table_new_from_buffer(ctx, b.p, b.n, "en_US.UTF-8", XKB_COMPOSE_FORMAT_TEXT_V1, 0);
    if (!t) die("compose file");
    struct xkb_compose_table_iterator *it = xkb_compose_table_iterator_new(t);
    int dead_n = 0, dead_ok = 0, multi_n = 0, multi_ok = 0, shown = 0, differ = 0, known = 0;
    struct xkb_compose_table_entry *e;
    while ((e = xkb_compose_table_iterator_next(it))) {
        size_t n;
        const xkb_keysym_t *seq = xkb_compose_table_entry_sequence(e, &n);
        const char *want = xkb_compose_table_entry_utf8(e);
        Compose c = {0};
        char out[32] = "";
        int r = COMPOSE_NONE;
        bool dead = true;
        char what[256] = "";
        for (size_t i = 0; i < n; i++) {
            char name[64];
            xkb_keysym_get_name(seq[i], name, sizeof name);
            strcat(strcat(what, name), " ");
            r = compose_feed(&c, sym_from_name(name, strlen(name)), out);
        }
        dead = strncmp(what, "Multi", 5);
        bool ok = r == COMPOSE_TEXT && !strcmp(out, want);
        if (dead) { dead_n++; dead_ok += ok; } else { multi_n++; multi_ok += ok; }
        // Breton c'h keys and an Amharic key on its own are not supported; two keysyms for one character meet in one sequence
        if (file && !ok && (n == 1 || !strncmp(what, "backslash", 9) || !strncmp(want, "≁", 3))) known++;
        else if (file && !ok) printf("  by the file, %s: want %s got %s (%d)\n", what, want, out, r);
        if (r == COMPOSE_TEXT && !ok && n == 2 + !dead) { differ++; if (shown++ < 12) printf("  %s: want %s got %s\n", what, want, out); }
    }
    if (file) bad += dead_n + multi_n - dead_ok - multi_ok - known;
    printf("compose %s: dead keys %d of %d, Compose key %d of %d as in the system table; %d short ones differ\n", file ? "by the file" : "by our own rules", dead_ok, dead_n, multi_ok, multi_n, differ);
}

static void compose(const char *path) {
    compose_with(path, false);
    compose_with(path, true);
}
int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--dump")) {
        ctx = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
        dump(argv[2]);
        return 0;
    }
    ctx = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    for (int i = 1; i < argc; i++) {
        if (str_ends(argv[i], ".h")) names(argv[i]);
        else if (str_ends(argv[i], "Compose")) compose(argv[i]);
        else file(argv[i], !strstr(argv[i], "us_ge"));
    }
    printf("%s\n", bad ? "DIFFERENT" : "all the same");
    return bad != 0;
}
