// uses: base/base.c font/*.c draw/image*.c draw/inflate.c
// Fonts as the system has them: shaping, carets, directions, the index, and
// broken files. What needs a font that is not installed is skipped. With
// FUZZ=<seconds> the broken files go on for longer; FONTS=<file>:<file> names more.
#include "font/font_i.h"
#include "steady.h"
#include <sys/wait.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

static int bad, done;
#define CHECK(x) do { done++; if (!(x)) { bad++; printf("%s:%d: %s\n", __func__, __LINE__, #x); } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 0.02f)

static TextStyle ui = {.size = 14, .weight = 400, .family = FAM_UI};
static bool shows(const char *s, const char *family) { // family NULL: any font, but no missing glyphs
    const Run *r = text_run(ui, s, -1);
    for (int i = 0; i < r->n; i++) {
        if (!r->g[i].glyph) return false;
        if (family && !str_eq(info_str(r->g[i].face->info->family), family)) return false;
    }
    return r->n > 0;
}
static void latin(void) {
    const char *s = "Hello, world";
    const Run *r = text_run(ui, s, -1);
    CHECK(r->n == 12 && r->bytes == 12 && r->width > 60 && r->width < 100);
    CHECK(r == text_run(ui, s, 12));
    CHECK(text_run(ui, "", 0)->n == 0 && text_width(ui, "", 0) == 0);
    CHECK(text_pos(ui, s, -1, 0) == 0 && NEAR(text_pos(ui, s, -1, 12), r->width));
    for (int i = 0; i <= 12; i++) CHECK(text_hit(ui, s, -1, text_pos(ui, s, -1, i)) == i);
    CHECK(text_hit(ui, s, -1, -50) == 0 && text_hit(ui, s, -1, 1000) == 12);
    CHECK(text_fit(ui, s, -1, 1000) == 12 && text_fit(ui, s, -1, 0) == 0);
    for (float w = 0; w < r->width; w += 7) { int n = text_fit(ui, s, -1, w); CHECK(n < 12 && text_pos(ui, s, -1, n) <= w && text_pos(ui, s, -1, n + 1) > w); }
    CHECK(text_width(ui, "AV", 2) < text_width(ui, "A", 1) + text_width(ui, "V", 1));
    TextStyle t = ui;
    t.track = 2;
    CHECK(NEAR(text_width(t, "HIH", 3), text_width(ui, "HIH", 3) + 6));
    t = ui;
    t.tabular = true;
    CHECK(NEAR(text_width(t, "1111", 4), text_width(t, "0808", 4)));
    CHECK(NEAR(text_width(ui, "e\xCC\x81", 3), text_width(ui, "\xC3\xA9", 2))); // é, either way
    CHECK(text_hit(ui, "xe\xCC\x81x", -1, text_width(ui, "xe", 2)) == 4);
    CHECK(text_width(ui, "ab\n", 3) == text_width(ui, "ab", 2) && NEAR(text_pos(ui, "ab\n", 3, 2), text_width(ui, "ab", 2)));
    CHECK(text_ascent(ui) > 10 && text_ascent(ui) < 20 && text_descent(ui) > 2 && text_descent(ui) < 8);
    CHECK(text_run(ui, "\xFF\xC0\x80 a\xE2\x82", -1)->bytes == 7);
}
static void directions(void) {
    const char *s = "abc \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 12"; // abc, four Hebrew letters, 12
    if (!shows("\xD7\xA9", NULL)) { puts("no Hebrew font: skipped"); return; }
    const Run *r = text_run(ui, s, -1);
    CHECK(r->n == 11 && r->g[0].byte == 0 && r->g[4].byte == 13 && r->g[7].byte == 10 && r->g[10].rtl);
    float a = text_pos(ui, s, -1, 4), z = text_width(ui, s, -1);
    CHECK(NEAR(a, z) || a > text_pos(ui, s, -1, 6)); // the first letter stands furthest right
    float x[4][2];
    CHECK(run_spans(r, s, 4, 6, x, 4) == 1 && x[0][1] - x[0][0] > 4);
    CHECK(run_spans(r, s, 2, 6, x, 4) == 2 && x[0][1] <= x[1][0]);
    CHECK(run_spans(r, s, 0, r->bytes, x, 4) == 1 && NEAR(x[0][1] - x[0][0], r->width));
    const char *h = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D";
    float w = text_width(ui, h, -1);
    CHECK(NEAR(text_pos(ui, h, -1, 0), w) && NEAR(text_pos(ui, h, -1, 8), 0));
    CHECK(text_hit(ui, h, -1, w + 9) == 0 && text_hit(ui, h, -1, -9) == 8);
    for (int i = 0; i <= 8; i += 2) CHECK(text_hit(ui, h, -1, text_pos(ui, h, -1, i)) == i);
    int fit = text_fit(ui, h, -1, w / 2);
    CHECK(fit > 0 && fit < 8 && !(fit & 1));
    // A piece of a paragraph
    const Run *p = text_run_in(ui, s, -1, 4, 12, true);
    CHECK(p->bytes == 8 && p->g[0].byte == 6 && NEAR(p->width, w));
    CHECK(run_pos(p, s + 4, 0) > run_pos(p, s + 4, 8));
    const char *ar = "\xD9\x84\xD8\xA7 \xD8\xA8\xD8\xA8\xD8\xA8"; // lam alef, three beh
    if (!shows(ar, NULL)) { puts("no Arabic font: skipped"); return; }
    r = text_run(ui, ar, -1);
    const Glyph *g = r->g;
    CHECK(r->n < 10 && g[0].glyph != g[1].glyph); // joined
    CHECK(text_pos(ui, ar, -1, 2) < r->width - 1 && text_pos(ui, ar, -1, 2) > text_pos(ui, ar, -1, 4) + 1); // between lam and alef
    float whole = text_run_in(ui, ar, -1, 5, 11, true)->width, cut = text_run_in(ui, ar, -1, 5, 7, true)->width + text_run_in(ui, ar, -1, 7, 11, true)->width;
    CHECK(NEAR(whole, cut)); // letters join across the cut
    CHECK(text_run_in(ui, ar, -1, 7, 9, true)->width < text_run(ui, ar + 7, 2)->width);
}
static void scripts(void) {
    static const struct { const char *text, *family; int glyphs; } t[] = {
        {"გამარჯობა", "Noto Sans Georgian", 9}, {"日本語", "Noto Sans CJK JP", 3}, {"かな漢字", "Noto Sans CJK JP", 4},
        {"한국어", "Noto Sans CJK KR", 3}, {"Привет", "Inter", 6}, {"क्षि", "Noto Sans Devanagari", 2}, {"น้ำ", "Noto Sans Thai", 4},
        {"👨‍👩‍👧‍👦", "Noto Color Emoji", 1}, {"🇬🇪", "Noto Color Emoji", 1}, {"👍🏽", "Noto Color Emoji", 1}, {"1️⃣", "Noto Color Emoji", 1}, {"❤️", "Noto Color Emoji", 1},
    };
    for (int i = 0; i < COUNT(t); i++) {
        if (find_font(t[i].family) < 0) { printf("no %s: skipped\n", t[i].family); continue; }
        const Run *r = text_run(ui, t[i].text, -1);
        int n = 0;
        for (int k = 0; k < r->n; k++) n += r->g[k].advance > 0 || r->g[k].face->cbdt.n == 0;
        if (!shows(t[i].text, i == 1 ? NULL : t[i].family) || n != t[i].glyphs) { bad++; printf("%s: %d glyphs of %s\n", t[i].text, n, r->n ? info_str(r->g[0].face->info->family) : "nothing"); }
        done++;
        CHECK(text_next_cluster(t[i].text, -1, 0) <= (int)strlen(t[i].text) && text_hit(ui, t[i].text, -1, 1e4f) == (int)strlen(t[i].text));
    }
    if (find_font("Noto Sans CJK JP") >= 0) { // brackets and full-width signs come from the font of the characters, thin and narrow otherwise
        CHECK(shows("【本日限り】送料無料！", "Noto Sans CJK JP") && shows("「はい」、そうです。（注）", "Noto Sans CJK JP"));
        CHECK(fabsf(text_width(ui, "日本！", -1) - 3 * ui.size) < 0.5f && !shows("Hi! [a]", "Noto Sans CJK JP"));
    }
    if (emoji_face()) {
        const Run *r = text_run(ui, "😀", -1);
        const GlyphImage *im = glyph_image(r->g[0].face, r->g[0].glyph, 14, 0, 400, false);
        CHECK(im->color && !im->mask && im->w >= 14 && im->w <= 20 && im->h >= 14 && im->h <= 20);
        CHECK(!shows("✓", "Noto Color Emoji") && !shows("12", "Noto Color Emoji"));
    }
}
static void pictures(void) {
    const Run *r = text_run(ui, "Hx.", -1);
    const GlyphImage *h = glyph_image(r->g[0].face, r->g[0].glyph, 14, 0, 400, false), *x = glyph_image(r->g[1].face, r->g[1].glyph, 14, 0, 400, false);
    CHECK(h->mask && h->y == -h->h && h->h >= 9 && h->h <= 11 && x->y == -x->h && x->h >= 7 && x->h <= 8); // both stand on the line
    int row = 0;
    for (int i = 0; i < h->w; i++) row += h->mask[(h->h - 1) * h->w + i] > 100;
    CHECK(row >= 2); // and the last row is ink, not a blur
    CHECK(h == glyph_image(r->g[0].face, r->g[0].glyph, 14, 0, 400, false));
    const GlyphImage *q = glyph_image(r->g[0].face, r->g[0].glyph, 14, 0.5f, 400, false);
    CHECK(q != h && q->mask);
    const u8 *dark = text_coverage(0x17202C), *light = text_coverage(0xEDF1F5);
    CHECK(dark[0] == 0 && dark[255] == 255 && light[0] == 0 && light[255] == 255 && dark[128] > light[128]);
    for (int i = 1; i < 256; i++) if (dark[i] < dark[i - 1] || light[i] < light[i - 1]) bad++;
    CHECK(glyph_image(r->g[0].face, 65535, 14, 0, 400, false) && glyph_image(r->g[0].face, 40, NAN, 0, 400, false));
    for (int i = 0; i < 600; i++) { char s[32]; int n = snprintf(s, sizeof s, "run %d", i); text_run(ui, s, n); text_gc(); }
    CHECK(text_width(ui, "still here", -1) > 40);
}

// ── Broken files ────────────────────────────────────────────────
static u32 seed = 1;
static u32 rnd(u32 n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return n ? seed % n : 0; }
static void wild_text(void) { // any bytes at all: every caret can be reached, and nothing hangs
    static const u32 from[] = {'a', 0x5D0, 0x628, 0x915, 0x94D, 0x300, 0x1F468, 0x200D, 0x1F1E6, 0x202B, 0x2067, 0x2069, 0xE01, 0x4E00, '\n', ' ', '(', 0xFE0F, 0xAC00, 0x1100};
    char b[400];
    for (int round = 0; round < 300; round++) {
        int n = 0, len = 1 + (int)rnd(200);
        while (n < len) if (rnd(8) == 0) b[n++] = (char)(1 + rnd(255)); else n += utf8_put(b + n, from[rnd(COUNT(from))] + rnd(12));
        TextStyle st = {.size = 9 + (float)rnd(20), .weight = (u16)(100 * rnd(10)), .family = (u8)rnd(FAM_COUNT), .italic = rnd(2), .track = (float)rnd(2)};
        const Run *r = text_run(st, b, n);
        float x[6][2], sum = 0;
        int a = (int)rnd((u32)n + 1), z = a + (int)rnd((u32)(n - a) + 1), k = run_spans(r, b, a, z, x, 6);
        bool ok = r->bytes == n && k <= 6;
        for (int i = 0; i < k; i++) ok &= x[i][1] > x[i][0] && x[i][0] >= -0.1f && x[i][1] <= r->width + 0.1f, sum += x[i][1] - x[i][0];
        float at = text_pos(st, b, n, a);
        int hit = text_hit(st, b, n, at), fit = text_fit(st, b, n, r->width / 2);
        ok &= at >= -0.1f && at <= r->width + 0.1f && hit >= 0 && hit <= n && fit >= 0 && fit <= n && sum <= r->width + 0.1f;
        text_run_in(st, b, n, a, z, rnd(2));
        done++;
        if (!ok) { bad++; printf("wild text %d: %d bytes, pos %g of %g, hit %d, fit %d\n", round, n, at, r->width, hit, fit); }
        if (round % 50 == 0) text_gc();
    }
    char *big = xmalloc(200000);
    for (int i = 0; i < 200000; i++) big[i] = i % 7 ? 'a' : i % 3 ? ' ' : '(';
    CHECK(text_run(ui, big, 200000)->bytes == 200000 && text_fit(ui, big, 200000, 500) < 200);
    free(big);
}
static void use_face(Face *f) {
    static const struct { u8 script; bool rtl; const char *text; } t[] = {
        {SC_LATIN, false, "Office AVA. fí 1234 x̣̂"}, {SC_ARABIC, true, "السَّلام لا بِسْمِ"}, {SC_HEBREW, true, "בְּרֵאשִׁית"}, {SC_DEVANAGARI, false, "र्कि क्ष स्त्री हिन्दी"},
        {SC_THAI, false, "น้ำ ที่นี่"}, {SC_COMMON, false, "👨‍👩‍👧🇬🇪1️⃣👍🏽"}, {SC_HAN, false, "日本語"}, {SC_GEORGIAN, false, "გამარჯობა"}, {SC_TELUGU, false, "స్త్రీ ప్రశ్న"},
    };
    static Shape s;
    static const u16 weights[] = {400, 700, 100};
    int weight = weights[rnd(3)];
    for (int i = 0; i < 3; i++) {
        int k = (int)rnd(COUNT(t)), n = 0, at[64];
        u32 cp[64];
        for (const char *p = t[k].text, *e = p + strlen(p); p < e && n < 64; n++) at[n] = (int)(p - t[k].text), cp[n] = utf8_next(&p, e);
        shape_run(f, (TextStyle){.size = 14, .weight = (u16)weight, .tabular = i == 1}, t[k].script, t[k].rtl, cp, at, n, 0, 0, &s);
        for (int j = 0; j < s.it.n && j < 6; j++) {
            Outline o = {0};
            float adv;
            face_outline(f, s.it.v[j].glyph, weight, &o, &adv);
            outline_fit(f, weight, &o, 14.0f / (float)f->units);
            outline_free(&o);
            if (rnd(4) == 0) glyph_image(f, s.it.v[j].glyph, 14 + (float)rnd(30), 0, (u16)weight, false);
        }
    }
    face_variant(f, 0x2764, 0xFE0F);
}
static void broken(const char *path, int rounds, double until) {
    Map m = map_file(path);
    if (!m.p || m.n > 40u << 20) { unmap(m); return; }
    u8 *copy = malloc(m.n); // of its exact size, so that the sanitizer sees every step outside
    memcpy(copy, m.p, m.n);
    int tables = copy[4] << 8 | copy[5];
    double worst = 0;
    int opened = 0;
    for (int r = 0; r < rounds && now_s() < until; r++) {
        struct { u32 at; u8 was; } undo[24];
        int nu = 0, hits = 1 + (int)rnd(COUNT(undo) - 4);
        Tab one = {copy, (u32)m.n};
        u32 dir = 12 + 16 * rnd((u32)tables), lo = t32(one, dir + 8), len = t32(one, dir + 12);
        for (int i = 0; i < hits; i++) {
            u32 at = rnd(20) == 0 ? rnd(12 + 16 * (u32)tables) : lo + rnd(rnd(3) ? MIN(len, 600) : len);
            if (at >= m.n) continue;
            undo[nu].at = at; undo[nu++].was = copy[at];
            static const u8 odd[] = {0, 0xFF, 0x7F, 0x80, 1};
            copy[at] = rnd(2) ? odd[rnd(5)] : (u8)rnd(256);
        }
        size_t n = rnd(12) == 0 ? rnd((u32)m.n) : m.n;
        u8 *cut = n < m.n ? memcpy(malloc(n + 1), copy, n) : copy;
        double t = work_s();
        Face *f = face_from((Map){cut, n}, 0);
        if (f) { opened++; use_face(f); f->map = (Map){0}; face_free(f); }
        worst = MAX(worst, work_s() - t);
        if (cut != copy) free(cut);
        while (nu--) copy[undo[nu].at] = undo[nu].was;
        glyphs_drop(); // the next face may get the same address
    }
    printf("%s: %d opened, slowest %.0f ms\n", strrchr(path, '/') + 1, opened, worst * 1e3);
    CHECK(worst < 5);
    free(copy);
    unmap(m);
}
static void broken_files(void) {
    const char *more = getenv("FONTS"), *longer = getenv("FUZZ");
    static const char *const names[] = {"Noto Sans Arabic", "Noto Sans Devanagari", "TeX Gyre Pagella", "Noto Sans Thai", "Noto Sans Hebrew", "DejaVu Sans", "Noto Sans Telugu"};
    double each = longer ? atof(longer) : 0.25;
    if (longer) seed = (u32)getpid() | 1;
    for (int i = 0; i < COUNT(names); i++) {
        int k = find_font(names[i]);
        if (k >= 0) broken(find_path(k), longer ? 1 << 30 : 400, now_s() + each);
    }
    char *list = xstrdup(more), *p = list;
    for (char *f; more && (f = strsep(&p, ":"));) broken(f, 1 << 30, now_s() + each);
    free(list);
}
static void index_file(const char *dir) {
    char path[600];
    struct stat a, b;
    snprintf(path, sizeof path, "%s/fosta/fonts", dir);
    CHECK(!stat(path, &a) && a.st_size > 100 && !(a.st_mode & 077));
    int n = find_reload();
    CHECK(!stat(path, &b) && a.st_ino == b.st_ino); // used, not written again
    CHECK(n > 0 && !truncate(path, a.st_size - 3) && find_reload() == n);
    CHECK(!stat(path, &b) && b.st_size == a.st_size && a.st_ino != b.st_ino); // broken: made anew
    int junk = 0;
    FILE *f = fopen(path, "r+");
    if (f) { fseek(f, 300, SEEK_SET); fwrite(&junk, 1, 1, f); fputc(77, f); fclose(f); }
    CHECK(find_reload() == n);
}
static void put(const char *dir, const char *name, const char *text) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    CHECK(write_file(path, text, strlen(text), 0600));
}
static void settings_of_fontconfig(const char *dir) { // with fc-list as the judge of what is right here
    char d[500], b[900], path[1100];
    find_reload();
    int mono = find_font("DejaVu Sans Mono"), sans = find_font("DejaVu Sans");
    if (mono < 0 || sans < 0) { puts("no DejaVu: the settings of fontconfig are skipped"); return; }
    snprintf(d, sizeof d, "%s/fc", dir);
    snprintf(path, sizeof path, "%s/conf.d", d);
    CHECK(make_dirs(path));
    for (int i = 0; i < 2; i++) { // one font each
        snprintf(b, sizeof b, "%s/%d", d, i);
        CHECK(make_dirs(b));
        snprintf(b, sizeof b, "%s/%d/font.ttf", d, i);
        CHECK(!symlink(find_path(i ? mono : sans), b));
    }
    snprintf(b, sizeof b, "<fontconfig><!-- <dir>/usr</dir> -->\n<dir>%s/0</dir><include ignore_missing=\"yes\">conf.d</include></fontconfig>", d);
    put(d, "my.conf", b);
    snprintf(b, sizeof b, "<fontconfig><dir>\n %s/1 </dir><include>my.conf</include></fontconfig>", d);
    put(d, "conf.d/10-one.conf", b);
    put(d, "conf.d/other.conf", "<fontconfig><dir>/usr</dir><dir>/etc</dir></fontconfig>");
    setenv("FONTCONFIG_PATH", d, 1);
    setenv("FONTCONFIG_FILE", "my.conf", 1);
    CHECK(find_reload() == 2 && find_font("DejaVu Sans") >= 0 && find_font("DejaVu Sans Mono") >= 0); // the index of before is not used
    snprintf(b, sizeof b, "%s/my.conf", d);
    setenv("FONTCONFIG_FILE", b, 1);
    CHECK(find_reload() == 2);
    snprintf(path, sizeof path, "%s/conf.d/10-one.conf", d);
    CHECK(!unlink(path) && find_reload() == 1 && find_font("DejaVu Sans Mono") < 0); // noticed
    setenv("FONTCONFIG_FILE", "/nowhere/at/all", 1);
    int without = find_reload();
    unsetenv("FONTCONFIG_FILE");
    unsetenv("FONTCONFIG_PATH");
    CHECK(find_reload() == without); // a file that is not there: as if it had not been set
}
int main(void) {
    char dir[] = "/tmp/fosta-font-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    setenv("HOME", dir, 1);
    setenv("XDG_CACHE_HOME", dir, 1);
    unsetenv("XDG_DATA_HOME");
    setenv("LANG", "en_US.UTF-8", 1);
    unsetenv("LC_ALL");
    // A computer without a single font: nothing is seen, but nothing falls over. In a process of its own, for fonts are looked for once
    pid_t none = fork();
    if (!none) {
        for (const char *const *v = (const char *const[]){"HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "FONTCONFIG_FILE", NULL}; *v; v++) setenv(*v, "/nowhere/at/all", 1);
        TextStyle st = {.size = 15, .weight = 400};
        _exit(text_width(st, "abc \xE1\x83\x90\xE1\x83\x91 \xD7\x90 \xE6\x97\xA5", -1) >= 0 && text_ascent(st) > 0 ? 0 : 1);
    }
    int how = 1;
    done++;
    if (none < 0 || waitpid(none, &how, 0) != none || how) bad++, printf("a computer without fonts: %d\n", how);
    double t = now_s();
    font_init();
    printf("%s, found in %.1f ms\n", font_describe(FAM_UI), (now_s() - t) * 1e3);
    latin();
    directions();
    scripts();
    pictures();
    wild_text();
    broken_files();
    index_file(dir);
    settings_of_fontconfig(dir);
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) bad++;
    printf("%d checks, %d wrong\n", done, bad);
    return bad != 0;
}
