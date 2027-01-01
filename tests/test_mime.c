// uses: base/base.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c mail/plain.c
#include <sys/stat.h>
#include <unistd.h>
#include "pim/mime_code.h"
bool draft_bytes(const OutFile *f, Buf *out); bool draft_bytes(const OutFile *f, Buf *out) { return read_file(f->path, out); } // the door, which has a test of its own (test_compose.c)

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
static void same(const char *got, const char *want, const char *what, int line) {
    checks++;
    if (!got && !want) return;
    if (got && want && !strcmp(got, want)) return;
    bad++;
    printf("line %d, %s:\n  got  %s\n  want %s\n", line, what, got ? got : "(null)", want ? want : "(null)");
}
#define SAME(got, want) same(got, want, #got, __LINE__)

static Email parent = {.message_id = "p@x.ge", .references = "a@x.ge b@x.ge"};
Email *email_get(int id) { return id == 7 ? &parent : NULL; }

static void free_addrs(Addrs *a) { for (int i = 0; i < a->n; i++) { free(a->v[i].name); free(a->v[i].email); } vec_free(a); }
static void free_email(Email *e) {
    free_addrs(&e->from); free_addrs(&e->to); free_addrs(&e->cc); free_addrs(&e->bcc); free_addrs(&e->reply_to);
    free(e->subject); free(e->preview); free(e->message_id); free(e->in_reply_to); free(e->references); free(e->html); free(e->text);
    free(e->headers); free(e->list_unsub); free(e->list_unsub_post); free(e->list_id);
    for (int i = 0; i < e->files.n; i++) { Attachment *a = &e->files.v[i]; free(a->part); free(a->blob); free(a->name); free(a->type); free(a->cid); }
    vec_free(&e->files);
}
static Mime *open_letter(const char *s, Email *e) {
    Mime *m = mime_parse(s, strlen(s));
    *e = (Email){0};
    mime_to_email(m, e);
    return m;
}

// ── Header fields ───────────────────────────────────────────────
static void words(const char *in, const char *want, int line) {
    Buf b = {0};
    mime_words(in, strlen(in), &b);
    same(b.p, want, in, line);
    buf_free(&b);
}
#define WORDS(in, want) words(in, want, __LINE__)
static void test_words(void) {
    // The examples of RFC 2047, section 8
    WORDS("=?ISO-8859-1?Q?a?=", "a");
    WORDS("=?ISO-8859-1?Q?a?= b", "a b");
    WORDS("=?ISO-8859-1?Q?a?= =?ISO-8859-1?Q?b?=", "ab");
    WORDS("=?ISO-8859-1?Q?a?=  \r\n    =?ISO-8859-1?Q?b?=", "ab");
    WORDS("=?ISO-8859-1?Q?a_b?=", "a b");
    WORDS("=?ISO-8859-1?Q?a?= =?ISO-8859-2?Q?_b?=", "a b");
    WORDS("=?ISO-8859-1?B?SWYgeW91IGNhbiByZWFkIHRoaXMgeW8=?=\r\n =?ISO-8859-2?B?dSB1bmRlcnN0YW5kIHRoZSBleGFtcGxlLg==?=", "If you can read this you understand the example.");
    WORDS("=?US-ASCII*EN?Q?Keith_Moore?=", "Keith Moore");
    // And the abuses
    WORDS("=?utf-8?B?4YOh4YOQ?==?utf-8?B?4YOl4YOb4YOU?=", "საქმე");
    WORDS("=?utf-8?B?4YOh4Q==?= =?utf-8?B?g5DhgKU=?=", "საဥ");      // a character cut in two
    WORDS("=?utf-8?q?=e1=83?= =?UTF-8?q?=a1x?=", "სx");
    WORDS("=?utf-8?Q?hello world?=", "hello world");                     // spaces inside
    WORDS("=?utf-8?Q?What?=20=3D=20this?\?=", "What? = this?");           // question marks inside
    WORDS("=?utf-8?Q?=D0=9F?=", "П");
    WORDS("Re: =?windows-1251?Q?=CF=F0=E8=E2=E5=F2?=, =?koi8-r?B?8NLJ18XU?=!", "Re: Привет, Привет!");
    WORDS("=?utf-8?B?4YOh4YOQ", "სა");                                   // cut off
    WORDS("=?utf-8?Q?100%_sure=2?=", "100% sure=2");
    WORDS("a =?broken b", "a =?broken b");
    WORDS("=?x-no-such?Q?abc?= d", "abc d");
    WORDS("\xCF\xF0\xE8 plain", "Ïðè plain");                            // raw bytes of an unknown set
    WORDS("raw ქართული text", "raw ქართული text");
    WORDS("=?utf-8?Q?a=0D=0ABcc:_x?=", "a Bcc: x");                      // never a new line
    WORDS("=?iso-2022-jp?B?GyRCRnxLXBsoQg==?= =?iso-2022-jp?B?GyRCOGwbKEI=?=", "日本語");
    WORDS("=?shift_jis?B?k/qWe4zq?=", "日本語");
    WORDS("=?gb2312?B?1tDOxA==?=", "中文");
    WORDS("=?big5?B?pKSk5Q==?=", "中文");
    WORDS("=?euc-kr?B?x9GxuQ==?=", "한국");
    WORDS("", "");
}
static void param(const char *v, const char *name, const char *want, int line) {
    char *got = mime_param(v, name);
    same(got, want, v, line);
    free(got);
}
#define PARAM(v, name, want) param(v, name, want, __LINE__)
static void test_params(void) {
    PARAM("text/plain; charset=utf-8", "charset", "utf-8");
    PARAM("text/plain; charset=utf-8", "name", NULL);
    PARAM("text/plain;CHARSET=\"utf-8\" ;x=y", "charset", "utf-8");
    // RFC 2231, section 3 and 4
    PARAM("message/external-body; access-type=URL; URL*0=\"ftp://\"; URL*1=\"cs.utk.edu/pub/moore/bulk-mailer/bulk-mailer.tar\"", "url",
          "ftp://cs.utk.edu/pub/moore/bulk-mailer/bulk-mailer.tar");
    PARAM("application/x-stuff; title*=us-ascii'en-us'This%20is%20%2A%2A%2Afun%2A%2A%2A", "title", "This is ***fun***");
    PARAM("application/x-stuff; title*0*=us-ascii'en'This%20is%20even%20more%20; title*1*=%2A%2A%2Afun%2A%2A%2A%20; title*2=\"isn't it!\"", "title",
          "This is even more ***fun*** isn't it!");
    PARAM("attachment; filename*1=b.pdf; filename*0=a", "filename", "ab.pdf");
    PARAM("attachment; filename=\"x.pdf\"; filename*=UTF-8''%E1%83%90.pdf", "filename", "ა.pdf");
    PARAM("attachment; filename*0*=utf-8''%E1%83; filename*1*=%90.pdf", "filename", "ა.pdf");
    PARAM("attachment; filename=\"=?utf-8?B?4YOQLnBkZg==?=\"", "filename", "ა.pdf");
    PARAM("attachment; filename=my own file.pdf", "filename", "my own file.pdf");
    PARAM("attachment; filename=\"a;b.pdf\"; size=3", "filename", "a;b.pdf");
    PARAM("attachment; filename=\"say \\\"hi\\\".txt\"", "filename", "say \"hi\".txt");
    PARAM("attachment; filename=\"open.pdf", "filename", "open.pdf");
    PARAM("text/plain; charset=\"utf-8\" name=x.txt", "name", "x.txt");
    PARAM("text/plain; charset=utf-8 name=x.txt", "charset", "utf-8");
    PARAM("text/plain; name=\"\xCF\xF0.txt\"", "name", "Ïð.txt");
    PARAM("\"a;name=no\"; name=yes", "name", "yes");
}
static void addrs(const char *in, const char *want, int line) {
    Addrs a = {0};
    Buf b = {0};
    mime_addrs(in, &a);
    buf_add(&b, "", 0);
    for (int i = 0; i < a.n; i++) buf_fmt(&b, "%s[%s|%s]", i ? " " : "", a.v[i].name, a.v[i].email);
    same(b.p, want, in, line);
    buf_free(&b);
    free_addrs(&a);
}
#define ADDRS(in, want) addrs(in, want, __LINE__)
static void test_addrs(void) {
    ADDRS("nino@x.ge", "[|nino@x.ge]");
    ADDRS("Nino Beridze <nino@x.ge>, b@y.ge", "[Nino Beridze|nino@x.ge] [|b@y.ge]");
    ADDRS("\"Beridze, Nino\" <nino@x.ge>", "[Beridze, Nino|nino@x.ge]");
    ADDRS("Beridze, Nino <nino@x.ge>", "[Beridze, Nino|nino@x.ge]");
    ADDRS("\"Joe \\\"Q\\\" Public\" <john.q.public@example.com>", "[Joe \"Q\" Public|john.q.public@example.com]");
    // RFC 5322, appendix A
    ADDRS("A Group:Ed Jones <c@a.test>,joe@where.test,John <jdoe@one.test>;", "[Ed Jones|c@a.test] [|joe@where.test] [John|jdoe@one.test]");
    ADDRS("Undisclosed recipients:;", "");
    ADDRS("Pete(A nice \\) chap) <pete(his account)@silly.test(his host)>", "[Pete|pete@silly.test]");
    ADDRS("jdoe@one.test (John Doe)", "[John Doe|jdoe@one.test]");
    ADDRS("=?utf-8?B?4YOc4YOY4YOc4YOd?= <n@x.ge>", "[ნინო|n@x.ge]");
    ADDRS("=?utf-8?Q?Doe,_John?= <j@x.ge>, k@x.ge", "[Doe, John|j@x.ge] [|k@x.ge]");
    ADDRS("\"=?utf-8?Q?=E1=83=90?=\" <a@x.ge>", "[ა|a@x.ge]");
    ADDRS("=?utf-8?B?TmlubyA8bkB4LmdlPg==?=", "[Nino|n@x.ge]");
    ADDRS("a@x.ge; b@x.ge;c@x.ge", "[|a@x.ge] [|b@x.ge] [|c@x.ge]");
    ADDRS("'a@x.ge' <a@x.ge>", "[a@x.ge|a@x.ge]");
    ADDRS("<<a@x.ge>>", "[|a@x.ge]");
    ADDRS("A <a@x.ge> B <b@x.ge>", "[A|a@x.ge] [B|b@x.ge]");
    ADDRS("Nino nino@x.ge", "[Nino|nino@x.ge]");
    ADDRS("\"john doe\"@x.ge", "[|\"john doe\"@x.ge]");
    ADDRS("<@r1.x,@r2.x:a@x.ge>", "[|a@x.ge]");
    ADDRS("Nino <a@x.ge", "[Nino|a@x.ge]");
    ADDRS("mailto:a@x.ge", "[|a@x.ge]");
    ADDRS("\" <a@x.ge>", "[|a@x.ge]");
    ADDRS(",,,", "");
    ADDRS("root", "[root|]");
}
static void test_dates(void) {
    const i64 t = 1057049557; // 1 July 2003, 08:52:37 UTC
    static const char *const same_moment[] = {
        "Tue, 1 Jul 2003 10:52:37 +0200", "1 Jul 2003 10:52:37 +0200", "Tue, 01 Jul 2003 10:52:37 +0200 (CEST)", "Tue,1 Jul 2003 10:52:37 +02:00",
        "Tue, 1 Jul 03 10:52:37 +0200", "Tue, 1 Jul 103 10:52:37 +0200", "Tue Jul  1 08:52:37 2003", "Tue Jul  1 10:52:37 CEST 2003", "Tue Jul  1 10:52:37 2003 +0200",
        "Tue, 1-Jul-2003 08:52:37 GMT", "Tuesday, July 1, 2003 10:52:37 AM +0200", "2003-07-01T10:52:37+02:00", "2003-07-01 08:52:37Z", "2003-07-01T08:52:37.123Z",
        "20030701T085237Z", "Tue, 1 Jul 2003 04:52:37 EDT", "Tue, 1 Jul 2003 10:52:37 GMT+0200", "Tue, 1 Jul 2003 10.52.37 +0200", "Die, 1 Jul 2003 10:52:37 MESZ",
        "7/1/2003 8:52:37 AM", "1.7.2003 08:52:37", "Tue, 1 Jul 2003 10:52:37 +0200\r\n (comment (nested) 5 Aug 2001)", "вт, 1 июл 2003 11:52:37 +0300", "Tue, 1 Jul 2003 08:52:37 -0000"};
    for (int i = 0; i < COUNT(same_moment); i++) {
        checks++;
        if (mime_date(same_moment[i]) != t) bad++, printf("date: %s: %lld off\n", same_moment[i], (long long)(mime_date(same_moment[i]) - t));
    }
    CHECK(mime_date("Tue, 1 Jul 2003 10:52 +0200") == t - 37);
    CHECK(mime_date("Tue, 1 Jul 2003 12:00:00 AM") == 1057017600);
    CHECK(mime_date("") == 0 && mime_date(NULL) == 0 && mime_date("yesterday") == 0 && mime_date("99 Foo 2003") == 0);
    CHECK(mime_date("Fri, 31 Dec 1999 23:59:60 GMT") == 946684799);
}
static void charset(const char *cs, const char *in, size_t n, const char *want, int line) {
    Buf b = {0};
    charset_to_utf8(cs, in, n, &b);
    same(b.p, want, cs ? cs : "(none)", line);
    buf_free(&b);
}
#define CHARSET(cs, in, want) charset(cs, in, sizeof(in) - 1, want, __LINE__)
static void test_charsets(void) {
    CHARSET("utf-8", "გამარჯობა", "გამარჯობა");
    CHARSET("utf-8", "a\xFF\xE1\x83\x90", "a\uFFFDა");
    CHARSET("iso-8859-1", "\xE9\x80\x93", "é€“");
    CHARSET("ISO_8859-15", "\xA4", "€");
    CHARSET("windows-1251", "\xCF\xF0\xE8\xE2\xE5\xF2", "Привет");
    CHARSET("x-cp1250", "\x8A\xF8", "Šř");
    CHARSET("koi8-u", "\xD0\xCF \xA4", "по є");
    CHARSET("macintosh", "\x8E\xD5", "é’");
    CHARSET("ibm866", "\x8F\xE0", "Пр");
    CHARSET("geostd8", "\xC0\xC1\xD4", "აბტ");
    CHARSET("utf-16", "\xFF\xFE" "a\0\xD0\x10", "aა");
    CHARSET("utf-16le", "=\0\xD8\0", "=Ø");
    CHARSET("utf-16be", "\xD8\x3D\xDE\x00", "😀");
    CHARSET("utf-16be", "\xD8\x3D\0a", "\uFFFDa");
    CHARSET("utf-32le", "\0\xF6\1\0", "😀");
    CHARSET("utf-7", "Hi Mom -+Jjo--! 1 +- 1", "Hi Mom -☺-! 1 + 1");  // RFC 2152
    CHARSET("utf-7", "+ZeVnLIqe-", "日本語");
    CHARSET("iso-2022-jp", "\x1B$BF|K\\8l\x1B(B abc", "日本語 abc");
    CHARSET("iso-2022-jp", "\x1B$B-!\x1B(B", "①");                    // not in the standard, in every mail program
    CHARSET("euc-jp", "\xC6\xFC\xCB\xDC\xB8\xEC", "日本語");
    CHARSET("hz-gb-2312", "~{VPND~}~~", "中文~");
    CHARSET("gb18030", "\xD6\xD0\x81\x30\x81\x30", "中\u0080");
    CHARSET("shift_jis", "\x93\xFA\x80\x96\x7B", "日\uFFFD本");
    CHARSET(NULL, "caf\xE9", "café");
    CHARSET("us-ascii", "ქ", "ქ");
    // Nothing says what it is, or something else than it is (770)
    CHARSET("us-ascii", "\xCF\xF0\xE8\xE2\xE5\xF2, \xEA\xE0\xEA \xE4\xE5\xEB\xE0?", "Привет, как дела?");
    CHARSET("utf-8", "\xCF\xF0\xE8\xE2\xE5\xF2, \xEA\xE0\xEA \xE4\xE5\xEB\xE0?", "Привет, как дела?");
    CHARSET("us-ascii", "\xF0\xD2\xC9\xD7\xC5\xD4, \xCB\xC1\xCB \xC4\xC5\xCC\xC1?", "Привет, как дела?");
    CHARSET("us-ascii", "Il a \xE9t\xE9 tr\xE8s f\xE2" "ch\xE9, \xE0 No\xEBl, o\xF9 \xE7" "a?", "Il a été très fâché, à Noël, où ça?");
    CHARSET("us-ascii", "Gr\xFC\xDF" "e aus K\xF6ln, sch\xF6ne \xDC" "berraschung f\xFCr \xC4rzte", "Grüße aus Köln, schöne Überraschung für Ärzte");
    static const char greek[] = "\xCA\xE1\xEB\xE7\xEC\xDD\xF1\xE1, \xF4\xE9 \xEA\xDC\xED\xE5\xE9\xF2 \xF3\xDE\xEC\xE5\xF1\xE1;", few[] = "\xCF\xF0";
    CHECK(!charset_guess_cyrillic(greek, sizeof greek - 1) && !charset_guess_cyrillic(few, 2) && !charset_guess_cyrillic("", 0)); // never what is only possible
}
static void test_flowed(void) { // 762, 768
    char *t = mime_unflow("Dear Ana,\n\nthis is one \nlong line.\n From here\n> one \n> two\n>> deep \nmine\n-- \nMe \n");
    SAME(t, "Dear Ana,\n\nthis is one long line.\nFrom here\n> one two\n>> deep \nmine\n-- \nMe "); free(t);
    Draft d = {.plain = true, .text = "Look:\n-- https://example.com/a/very/long/path/that/goes/on/and/on/and/does/not/end/before/the/line/ends\nMy answer is no."};
    Buf b = {0};
    mime_build(&d, NULL, &b);
    CHECK(strstr(b.p, "\r\n-- https://example.com") && !strstr(b.p, "\r\n-- \r\n"));
    buf_free(&b);
    Email e; // the footer of a list is not the whole letter (766)
    Mime *m = open_letter("Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: text/html\n\n<p>The zebrafinch</p>\n--b\nContent-Type: text/plain\n\nThe list\n--b--", &e);
    CHECK(strstr(e.text, "zebrafinch") && strstr(e.text, "The list") && strstr(e.html, "The list")); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: text/plain; charset=koi8-r\n\nПривет\n", &e); // the label lies
    SAME(e.text, "Привет\n"); free_email(&e); mime_free(m);
}

// ── Whole letters ───────────────────────────────────────────────
static void test_nested(void) {
    Email e;
    Mime *m = open_letter(
        "Return-Path: <x@y>\r\nReceived: from a by b; Thu, 24 Dec 2026 10:00:05 +0000\r\nReceived: from c by a; Wed, 23 Dec 2026 10:00:05 +0000\r\n"
        "From: =?utf-8?B?4YOc4YOY4YOc4YOd?= <nino@x.ge>\r\nTo: me@x.ge\r\nSubject: =?utf-8?Q?=E1=83=90?=\r\n =?utf-8?Q?=E1=83=91?=\r\nDate: Thu, 24 Dec 2026 11:00:00 +0100\r\n"
        "Message-ID: <1@x.ge>\r\nIn-Reply-To: <0@x.ge>\r\nReferences: <a@x.ge>\r\n <0@x.ge>\r\nList-Unsubscribe: <https://x.ge/u>\r\nList-Unsubscribe-Post: List-Unsubscribe=One-Click\r\n"
        "Authentication-Results: mx; dkim=pass header.d=x.ge; spf=softfail smtp.mailfrom=x; dmarc=none\r\nMIME-Version: 1.0\r\n"
        "Content-Type: multipart/mixed; boundary=\"a b\"\r\n\r\npreamble\r\n"
        "--a b\r\nContent-Type: multipart/related; boundary=\"a b1\"\r\n\r\n"
        "--a b1\r\nContent-Type: multipart/alternative; boundary=c\r\n\r\n"
        "--c\r\nContent-Type: text/plain; charset=windows-1251; format=flowed\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n=CF=F0=E8=\r\n=E2=E5=F2 \r\nworld\r\n"
        "--c\r\nContent-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\nPHA+SGkgPGltZyBzcmM9ImNpZDpp\r\nQHgiPjwvcD4=\r\n--c--\r\n"
        "--a b1\r\nContent-Type: image/png; name=i.png\r\nContent-ID: <i@x>\r\nContent-Transfer-Encoding: base64\r\n\r\niVBORw0K\r\n--a b1--\r\n"
        "--a b\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename=\"C:\\dir\\r.pdf\"\r\nContent-Transfer-Encoding: base64\r\n\r\nJVBERg==\r\n"
        "--a b\r\nContent-Type: message/rfc822\r\n\r\nSubject: inner/one\r\nContent-Type: text/plain\r\n\r\ninside\r\n--a b--\r\nepilogue\r\n", &e);
    SAME(e.from.v[0].name, "ნინო"); SAME(e.from.v[0].email, "nino@x.ge");
    SAME(e.subject, "აბ"); SAME(e.message_id, "1@x.ge"); SAME(e.in_reply_to, "0@x.ge"); SAME(e.references, "a@x.ge 0@x.ge");
    CHECK(e.sent == 1798106400); CHECK(e.date == 1798106405);
    SAME(e.text, "Привет \nworld"); CHECK(e.flowed);
    SAME(e.html, "<p>Hi <img src=\"cid:i@x\"></p>"); SAME(e.preview, "Привет world");
    SAME(e.list_unsub, "<https://x.ge/u>"); CHECK(e.flags & F_BULK);
    CHECK(e.dkim == 1 && e.spf == 2 && e.dmarc == 0);
    CHECK(e.files.n == 3);
    CHECK(e.files.v[0].inline_); SAME(e.files.v[0].cid, "i@x"); SAME(e.files.v[0].name, "i.png");
    CHECK(!e.files.v[1].inline_); SAME(e.files.v[1].name, "r.pdf"); SAME(e.files.v[1].type, "application/pdf"); CHECK(e.files.v[1].size == 4);
    SAME(e.files.v[2].name, "inner-one.eml"); SAME(e.files.v[2].blob, "part:7");
    CHECK(e.flags & F_ATTACH);
    const Mime *p = mime_part(m, atoi(e.files.v[1].blob + 5));
    CHECK(p && p->body.n == 4 && !memcmp(p->body.p, "%PDF", 4));
    p = mime_part(m, 8);
    CHECK(p && p->body.n && !strcmp(p->body.p, "inside")); CHECK(!mime_part(m, 9)); CHECK(!mime_part(m, -1));
    CHECK(m->child->raw_n > 20 && str_starts(m->child->raw, "Content-Type: multipart/related") && str_starts(m->child->raw + m->child->raw_n - 6, "a b1--\r\n--a b"));
    free_email(&e);
    mime_free(m);
}
static void test_damage(void) {
    Email e;
    Mime *m = open_letter("From x@y Thu Dec 24 10:00:00 2026\nSubject: a\nContent-Type: multipart/mixed\n\n--xyz123\nContent-Type: text/plain\n\nfound\n--xyz123--\n", &e);
    SAME(e.text, "found"); SAME(e.subject, "a"); free_email(&e); mime_free(m);                      // the boundary is not named
    m = open_letter("Subject: a\nContent-Type: multipart/mixed; boundary=no\n\njust text\n", &e);
    SAME(e.text, "just text\n"); free_email(&e); mime_free(m);                                      // and here there is none
    // AMP is the letter a third time, not a file; an invitation beside the text is one
    m = open_letter("Content-Type: multipart/alternative; boundary=b\n\n--b\nContent-Type: text/plain\n\nx\n--b\nContent-Type: text/x-amp-html\n\n<html amp4email>x</html>\n--b\nContent-Type: text/html\n\n<b>x</b>\n--b\nContent-Type: text/calendar\n\nBEGIN:VCALENDAR\n--b--\n", &e);
    CHECK(e.files.n == 1 && str_eq(e.files.v[0].type, "text/calendar") && !strstr(e.html, "amp4email"));
    free_email(&e); mime_free(m);
    m = open_letter("Content-Type: multipart/alternative; boundary=b\n\n--b\nContent-Type: text/html\n\n<b>x</b>", &e);
    SAME(e.html, "<b>x</b>"); CHECK(!e.text); SAME(e.preview, "x"); free_email(&e); mime_free(m);   // never closed
    m = open_letter("Subject: x\nbody without an empty line", &e);
    SAME(e.text, "body without an empty line"); SAME(e.subject, "x"); free_email(&e); mime_free(m);
    m = open_letter("Content-Transfer-Encoding: base64\n\nThis is not base64 at all, it is a sentence.\n", &e);
    SAME(e.text, "This is not base64 at all, it is a sentence.\n"); free_email(&e); mime_free(m);
    m = open_letter("Content-Transfer-Encoding: base64\n\nSGVs!bG8=\n\n______________\nmailing list footer\n", &e);
    SAME(e.text, "Hello"); free_email(&e); mime_free(m);
    m = open_letter("Content-Transfer-Encoding: quoted-printable\n\na=3db =\nc=ZZ d=  \ne=", &e);
    SAME(e.text, "a=b c=ZZ de"); free_email(&e); mime_free(m);
    m = open_letter("Subject: old mac\r\rone\rtwo\r", &e);
    SAME(e.text, "one\ntwo\n"); SAME(e.subject, "old mac"); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: text/plain; charset=iso-8859-1\n\nსწორი\n", &e);
    SAME(e.text, "სწორი\n"); free_email(&e); mime_free(m);                                          // the label lies
    m = open_letter("Content-Type: text/html\n\n<meta charset=windows-1251>\xCF", &e);
    SAME(e.html, "<meta charset=windows-1251>П"); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: text/plain; format=flowed; delsp=yes\n\nab \ncd\n> q \n> r\nz\n-- \nme\n", &e);
    SAME(e.text, "abcd\n> qr\nz\n-- \nme\n"); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: multipart/mixed; boundary=b\n\n--b\n\nx\n--b\nContent-Type: application/ms-tnef; name=winmail.dat\nContent-Transfer-Encoding: base64\n\neJ8+Ig==\n--b--", &e);
    SAME(e.text, "x"); CHECK(e.files.n == 1); SAME(e.files.v[0].name, "winmail.dat"); SAME(e.files.v[0].type, "application/ms-tnef"); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: multipart/signed; protocol=\"application/pgp-signature\"; boundary=b\r\n\r\n--b\r\nContent-Type: text/plain\r\n\r\nsigned\r\n\r\n--b\r\n"
                    "Content-Type: application/pgp-signature\r\n\r\nsig\r\n--b--\r\n", &e);
    CHECK(e.flags & F_SIGNED); CHECK(!e.files.n); SAME(e.text, "signed\n"); SAME(m->protocol, "application/pgp-signature");
    CHECK(m->child->raw_n == strlen("Content-Type: text/plain\r\n\r\nsigned\r\n")); free_email(&e); mime_free(m);
    m = open_letter("Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: image/png\nContent-Transfer-Encoding: base64\n\niVBO\n--b\nContent-Type: text/html\n\n<p>t</p>\n--b--", &e);
    SAME(e.html, "<div><img src=\"cid:part1@inline\"></div><p>t</p>"); CHECK(e.files.n == 1 && e.files.v[0].inline_); SAME(e.files.v[0].cid, "part1@inline"); free_email(&e); mime_free(m);
    m = open_letter("", &e);
    SAME(e.text, ""); SAME(e.subject, ""); free_email(&e); mime_free(m);
    // Depth and numbers are bounded
    Buf b = {0};
    for (int i = 0; i < 2000; i++) buf_fmt(&b, "Content-Type: multipart/mixed; boundary=b%d\n\n--b%d\n", i, i);
    m = mime_parse(b.p, b.n); mime_free(m); b.n = 0;
    buf_str(&b, "Content-Type: multipart/mixed; boundary=b\n\n");
    for (int i = 0; i < 100000; i++) buf_str(&b, "--b\n\nx\n");
    m = mime_parse(b.p, b.n); e = (Email){0}; mime_to_email(m, &e); free_email(&e); mime_free(m); buf_free(&b);
}

// ── Writing ─────────────────────────────────────────────────────
static void test_build(void) {
    Draft d = {.reply_to_email = 7, .priority = 1, .ask_receipt = true, .send_at = 1798106400};
    Identity me = {.name = "ლუკა \"კ\"", .email = "me@ფოსტა.ge"};
    vec_push(&d.to, ((Addr){"Beridze, Nino", "nino@x.ge"}));
    for (int i = 0; i < 8; i++) vec_push(&d.to, ((Addr){"გიორგი მაისურაძე-ჩიქოვანი საქართველოდან", "someone.long@example.ge"}));
    vec_push(&d.cc, ((Addr){"", "evil@x.ge\r\nBcc: victim@x.ge"}));
    d.subject = "ქართული სათაური, რომელიც საკმაოდ გრძელია და ერთ ხაზზე ვერ დაეტევა 😀\r\nX-Evil: 1";
    d.html = "<p>გამარჯობა <img src=\"cid:pic@x\"></p><p>From here</p>";
    d.text = "გამარჯობა\n\nFrom here a long line follows that has to be wrapped somewhere because it is longer than seventy eight characters, says the RFC\n> quoted text that is also rather long and must keep its mark when it is wrapped to another line\n space\n-- \nme";
    OutFile img = {.name = "pic.png", .type = "image/png", .cid = "pic@x"}, pdf = {.name = "ანგარიში წლის ბოლოს, საბოლოო ვერსია (ხელმოწერილი).pdf", .type = "bad\r\ntype"}, eml = {.name = "a.eml", .type = "message/rfc822"};
    for (int i = 0; i < 256; i++) buf_ch(&img.data, (char)i);
    buf_str(&pdf.data, "%PDF-");
    buf_str(&eml.data, "Subject: x\n\nინ\n");
    vec_push(&d.files, img); vec_push(&d.files, pdf); vec_push(&d.files, eml);
    Buf out = {0};
    CHECK(mime_build(&d, &me, &out) == -1);
    for (const char *s = out.p; *s;) { // the limits of RFC 5322: lines and clean ends
        size_t n = strcspn(s, "\n");
        CHECK(n && s[n - 1] == '\r' && s[n] == '\n');
        CHECK(n <= 79);
        s += n + 1;
    }
    CHECK(!strstr(out.p, "\nX-Evil") && !strstr(out.p, "\nBcc"));
    CHECK(strstr(out.p, "\r\nReferences: <a@x.ge> <b@x.ge> <p@x.ge>\r\n") != NULL); CHECK(strstr(out.p, "\r\nIn-Reply-To: <p@x.ge>\r\n") != NULL);
    CHECK(strstr(out.p, "@xn--lodzmeh.ge>") != NULL); // from Python's punycode
    Email e = {0};
    Mime *m = mime_parse(out.p, out.n);
    mime_to_email(m, &e);
    SAME(e.subject, "ქართული სათაური, რომელიც საკმაოდ გრძელია და ერთ ხაზზე ვერ დაეტევა 😀 X-Evil: 1");
    SAME(e.from.v[0].name, "ლუკა \"კ\""); CHECK(e.to.n == 9); SAME(e.to.v[0].name, "Beridze, Nino"); SAME(e.to.v[8].name, "გიორგი მაისურაძე-ჩიქოვანი საქართველოდან");
    CHECK(e.sent == 1798106400); CHECK(e.flags & F_IMPORTANT && e.flags & F_MDN_ASKED); CHECK(e.flowed);
    SAME(e.html, "<p>გამარჯობა <img src=\"cid:pic@x\"></p><p>From here</p>\n");
    CHECK(strstr(e.text, "\n From here a long line follows that has to be wrapped somewhere because \nit is longer") != NULL);
    CHECK(strstr(e.text, "\n> quoted text that is also rather long and must keep its mark when it is \n> wrapped") != NULL);
    CHECK(strstr(e.text, "\n  space\n-- \nme\n") != NULL);
    CHECK(e.files.n == 3); CHECK(e.files.v[0].inline_ && e.files.v[0].size == 256); SAME(e.files.v[1].name, d.files.v[1].name); SAME(e.files.v[1].type, "application/pdf");
    SAME(e.files.v[2].type, "message/rfc822"); CHECK(!memcmp(mime_part(m, atoi(e.files.v[0].part))->body.p, img.data.p, 256));
    free_email(&e); mime_free(m);
    // A type that is none is not written: the name says what it is
    char longer[200] = "text/";
    memset(longer + 5, 'x', 150);
    const char *const none[] = {"pdf", "/pdf", "application/", "", longer, "multipart/mixed", "a b/c"};
    for (int i = 0; i < COUNT(none); i++) {
        Draft one = {.text = "x\n", .subject = "x"};
        OutFile f = {.name = "a.pdf", .type = (char *)none[i], .data = pdf.data};
        vec_push(&one.files, f);
        out.n = 0;
        mime_build(&one, &me, &out);
        CHECK(strstr(out.p, "Content-Type: application/pdf;"));
        vec_free(&one.files);
    }
    out.n = 0;
    Draft plain = {.plain = true, .text = "Hi\n", .subject = "Hello", .html = "<p>Hi</p>"};
    mime_build(&plain, NULL, &out);
    CHECK(strstr(out.p, "Content-Type: text/plain; charset=utf-8; format=flowed\r\nContent-Transfer-Encoding: 7bit\r\n\r\nHi\r\n") != NULL);
    buf_free(&out); buf_free(&img.data); buf_free(&pdf.data); buf_free(&eml.data);
    vec_free(&d.to); vec_free(&d.cc); vec_free(&d.files);
}
// ── Noise ───────────────────────────────────────────────────────
static u32 seed = 1;
static u32 rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void test_noise(void) {
    static const char *const bits[] = {"--b\n", "--b--\n", "\r\n", "\n\n", "Content-Type: ", "multipart/mixed; boundary=b\n", "text/html; charset=utf-16\n", "text/plain; charset=iso-2022-jp\n",
        "Content-Transfer-Encoding: base64\n", "Content-Transfer-Encoding: quoted-printable\n", "message/rfc822\n", "=?utf-8?B?", "=?utf-7?Q?+", "?=", "=E1=83", "\x1B$B", "<", ">", "\"", "(", ")", ",", ";", ":",
        "name*0*=utf-8''%", "name*1*=%E1", "From: ", "To: ", "Date: 1 Jul 2003 10:", "Subject: ", "a@b", " ", "\\", "\xE1\x83\x90", "\xFF", "&#x", "<style", "<!--", "Content-ID: <", "Content-Disposition: attachment; filename=\"../"};
    Buf b = {0};
    for (int i = 0; i < 20000; i++) {
        b.n = 0;
        if (rnd() % 2) buf_str(&b, "Content-Type: multipart/mixed; boundary=b\n\n--b\n");
        for (int k = (int)(rnd() % 30); k > 0; k--) {
            if (rnd() % 8) buf_str(&b, bits[rnd() % COUNT(bits)]);
            else buf_ch(&b, (char)rnd());
        }
        char *exact = xmalloc(b.n + 1); // the sanitizer sees any step too far
        if (b.n) memcpy(exact, b.p, b.n);
        exact = xrealloc(exact, b.n);
        Mime *m = mime_parse(exact, b.n);
        free(exact);
        Email e = {0};
        mime_to_email(m, &e);
        free_email(&e);
        mime_free(m);
    }
    buf_free(&b);
}
// Whatever stands in a field, it is one header, and one line of it: nobody writes another one through a name (389)
static void test_lines(void) {
    static const char X[] = "Eve\nX-Evil: 1\r\nX-Evil: 2\r\n\r\nX-Evil: 3\xE2\x80\xA8" "X-Evil: 4\xC2\x85X-Evil: 5";
    char at[200];
    snprintf(at, sizeof at, "eve@x.example%s", X + 3);
    char *x = (char *)X;
    Draft d = {.subject = x, .html = "<p>a</p>", .text = "a"};
    vec_push(&d.to, ((Addr){x, at})); vec_push(&d.cc, ((Addr){x, at})); vec_push(&d.bcc, ((Addr){NULL, at})); vec_push(&d.reply_to, ((Addr){x, at}));
    OutFile f = {.name = x, .type = x, .cid = x};
    buf_str(&f.data, "data");
    vec_push(&d.files, f);
    f.cid = NULL; vec_push(&d.files, f);
    Identity me = {.name = x, .email = at};
    Buf b = {0};
    mime_build(&d, &me, &b);
    CHECK(!strstr(b.p, "\nX-Evil") && !strstr(b.p, "\r\r") && !str_ifind(b.p, "\nX-Evil"));
    for (const char *s = b.p; (s = strpbrk(s, "\r\n")); s += 2) if (s[0] != '\r' || s[1] != '\n') { CHECK(!"a bare line end"); break; }
    // And read again it is one name, one line
    Mime *m = mime_parse(b.p, b.n);
    Email e = {0};
    mime_to_email(m, &e);
    CHECK(e.from.n == 1 && e.to.n == 1 && !strpbrk(e.subject, "\r\n") && !strpbrk(e.from.v[0].name, "\r\n") && e.files.n == 2 && !strpbrk(e.files.v[0].name, "\r\n"));
    free_email(&e); mime_free(m); buf_free(&b);
    vec_free(&d.to); vec_free(&d.cc); vec_free(&d.bcc); vec_free(&d.reply_to);
    buf_free(&d.files.v[0].data); vec_free(&d.files);
    // As it comes in: encoded line ends, and marks that turn the direction
    static const char IN[] = "From: =?utf-8?q?Eve=0AI_agree=0D=0A=0A--_=0AEvil?= <a@x.example>\r\nTo: =?utf-8?b?4oCuZWNpbEE=?= <b@x.example>\r\nSubject: =?utf-8?q?One=0ATwo=E2=80=A8=E2=81=A6Three?=\r\n"
        "Content-Type: application/pdf; name=\"=?utf-8?q?a=0Ab=E2=80=AEfdp=2Eexe?=\"\r\nContent-Disposition: attachment; filename*=utf-8''a%0Ab%E2%80%AEfdp.exe\r\n\r\nx";
    m = mime_parse(IN, sizeof IN - 1);
    e = (Email){0};
    mime_to_email(m, &e);
    CHECK(str_eq(e.from.v[0].name, "Eve I agree -- Evil") && str_eq(e.to.v[0].name, "ecilA") && str_eq(e.subject, "One Two Three") && str_eq(e.files.v[0].name, "a bfdp.exe"));
    free_email(&e); mime_free(m);
}
// A file that is read only now: it is there and whole, or the one who sends hears which one is not. Never an empty one in its place, or another than was attached (705)
static void files_whole(void) {
    char dir[] = "/tmp/fosta-whole-XXXXXX", path[60];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/plan.pdf", dir);
    enum { THERE, SHORTER, LONGER, EMPTY, GONE, FOLDER, WAYS };
    for (int inside = 0; inside < 2; inside++) for (int way = 0; way < WAYS; way++) { // inside: a picture in the text
        static const char *const HAS[] = {"the plan", "the pl", "the plan, and more", ""};
        if (way < GONE) CHECK(write_file(path, HAS[way], strlen(HAS[way]), 0600));
        if (way == FOLDER) CHECK(!mkdir(path, 0700));
        Draft d = {.html = "<p>x <img src=\"cid:p@x\"></p>", .text = "x"};
        vec_push(&d.files, ((OutFile){.name = "first.txt", .type = "text/plain", .size = 3}));
        buf_str(&d.files.v[0].data, "one");
        vec_push(&d.files, ((OutFile){.name = "plan.pdf", .type = "application/pdf", .path = path, .size = 8, .cid = inside ? "p@x" : NULL}));
        Buf out = {0};
        CHECK(mime_build(&d, NULL, &out) == (way == THERE ? -1 : 1));
        CHECK((strstr(out.p, "dGhlIHBsYW4=") != NULL) == (way == THERE));
        buf_free(&out); buf_free(&d.files.v[0].data); vec_free(&d.files);
        if (way == FOLDER) rmdir(path); else unlink(path);
    }
    rmdir(dir);
}
int main(void) {
    files_whole();
    test_lines();
    test_words(); test_params(); test_addrs(); test_dates(); test_charsets(); test_flowed(); test_nested(); test_damage(); test_build(); test_noise();
    printf("mime: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
