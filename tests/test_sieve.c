// uses: base/base.c pim/sieve.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/charset.c mail/plain.c
// The scripts below were run through Pigeonhole's sieve-test, which came to the
// same answers as rule_matches for thousands of random rules and letters.
#include "pim/pim.h"

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
static const char *box(int id) { return id == 1 ? "INBOX/Work \"new\"" : id == 2 ? "ფოსტა" : NULL; }
static const char *box_id(int id) { return id == 1 ? "b\"1" : NULL; }
static const char *keyword(int id) { return id == 1 ? "$label1" : NULL; }
static void script(const Rule *const *r, int n, const char *want, int line) {
    Buf b = {0};
    sieve_write(r, n, box, NULL, keyword, &b);
    const char *got = strstr(b.p, "there.\n");
    got = got ? got + 7 : b.p;
    checks++;
    if (strcmp(got, want)) bad++, printf("line %d:\n--- got\n%s\n--- want\n%s\n", line, got, want);
    buf_free(&b);
}
static bool one(RuleField field, RuleOp op, const char *value, const char *header, const Email *e) {
    RuleIf f = {field, op, (char *)value, (char *)header};
    Rule r = {.on = true, .ifs = {&f, 1, 1}};
    return rule_matches(&r, e);
}
int main(void) {
    RuleIf ifs[] = {{RF_FROM, RO_IS, (char *)"boss@x.ge", NULL}, {RF_SUBJECT, RO_CONTAINS, (char *)"say \"hi\" \\ now", NULL}};
    RuleThen thens[] = {{RA_MOVE, 1, 0, NULL}, {RA_LABEL, 0, 1, NULL}, {RA_STAR, 0, 0, NULL}, {RA_STOP, 0, 0, NULL}};
    Rule a = {.name = (char *)"Work\n} evil {", .on = true, .ifs = {ifs, 2, 2}, .thens = {thens, 4, 4}};
    RuleIf ifs2[] = {{RF_SUBJECT, RO_STARTS, (char *)"50%*?", NULL}, {RF_BODY, RO_NOT_CONTAINS, (char *)"Привет", NULL}, {RF_SIZE, RO_OVER, (char *)"5 MB", NULL}, {RF_HEADER, RO_EXISTS, NULL, (char *)"X-Foo"},
                     {RF_HEADER, RO_IS, (char *)"x", (char *)"bad name"}, {RF_FROM, RO_ENDS, (char *)"Beridze", NULL}, {RF_LIST, RO_CONTAINS, (char *)"  ", NULL}};
    RuleThen thens2[] = {{RA_COPY, 2, 0, NULL}, {RA_FORWARD, 0, 0, (char *)"me@y.ge"}, {RA_READ, 0, 0, NULL}, {RA_TRASH, 0, 0, NULL}};
    Rule b = {.name = (char *)"", .on = true, .any = true, .ifs = {ifs2, 7, 7}, .thens = {thens2, 4, 4}};
    RuleThen thens3[] = {{RA_REJECT, 0, 0, (char *)"No, \"thanks\".\nBye"}, {RA_MOVE, 1, 0, NULL}};
    Rule c = {.name = (char *)"No", .on = true, .ifs = {ifs, 1, 1}, .thens = {thens3, 2, 2}};
    RuleThen gone[] = {{RA_MOVE, 9, 0, NULL}};
    Rule d = {.name = (char *)"Gone", .on = true, .thens = {gone, 1, 1}}, off = {.name = (char *)"Off", .thens = {thens, 4, 4}};
    script((const Rule *const[]){&a, &off}, 2,
        "require [\"fileinto\", \"mailbox\", \"imap4flags\"];\n\n# Work } evil {\nif allof(\n    address :all :is \"from\" \"boss@x.ge\",\n    header :contains \"subject\" \"say \\\"hi\\\" \\\\ now\") {\n"
        "    addflag \"$label1\";\n    addflag \"\\\\Flagged\";\n    fileinto :create \"INBOX/Work \\\"new\\\"\";\n    stop;\n}\n", __LINE__);
    script((const Rule *const[]){&b}, 1,
        "require [\"fileinto\", \"mailbox\", \"special-use\", \"copy\", \"imap4flags\", \"body\"];\n\n# Rule without a name\nif anyof(\n    header :matches \"subject\" \"50%\\\\*\\\\?*\",\n"
        "    not body :text :contains [\"Привет\", \"привет\", \"ПРИВЕТ\"],\n    size :over 5000000,\n    exists \"X-Foo\",\n    false,\n"
        "    anyof(address :all :matches \"from\" \"*Beridze\", header :matches \"from\" [\"*Beridze <*\", \"*Beridze\\\" <*\"]),\n    false) {\n"
        "    addflag \"\\\\Seen\";\n    fileinto :copy :create \"ფოსტა\";\n    redirect :copy \"me@y.ge\";\n    fileinto :specialuse \"\\\\Trash\" \"Trash\";\n}\n", __LINE__);
    script((const Rule *const[]){&c}, 1, "require [\"reject\"];\n\n# No\nif address :all :is \"from\" \"boss@x.ge\" {\n    reject \"No, \\\"thanks\\\". Bye\";\n    stop;\n}\n", __LINE__);
    script((const Rule *const[]){&d}, 1, "\n# Gone\nif true {\n    # The mailbox of this rule no longer exists\n}\n", __LINE__);
    script(NULL, 0, "", __LINE__);
    Buf named = {0}; // by their ids, as far as they have one
    sieve_write((const Rule *const[]){&a, &b}, 2, box, box_id, keyword, &named);
    CHECK(strstr(named.p, "require [\"fileinto\", \"mailbox\", \"mailboxid\", ") && strstr(named.p, "fileinto :mailboxid \"b\\\"1\" :create \"INBOX/Work \\\"new\\\"\";") && strstr(named.p, "fileinto :copy :create \"ფოსტა\";"));
    buf_free(&named);

    Addr from = {(char *)"Nino Beridze", (char *)"nino@x.ge"}, to[] = {{(char *)"", (char *)"me@x.ge"}, {(char *)"Éric Dupont", (char *)"eric@y.ge"}};
    Email e = {.from = {&from, 1, 1}, .to = {to, 1, 1}, .cc = {to + 1, 1, 1}, .subject = (char *)"ПРИВЕТ, 100% Sale*", .size = 6000000, .flags = F_ATTACH,
               .headers = (char *)"X-Foo: =?utf-8?Q?a_b?=\r\nList-Id: News <n.x.ge>\r\n", .html = (char *)"<p>Hello <b>big</b> world</p>"};
    CHECK(one(RF_FROM, RO_CONTAINS, "NINO", NULL, &e) && one(RF_FROM, RO_CONTAINS, "beridze <nino", NULL, &e) && !one(RF_FROM, RO_CONTAINS, "ana", NULL, &e));
    CHECK(one(RF_FROM, RO_IS, "nino beridze", NULL, &e) && one(RF_FROM, RO_IS, "nino@X.ge", NULL, &e) && !one(RF_FROM, RO_IS, "nino", NULL, &e));
    CHECK(one(RF_FROM, RO_ENDS, "@x.ge", NULL, &e) && one(RF_FROM, RO_STARTS, "Nino B", NULL, &e) && one(RF_TO, RO_IS, "éric dupont", NULL, &e));
    CHECK(one(RF_SUBJECT, RO_CONTAINS, "привет", NULL, &e) && one(RF_SUBJECT, RO_ENDS, "sale*", NULL, &e) && !one(RF_SUBJECT, RO_NOT_CONTAINS, "привет", NULL, &e) && !one(RF_SUBJECT, RO_STARTS, "*", NULL, &e));
    CHECK(one(RF_SIZE, RO_OVER, "5 MB", NULL, &e) && one(RF_SIZE, RO_UNDER, "7000000", NULL, &e) && !one(RF_SIZE, RO_OVER, "", NULL, &e) && !one(RF_SIZE, RO_OVER, "6000k", NULL, &e));
    CHECK(one(RF_ATTACH, RO_EXISTS, NULL, NULL, &e) && one(RF_LIST, RO_CONTAINS, "n.x.ge", NULL, &e) && one(RF_HEADER, RO_IS, "a b", "x-foo", &e) && !one(RF_HEADER, RO_EXISTS, NULL, "X-Bar", &e));
    CHECK(one(RF_BODY, RO_CONTAINS, "hello big world", NULL, &e) && !one(RF_BODY, RO_CONTAINS, "<b>", NULL, &e));
    CHECK(!one(RF_SUBJECT, RO_CONTAINS, " ", NULL, &e) && !one(RF_SUBJECT, RO_NOT_CONTAINS, NULL, NULL, &e)); // unfinished conditions never hold
    Email empty = {0};
    for (int f = RF_FROM; f <= RF_HEADER; f++) for (int o = RO_CONTAINS; o <= RO_EXISTS; o++) one(f, o, "x", "X", &empty);
    printf("sieve: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
