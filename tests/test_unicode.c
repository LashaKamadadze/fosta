// uses: base/base.c font/unicode.c
// Clusters, line breaks and direction. With UCD=<dir of the Unicode character
// database> it runs Unicode's own test files whole.
#include "font/font.h"
#include "font/uni.h"

static int bad, done;
#define CHECK(x) do { done++; if (!(x)) { bad++; printf("%d: %s\n", __LINE__, #x); } } while (0)

static void breaks(const char *ucd, const char *name, int (*next)(const char *, int, int), bool back) {
    char path[1024], line[65536];
    snprintf(path, sizeof path, "%s/auxiliary/%s", ucd, name);
    FILE *f = fopen(path, "r");
    if (!f) { printf("no %s\n", path); bad++; return; }
    int fails = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        Buf b = {0};
        int want[8192], k = 0;
        for (char *t = strtok(line, " \t\n"); t; t = strtok(NULL, " \t\n")) {
            if (!strcmp(t, "÷")) { if (b.n) want[k++] = (int)b.n; }
            else if (strcmp(t, "×")) buf_utf8(&b, (u32)strtoul(t, NULL, 16));
        }
        if (!k) { buf_free(&b); continue; }
        n++;
        bool ok = true;
        for (int i = 0, at = 0; i < k; i++) { int e = next(b.p, (int)b.n, at); if (e != want[i]) ok = false; at = want[i]; }
        for (int i = k - 1; back && i >= 0; i--) if (text_prev_cluster(b.p, (int)b.n, want[i]) != (i ? want[i - 1] : 0)) ok = false;
        if (!ok && fails++ < 10) printf("%s: %s\n", name, hash ? hash + 1 : "");
        buf_free(&b);
    }
    fclose(f);
    printf("%s: %d lines, %d wrong\n", name, n, fails);
    done += n; bad += fails;
}
static int bidi_class(const char *s) {
    static const char *names[] = {"L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S", "WS", "ON", "LRE", "LRO", "RLE", "RLO", "PDF",
                                  "LRI", "RLI", "FSI", "PDI"};
    for (int i = 0; i < COUNT(names); i++) if (!strcmp(s, names[i])) return i;
    return -1;
}
static void bidi_test(const char *ucd) {
    char path[1024], line[65536], levels[8192] = "";
    snprintf(path, sizeof path, "%s/BidiTest.txt", ucd);
    FILE *f = fopen(path, "r");
    if (!f) { printf("no %s\n", path); bad++; return; }
    int n = 0, fails = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "@Levels:", 8)) { strcpy(levels, line + 8); continue; }
        char *semi = strchr(line, ';');
        if (line[0] == '#' || line[0] == '@' || !semi) continue;
        *semi = 0;
        u8 cls[512], lv[512];
        int k = 0, want[512], w = 0, modes = (int)strtol(semi + 1, NULL, 16);
        for (char *t = strtok(line, " \t"); t; t = strtok(NULL, " \t")) cls[k++] = (u8)bidi_class(t);
        char copy[8192];
        strcpy(copy, levels);
        for (char *t = strtok(copy, " \t\n"); t; t = strtok(NULL, " \t\n")) want[w++] = *t == 'x' ? -1 : atoi(t);
        for (int m = 0; m < 3; m++) if (modes >> m & 1) {
            int base = m - 1;
            bidi_levels(cls, NULL, k, &base, lv);
            bool ok = w == k;
            for (int i = 0; i < k; i++) if (want[i] >= 0 && want[i] != lv[i]) ok = false;
            n++;
            if (!ok && fails++ < 10) { printf("bidi mode %d:", m); for (int i = 0; i < k; i++) printf(" %d:%d/%d", cls[i], want[i], lv[i]); puts(""); }
        }
    }
    fclose(f);
    printf("BidiTest: %d cases, %d wrong\n", n, fails);
    done += n; bad += fails;
}
static void bidi_chars(const char *ucd) {
    char path[1024], line[65536];
    snprintf(path, sizeof path, "%s/BidiCharacterTest.txt", ucd);
    FILE *f = fopen(path, "r");
    if (!f) { printf("no %s\n", path); bad++; return; }
    int n = 0, fails = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || !strchr(line, ';')) continue;
        char *field[5] = {0}, *p = line;
        for (int i = 0; i < 5 && p; i++) field[i] = strsep(&p, ";");
        u32 cp[256];
        int at[257], k = 0;
        Buf b = {0};
        for (char *t = strtok(field[0], " "); t; t = strtok(NULL, " ")) { cp[k] = (u32)strtoul(t, NULL, 16); at[k++] = (int)b.n; buf_utf8(&b, cp[k - 1]); }
        at[k] = (int)b.n;
        int dir = atoi(field[1]) == 2 ? -1 : atoi(field[1]), want_base = atoi(field[2]);
        u8 *lv = xmalloc(b.n);
        text_levels(b.p, (int)b.n, dir, lv);
        bool ok = dir >= 0 || text_base_dir(b.p, (int)b.n) == want_base;
        int i = 0, order[256], no = 0;
        bool gone[256];
        for (char *t = strtok(field[3], " "); t; t = strtok(NULL, " "), i++) {
            gone[i] = *t == 'x';
            if (!gone[i] && atoi(t) != lv[at[i]]) ok = false;
        }
        TextPiece pc[256];
        int np = text_visual(b.p, lv, 0, (int)b.n, want_base, pc, 256);
        for (int q = 0; q < np; q++) {
            int a = 0, z = 0;
            while (at[a] < pc[q].from) a++;
            while (z < k && at[z] < pc[q].to) z++;
            for (int j = 0; j < z - a; j++) { int c = pc[q].rtl ? z - 1 - j : a + j; if (!gone[c]) order[no++] = c; }
        }
        i = 0;
        for (char *t = strtok(field[4], " \n"); t; t = strtok(NULL, " \n")) if (i >= no || order[i++] != atoi(t)) ok = false;
        n++;
        if (!ok && fails++ < 10) { printf("bidi chars line %d:", n); for (int j = 0; j < k; j++) printf(" %X:%d", cp[j], lv[at[j]]); for (int j = 0; j < no; j++) printf(" %d", order[j]); puts(""); }
        free(lv);
        buf_free(&b);
    }
    fclose(f);
    printf("BidiCharacterTest: %d cases, %d wrong\n", n, fails);
    done += n; bad += fails;
}
static bool splits(int (*next)(const char *, int, int), const char *s, const char *want) { // want: s with | at each place
    Buf b = {0};
    for (int i = 0, n = (int)strlen(s); i < n;) {
        int e = next(s, -1, i);
        if (e <= i) { buf_free(&b); return false; }
        buf_add(&b, s + i, (size_t)(e - i));
        if (e < n) buf_ch(&b, '|');
        i = e;
    }
    bool ok = !strcmp(b.p ? b.p : "", want);
    if (!ok) printf("got %s\n", b.p);
    buf_free(&b);
    return ok;
}
int main(void) {
    CHECK(splits(text_next_cluster, "aé👨‍👩‍👧🇬🇪🇫🇷x", "a|é|👨‍👩‍👧|🇬🇪|🇫🇷|x"));
    CHECK(splits(text_next_cluster, "क्षि1️⃣👍🏽\r\n", "क्षि|1️⃣|👍🏽|\r\n"));
    CHECK(splits(text_next_break, "Dear Nino, (see page 3.5) well-known e.g. 10%", "Dear |Nino, |(see |page |3.5) |well-|known |e.g. |10%"));
    CHECK(splits(text_next_break, "one\ntwo\r\n\nx", "one\n|two\r\n|\n|x"));
    CHECK(splits(text_next_break, "გამარჯობა, მსოფლიო", "გამარჯობა, |მსოფლიო"));
    CHECK(splits(text_next_break, "https://example.com/a", "https://|example.com/|a") || splits(text_next_break, "https://example.com/a", "https://example.com/a"));
    CHECK(splits(text_next_break, "日本語。テキスト", "日|本|語。|テ|キ|ス|ト"));
    CHECK(splits(text_next_break, "ภาษาไทยเป็นภาษา", "ภาษา|ไทย|เป็นภาษา"));
    CHECK(text_prev_cluster("x🇬🇪🇫🇷", -1, 17) == 9);
    CHECK(text_base_dir("123 שלום", -1) == 1 && text_base_dir("123", -1) == 0 && text_base_dir("a שלום", -1) == 0);
    const char *s = "abc (שלום 12) d";
    u8 lv[64];
    TextPiece pc[8];
    CHECK(text_levels(s, -1, 0, lv) && lv[0] == 0 && lv[5] == 1 && lv[14] == 2);
    CHECK(text_visual(s, lv, 0, (int)strlen(s), 0, pc, 8) == 4 && pc[1].from == 14 && !pc[1].rtl && pc[2].from == 5 && pc[2].rtl);
    CHECK(!text_levels("plain – text", -1, -1, lv));
    u32 a, b;
    CHECK(uni_compose('e', 0x301) == 0xE9 && uni_decompose(0xE9, &a, &b) && a == 'e' && b == 0x301 && uni_compose(0x1112, 0x1161) == 0xD558);
    CHECK(uni_mirrored('(') == ')' && uni_mirrored('a') == 'a');
    char wild[600]; // broken UTF-8 must neither hang nor run off
    for (int i = 0; i < 600; i++) wild[i] = (char)(i * 7919 >> 3);
    for (int i = 0; i < 600;) { int e = text_next_cluster(wild, 600, i); CHECK(e > i && text_prev_cluster(wild, 600, e) == i); i = e; if (e <= i - 1) break; }
    for (int i = 0; i < 600;) { int e = text_next_break(wild, 600, i); CHECK(e > i); if (e <= i) break; i = e; }
    const char *ucd = getenv("UCD");
    if (ucd) {
        breaks(ucd, "GraphemeBreakTest.txt", text_next_cluster, true);
        breaks(ucd, "LineBreakTest.txt", text_next_break, false);
        bidi_test(ucd);
        bidi_chars(ucd);
    }
    printf("%d checks, %d wrong\n", done, bad);
    return bad != 0;
}
