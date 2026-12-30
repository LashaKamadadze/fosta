// uses: base/base.c
// What every module stands on, where a mistake would show far away from here.
#include "base/base.h"
#include <pthread.h>
#include <unistd.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #c)))

// ── A file is one of the two that were written, whole ───────────
enum { SIZE = 200000, ROUNDS = 300 };
static char path[64];
static void *writer(void *user) {
    char *text = xmalloc(SIZE);
    memset(text, *(char *)user, SIZE);
    for (int i = 0; i < ROUNDS; i++) CHECK(write_file(path, text, SIZE, 0600));
    free(text);
    return NULL;
}
static void files(void) {
    char dir[] = "/tmp/fosta-base-XXXXXX";
    if (!mkdtemp(dir)) { bad++; return; }
    snprintf(path, sizeof path, "%s/file", dir);
    pthread_t t[2];
    char kinds[2] = {'a', 'b'};
    CHECK(write_file(path, kinds, 0, 0600));
    Buf none = {0};
    CHECK(read_file(path, &none) && !none.n && none.p && !*none.p); // an empty file is an empty text
    buf_free(&none);
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, writer, &kinds[i]);
    for (int i = 0; i < ROUNDS; i++) {
        Buf b = {0};
        CHECK(read_file(path, &b));
        bool whole = !b.n || b.n == SIZE;
        for (size_t k = 1; whole && k < b.n; k++) whole = b.p[k] == b.p[0];
        CHECK(whole);
        buf_free(&b);
    }
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    unlink(path);
    CHECK(!rmdir(dir)); // nothing left over
}

// ── Times and digits ────────────────────────────────────────────
static void times(void) {
    char t[24];
    time_iso(t, 1798106400);
    CHECK(str_eq(t, "2026-12-24T10:00:00Z") && time_parse_iso(t) == 1798106400);
    CHECK(time_parse_iso("2026-12-24T12:30:00.250+02:30") == 1798106400);
    const i64 far[] = {INT64_MAX, INT64_MIN, 4000000000000000, -99999999999999};
    for (int i = 0; i < COUNT(far); i++) { // from somebody's letter: a date, whatever it says
        memset(t, 'x', sizeof t);
        time_iso(t, far[i]);
        CHECK(strnlen(t, sizeof t) == 20 && t[19] == 'Z');
    }
    int sum = 0;
    for (int c = 0; c < 256; c++) sum += hex_value((char)c) >= 0;
    CHECK(sum == 22 && hex_value('0') == 0 && hex_value('9') == 9 && hex_value('a') == 10 && hex_value('F') == 15 && hex_value('g') < 0 && hex_value('@') < 0);
}

// ── One line ────────────────────────────────────────────────────
static void one_line(void) {
    static const char *const T[][2] = {
        {"Eve\nI agree.\n\n-- \nEvil", "Eve I agree. -- Evil"}, {"\r\n a \t b\r\n", " a  b"}, {"a\x01\x02\x1F\x7F" "b", "a b"}, {"a\xC2\x85" "b\xC2\x9B" "c", "a b c"},
        {"a\xE2\x80\xA8" "b\xE2\x80\xA9" "c", "a b c"}, {"a \n b", "a  b"}, {"\n", ""}, {"", ""},
        {"invoice\xE2\x80\xAE" "fdp.exe", "invoicefdp.exe"}, {"\xE2\x81\xA6\xE2\x81\xA7\xE2\x81\xA8" "Ana\xE2\x81\xA9 \xE2\x80\xAA\xE2\x80\xAB\xE2\x80\xAC\xE2\x80\xADx", "Ana x"},
        // What is honest stays to the byte: Hebrew and Arabic with their marks, Persian with its joiner, a family, a flag, Georgian
        {"\xD7\xA2\xD7\x91\xD7\xA8\xD7\x99\xD7\xAA\xE2\x80\x8F (CEO)\xE2\x80\x8E", NULL}, {"\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\x9C", NULL}, {"\xD9\x85\xDB\x8C\xE2\x80\x8C\xD8\xAE", NULL},
        {"\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", NULL}, {"\xE2\x9D\xA4\xEF\xB8\x8F", NULL}, {"\xE1\x83\x9C\xE1\x83\x98\xE1\x83\x9C\xE1\x83\x9D", NULL}, {"a\xC2\xA0" "b", NULL}, {"broken \xE1\x83 and \xFF", NULL}};
    for (int i = 0; i < COUNT(T); i++) {
        char *s = xstrdup(T[i][0]);
        CHECK(str_line(s) == s && str_eq(s, T[i][1] ? T[i][1] : T[i][0]));
        str_line(s);
        CHECK(str_eq(s, T[i][1] ? T[i][1] : T[i][0]));
        free(s);
    }
    CHECK(!str_line(NULL));
}

int main(void) {
    files();
    times();
    one_line();
    if (!bad) puts("base: ok");
    return bad > 0;
}
