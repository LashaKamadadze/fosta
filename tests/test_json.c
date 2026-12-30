// uses: base/base.c base/json.c
#include "base/json.h"
#include <locale.h>
#include <math.h>

static int bad;
#define CHECK(c) ((c) ? (void)0 : (void)(bad++, printf("line %d: %s\n", __LINE__, #c)))
#define S(s) (s), sizeof(s) - 1

typedef struct { const char *p; size_t n; } Case;
// The y_ and n_ cases of JSONTestSuite (Nicolas Seriot), as far as they fit in a C string
static const Case good[] = {
    {S("[[]   ]")}, {S("[\"\"]")}, {S("[]")}, {S("[\"a\"]")}, {S("[false]")}, {S("[null, 1, \"1\", {}]")}, {S("[null]")}, {S("[1\n]")},
    {S(" [1]")}, {S("[1,null,null,null,2]")}, {S("[2] ")}, {S("[123e65]")}, {S("[0e+1]")}, {S("[0e1]")}, {S("[ 4]")},
    {S("[-0.000000000000000000000000000000000000000000000000000000000000000000000000000001]\n")}, {S("[20e1]")}, {S("[-0]")}, {S("[-123]")},
    {S("[-1]")}, {S("[1E22]")}, {S("[1E-2]")}, {S("[1E+2]")}, {S("[123e45]")}, {S("[123.456e78]")}, {S("[1e-2]")}, {S("[1e+2]")}, {S("[123]")},
    {S("[123.456789]")}, {S("{\"asd\":\"sdf\", \"dfg\":\"fgh\"}")}, {S("{\"asd\":\"sdf\"}")}, {S("{\"a\":\"b\",\"a\":\"c\"}")}, {S("{\"a\":\"b\",\"a\":\"b\"}")},
    {S("{}")}, {S("{\"\":0}")}, {S("{\"foo\\u0000bar\": 42}")}, {S("{ \"min\": -1.0e+28, \"max\": 1.0e+28 }")},
    {S("{\"x\":[{\"id\": \"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\"}], \"id\": \"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\"}")}, {S("{\"a\":[]}")},
    {S("{\"title\":\"\\u041f\\u043e\\u043b\\u0442\\u043e\\u0440\\u0430\" }")}, {S("{\n\"a\": \"b\"\n}")}, {S("[\"\\u0060\\u012a\\u12AB\"]")},
    {S("[\"\\uD801\\udc37\"]")}, {S("[\"\\ud83d\\ude39\\ud83d\\udc8d\"]")}, {S("[\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"]")}, {S("[\"\\\\u0000\"]")}, {S("[\"\\\"\"]")},
    {S("[\"a/*b*/c/*d//e\"]")}, {S("[\"\\\\a\"]")}, {S("[\"\\\\n\"]")}, {S("[\"\\u0012\"]")}, {S("[\"\\uFFFF\"]")}, {S("[\"asd\"]")}, {S("[ \"asd\"]")},
    {S("[\"\\uDBFF\\uDFFF\"]")}, {S("[\"new\\u00A0line\"]")}, {S("[\"\xF4\x8F\xBF\xBF\"]")}, {S("[\"\xEF\xBF\xBF\"]")}, {S("[\"\\u0000\"]")}, {S("[\"\\u002c\"]")},
    {S("[\"\xCF\x80\"]")}, {S("[\"\xF0\x9B\xBF\xBF\"]")}, {S("[\"asd \"]")}, {S("\" \"")}, {S("[\"\\uD834\\uDd1e\"]")}, {S("[\"\\u0821\"]")}, {S("[\"\\u0123\"]")},
    {S("[\"\xE2\x80\xA8\"]")}, {S("[\"\xE2\x80\xA9\"]")}, {S("[\"\\u0061\\u30af\\u30EA\\u30b9\"]")}, {S("[\"new\\u000Aline\"]")}, {S("[\"\x7F\"]")}, {S("[\"\\uA66D\"]")},
    {S("[\"\\u005C\"]")}, {S("[\"\xE2\x8D\x82\xE3\x88\xB4\xE2\x8D\x82\"]")}, {S("[\"\\u200B\"]")}, {S("[\"\\u2064\"]")}, {S("[\"\\uFDD0\"]")}, {S("[\"\\uFFFE\"]")}, {S("[\"\\u0022\"]")},
    {S("[\"a\x7F" "a\"]")}, {S("false")}, {S("42")}, {S("-0.1")}, {S("null")}, {S("\"asd\"")}, {S("true")}, {S("\"\"")}, {S("[\"a\"]\n")}, {S("[true]")}, {S(" [] ")},
};
static const Case wrong[] = {
    {S("[1 true]")}, {S("[a\xE5]")}, {S("[\"\": 1]")}, {S("[\"\"],")}, {S("[,1]")}, {S("[1,,2]")}, {S("[\"x\",,]")}, {S("[\"x\"]]")}, {S("[\"\",]")}, {S("[\"x\"")}, {S("[x")},
    {S("[3[4]]")}, {S("[\xFF]")}, {S("[1:2]")}, {S("[,]")}, {S("[-]")}, {S("[   , \"\"]")}, {S("[\"a\",\n4\n,1,")}, {S("[1,]")}, {S("[1,,]")}, {S("[\"\x0B" "a\"\\f]")}, {S("[*]")}, {S("[\"\"")},
    {S("[1,")}, {S("[1,\n1\n,1")}, {S("[{}")}, {S("[fals]")}, {S("[nul]")}, {S("[tru]")}, {S("123\0")}, {S("[++1234]")}, {S("[+1]")}, {S("[+Inf]")}, {S("[-01]")}, {S("[-1.0.]")}, {S("[-2.]")},
    {S("[-NaN]")}, {S("[.-1]")}, {S("[.2e-3]")}, {S("[0.1.2]")}, {S("[0.3e+]")}, {S("[0.3e]")}, {S("[0.e1]")}, {S("[0E+]")}, {S("[0E]")}, {S("[0e+]")}, {S("[0e]")}, {S("[1.0e+]")}, {S("[1.0e-]")},
    {S("[1.0e]")}, {S("[1 000.0]")}, {S("[1eE2]")}, {S("[2.e+3]")}, {S("[2.e-3]")}, {S("[2.e3]")}, {S("[9.e+]")}, {S("[Inf]")}, {S("[NaN]")}, {S("[\xEF\xBC\x91]")}, {S("[1+2]")}, {S("[0x1]")},
    {S("[0x42]")}, {S("[Infinity]")}, {S("[0e+-1]")}, {S("[-123.123foo]")}, {S("[123\xE5]")}, {S("[1e1\xE5]")}, {S("[0\xE5]\n")}, {S("[-Infinity]")}, {S("[-foo]")}, {S("[- 1]")}, {S("[-012]")},
    {S("[-.123]")}, {S("[-1x]")}, {S("[1ea]")}, {S("[1e\xE5]")}, {S("[1.]")}, {S("[.123]")}, {S("[1.2a-3]")}, {S("[1.8011670033376514H-308]")}, {S("[012]")}, {S("[\"x\", truth]")},
    {S("{[: \"x\"}\n")}, {S("{\"x\", null}")}, {S("{\"x\"::\"b\"}")}, {S("{\xF0\x9F\x87\xA8\xF0\x9F\x87\xAD}")}, {S("{\"a\":\"a\" 123}")}, {S("{key: 'value'}")}, {S("{\"\xB9\":\"0\",}")}, {S("{\"a\" b}")},
    {S("{:\"b\"}")}, {S("{\"a\" \"b\"}")}, {S("{\"a\":")}, {S("{\"a\"")}, {S("{1:1}")}, {S("{9999E9999:1}")}, {S("{null:null,null:null}")}, {S("{\"id\":0,,,,,}")}, {S("{'a':0}")}, {S("{\"id\":0,}")},
    {S("{\"a\":\"b\"}/**/")}, {S("{\"a\":\"b\"}/**//")}, {S("{\"a\":\"b\"}//")}, {S("{\"a\":\"b\"}/")}, {S("{\"a\":\"b\",,\"c\":\"d\"}")}, {S("{a: \"b\"}")}, {S("{\"a\":\"a")}, {S("{ \"foo\" : \"bar\", \"a\" }")},
    {S("{\"a\":\"b\"}#")}, {S(" ")}, {S("[\"\\uD800\\\"]")}, {S("[\"\\uD800\\u\"]")}, {S("[\"\\uD800\\u1\"]")}, {S("[\"\\uD800\\u1x\"]")}, {S("[\xC3\xA9]")}, {S("[\"\\\0\"]")}, {S("[\"\\x00\"]")},
    {S("[\"\\\\\\\"]")}, {S("[\"\\\t\"]")}, {S("[\"\\\xF0\x9F\x8C\x80\"]")}, {S("[\"\\\"]")}, {S("[\"\\u00A\"]")}, {S("[\"\\uD834\\uDd\"]")}, {S("[\"\\uD800\\uD800\\x\"]")}, {S("[\"\\u\xE5\"]")},
    {S("[\"\\a\"]")}, {S("[\"\\uqqqq\"]")}, {S("[\"\\\xE5\"]")}, {S("[\\u0020\"asd\"]")}, {S("[\\n]")}, {S("\"")}, {S("['single quote']")}, {S("abc")}, {S("[\"\\")}, {S("[\"a\0a\"]")}, {S("[\"new\nline\"]")},
    {S("[\"\t\"]")}, {S("\"\\UA66D\"")}, {S("\"\"x")}, {S("<.>")}, {S("[<null>]")}, {S("[1]x")}, {S("[1]]")}, {S("[\"asd]")}, {S("a\xC3\xA5")}, {S("[True]")}, {S("1]")}, {S("{\"x\": true,")},
    {S("[][]")}, {S("]")}, {S("\xEF\xBB{}")}, {S("\xE5")}, {S("[")}, {S("")}, {S("[\0]")}, {S("2@")}, {S("{}}")}, {S("{\"\":")}, {S("{\"a\":/*comment*/\"b\"}")}, {S("{\"a\": true} \"x\"")}, {S("['")},
    {S("[\"a")}, {S("[\"a\"")}, {S("[,")}, {S("[{")}, {S("{")}, {S("{]")}, {S("{,")}, {S("{[")}, {S("{\"a")}, {S("{'a'")}, {S("[\"\\{[\"\\{[\"\\{[\"\\{")}, {S("\xE9")}, {S("*")}, {S("{\"a\":\"b\"}#{}")},
    {S("[\\u000A\"\"]")}, {S("[1")}, {S("[ false, nul")}, {S("[ true, fals")}, {S("[ false, tru")}, {S("{\"asd\":\"asd\"")}, {S("\xC3\xA5")}, {S("\xE2\x81\xA0[]")}, {S("[\f]")}, {S("\xEF\xBB\xBF")},
};

static void suite(void) {
    Arena a = {0};
    for (int i = 0; i < COUNT(good); i++) {
        Json *j = json_parse(&a, good[i].p, good[i].n);
        if (!j) { bad++; printf("refused: %s\n", good[i].p); continue; }
        Buf b = {0}, c = {0}; // written and read again it says the same
        json_write(j, &b);
        Json *k = json_parse(&a, b.p, b.n);
        json_write(k, &c);
        if (!k || strcmp(b.p, c.p)) { bad++; printf("not stable: %s\n", good[i].p); }
        buf_free(&b); buf_free(&c);
    }
    for (int i = 0; i < COUNT(wrong); i++) {
        // Without a NUL behind it, so that the sanitizer sees any step too far
        char *copy = xmalloc(wrong[i].n);
        memcpy(copy, wrong[i].p, wrong[i].n);
        if (json_parse(&a, copy, wrong[i].n)) { bad++; printf("accepted: %s\n", wrong[i].p); }
        free(copy);
    }
    Buf deep = {0};
    for (int i = 0; i < 100000; i++) buf_ch(&deep, '[');
    CHECK(!json_parse(&a, deep.p, deep.n));
    buf_free(&deep);
    for (int i = 0; i < 50000; i++) buf_str(&deep, "[{\"\":");
    CHECK(!json_parse(&a, deep.p, deep.n));
    buf_free(&deep);
    for (int i = 0; i < 200; i++) buf_ch(&deep, '[');
    for (int i = 0; i < 200; i++) buf_ch(&deep, ']');
    CHECK(json_parse(&a, deep.p, deep.n));
    buf_free(&deep);
    arena_free(&a);
}

static double number(Arena *a, const char *s) {
    Json *j = json_parse(a, s, strlen(s));
    return j && j->type == J_NUM ? j->num : NAN;
}
static void values(void) {
    Arena a = {0};
    CHECK(number(&a, "9007199254740991") == 9007199254740991.0);
    CHECK(number(&a, "-9007199254740991") == -9007199254740991.0);
    CHECK(number(&a, "1234567890123456789012") == 1234567890123456789012.0);
    CHECK(number(&a, "0.1") == 0.1 && number(&a, "123.456e78") == 123.456e78 && number(&a, "2.2250738585072014e-308") == 2.2250738585072014e-308);
    CHECK(number(&a, "1.7976931348623157e308") == 1.7976931348623157e308 && isfinite(number(&a, "1e999")) && number(&a, "1e-999") == 0);
    // Against strtod, over many shapes
    srand(1);
    for (int i = 0; i < 20000; i++) {
        char t[64];
        snprintf(t, sizeof t, "%s%d.%0*de%d", rand() & 1 ? "-" : "", rand() % (rand() & 1 ? 10 : 1000000), 1 + rand() % 15, rand(), rand() % 60 - 30);
        if (number(&a, t) != strtod(t, NULL)) { bad++; printf("number %s\n", t); break; }
    }
    arena_reset(&a);

    const char *src = "{\"a\":{\"b\":[1,{\"c\":\"x\"}]},\"s\":\"\\ud83d\\ude39\\uD800z\\u0000w\",\"t\":true,\"n\":null,\"big\":1e300,\"bad\":\"a\xFF" "b\"}";
    Json *j = json_parse(&a, src, strlen(src));
    CHECK(j && j->len == 6);
    CHECK(json_path(j, "a/b/1/c") && !strcmp(json_path(j, "a/b/1/c")->str, "x"));
    CHECK(!json_path(j, "a/b/2") && !json_path(j, "a/x/y") && !json_path(j, "a/b/x") && json_path(j, "") == j);
    Json *s = json_get(j, "s");
    CHECK(s->len == 12 && !strcmp(s->str, "\xF0\x9F\x98\xB9\xEF\xBF\xBDz\xEF\xBF\xBDw"));
    CHECK(json_bool(j, "t", false) && json_bool(j, "n", true) && !json_str(j, "t") && !json_str(NULL, "x") && json_num(j, "s", 7) == 7);
    CHECK(json_int(j, "big", 0) == INT64_MAX && !strcmp(json_str(j, "bad"), "a?b") && !json_at(NULL, 0));

    JW w = {0};
    jw_obj(&w); jw_kstr(&w, "k\"", "a\n\x01\xFF\xE1\x83\xA4"); jw_key(&w, "l"); jw_arr(&w); jw_int(&w, -5); jw_num(&w, 0.1); jw_num(&w, 1e21); jw_null(&w); jw_raw(&w, "{}");
    jw_obj(&w); jw_end_obj(&w); jw_num(&w, NAN); jw_end_arr(&w); jw_kbool(&w, "z", true); jw_kint(&w, "i", INT64_MAX); jw_kstr(&w, "no", NULL); jw_end_obj(&w);
    CHECK(!strcmp(w.b.p, "{\"k\\\"\":\"a\\n\\u0001\xEF\xBF\xBD\xE1\x83\xA4\",\"l\":[-5,0.1,1e+21,null,{},{},null],\"z\":true,\"i\":9223372036854775807,\"no\":null}"));
    buf_free(&w.b);
    arena_free(&a);
}

// Cut, flip and splice: nothing may crash, and what is accepted must be written stably
static void mangle(void) {
    const char *seed = "{\"list\":[{\"id\":\"eab\",\"n\":[1,-2.5e3,true,null],\"s\":\"\\u10D0\\ud83d\\ude39 \xE1\x83\x90\"}],\"x\":{}}";
    size_t n = strlen(seed);
    Arena a = {0};
    srand(2);
    for (int i = 0; i < 60000; i++) {
        char *t = xmalloc(n);
        memcpy(t, seed, n);
        for (int k = rand() % 4; k >= 0; k--) t[rand() % (int)n] = (char)(rand() & 1 ? "{}[]\",:\\u0e-"[rand() % 12] : rand());
        size_t len = rand() & 1 ? n : (size_t)rand() % n;
        Json *j = json_parse(&a, t, len);
        if (j) { Buf b = {0}; json_write(j, &b); CHECK(json_parse(&a, b.p, b.n)); buf_free(&b); }
        free(t);
        if (i % 1000 == 0) arena_reset(&a);
    }
    arena_free(&a);
}
static void speed(void) {
    Buf b = {0};
    buf_ch(&b, '[');
    for (int i = 0; i < 30000; i++)
        buf_fmt(&b, "%s{\"id\":\"eaaa%d\",\"threadId\":\"b%d\",\"mailboxIds\":{\"a\":true},\"keywords\":{\"$seen\":true},\"size\":%d,\"receivedAt\":\"2026-12-23T21:06:20Z\","
                "\"from\":[{\"name\":\"Nino Beridze\",\"email\":\"nino@example.org\"}],\"subject\":\"Re: the thing number %d\",\"preview\":\"Some words of the letter, up to two hundred and fifty six characters of it\"}",
                i ? "," : "", i, i, i * 7, i);
    buf_ch(&b, ']');
    double best = 1e9;
    for (int k = 0; k < 3; k++) {
        Arena a = {0};
        double t = now_s();
        CHECK(json_parse(&a, b.p, b.n));
        best = MIN(best, now_s() - t);
        arena_free(&a);
    }
    printf("%.0f MB/s\n", (double)b.n / best / 1e6);
    buf_free(&b);
}
int main(void) {
    setlocale(LC_ALL, "");
    suite();
    values();
    mangle();
    speed();
    printf(bad ? "%d wrong\n" : "json: good\n", bad);
    return bad != 0;
}
