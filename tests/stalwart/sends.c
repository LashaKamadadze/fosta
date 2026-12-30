// uses: base/*.c mail/*.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/*.c sys/secret.c sys/conn.c sys/wire.c sys/dh.c sys/tpm.c app/settings.c app/tr.c app/tr_ka.c
// Letters are sent, and the program is killed around that moment, again and again: each arrives once, and lies in Sent once.
// Where nobody can know whether it went out, it stands in the outbox and says so, and is not sent again by itself.
// Every third is encrypted and has two in Bcc, and so leaves as three (mail/parts.h): each of them arrives once, or is asked about
// by name; nobody but the sender hears of a Bcc, and no copy is left behind. Then the person sends again what is in doubt, and is
// killed at that, too.
// Of one that came twice it is shown what the server knows. ROUNDS=20, KILLS=6 in each. run.sh sends
#define KILLED_ONLY_PARTS
#include "killed.c"
#include "mail/parts.h"

static int first, many; // the numbers of the letters of this child
static u32 seed;
static int dice(int n) { seed = seed * 1103515245u + 12345u; return (int)(seed >> 8) % n; }
static bool in_three(int i) { return i % 3 == 1; }
static const char *const WHO[] = {"beka", "dato", "big"};
static void finish(Draft *d, const char *subject) { // as the composer does it; what is inside does not matter here
    Buf b = {0};
    d->encrypt = true;
    vec_push(&d->bcc, ((Addr){NULL, xstrdup("dato@example.org")}));
    vec_push(&d->bcc, ((Addr){NULL, xstrdup("big@example.org")}));
    for (int i = 0; i < 3; i++) {
        char msg[700], to[40];
        snprintf(to, sizeof to, "%s@example.org", WHO[i]);
        snprintf(msg, sizeof msg, "From: ana@example.org\r\nTo: beka@example.org\r\n%sSubject: %s\r\nMessage-ID: <three.%s@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"; boundary=b\r\n\r\n"
                 "--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n\r\n--b\r\nContent-Type: application/octet-stream; name=\"encrypted.asc\"\r\n\r\nfor %s\r\n--b--\r\n",
                 i ? "" : "Bcc: dato@example.org, big@example.org\r\n", subject, subject + 5, WHO[i]); // "Once 17": a name of its own, or one letter is taken for the other
        part_put(&b, (const char *const[]){to}, 1, false, msg, strlen(msg));
    }
    d->sealed = b.p;
}
static void sends_and_dies(int ms) {
    WAIT(calendar_of(ana), 10);
    if (dice(3)) let(dice(300) / 1000.);
    for (int i = 0; i < many; i++) {
        char subject[40];
        snprintf(subject, sizeof subject, "Once %d", first + i);
        Draft d = {.account = ana, .subject = xstrdup(subject), .html = xstrdup("<p>only once</p>")};
        vec_push(&d.to, ((Addr){NULL, xstrdup("beka@example.org")}));
        if (in_three(first + i)) finish(&d, subject);
        int box = mail_send(&d, 0);
        log_msg("test: %s is letter %d", subject, box);
        draft_free(&d);
        if (dice(2)) let(dice(15) / 1000.);
    }
    let(ms / 1000.);
    kill(getpid(), SIGKILL);
}
static bool rests(void) { for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).state != 2) return false; return calm(); }
static char *asked_file(void) { static char path[200]; snprintf(path, sizeof path, "%s/asked", getenv("DIR")); return path; }
static bool lies_in_sent(int email) { const Email *e = email_get(email); for (int i = 0; e && i < e->boxes.n; i++) if (e->boxes.v[i] == box_role(ana, ROLE_SENT)->id) return true; return false; }
static void all_gone(int x) {
    (void)x;
    WAIT(rests(), 90);
    Buf b = {0};
    for (int i = 0; i < outbox_count(); i++) { // the ones the person has to decide about
        OutItem o = outbox_at(i);
        bool never = o.error && !o.doubt && (strstr(o.error, "closed before this letter was ready") || strstr(o.error, "that did not happen")); // killed before its finished form was on the disk; the second when it is sent again after that
        CHECK((o.error && (never || strstr(o.error, "cannot tell whether it arrived"))) || (printf("    %s, doubt %d: %s\n", o.subject, o.doubt, o.error ? o.error : "-"), false));
        buf_fmt(&b, "[%s]%s\n", o.subject, o.error ? o.error : "");
        log_msg("test: asked about letter %d, %s: %s", o.id, o.subject, o.error);
        if (o.doubt && strstr(o.error, "Bcc copy")) { // it lies in Sent like any other, and says so there, also after this start
            CHECK(o.begun && o.email && !outbox_for(o.email).id && outbox_copies(o.email).id == o.id && lies_in_sent(o.email));
            CHECK(!mail_unsend(o.id, NULL));
        }
        if (o.begun) CHECK(!mail_unsend(o.id, NULL));
    }
    write_file(asked_file(), b.p ? b.p : "", b.n, 0600);
    buf_free(&b);
    mail_shutdown();
}
static void sends_again_and_dies(int ms) { // what is in doubt, all of it at once
    WAIT(calendar_of(ana), 10);
    for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).state == 2) { log_msg("test: %s once more", outbox_at(i).subject); outbox_retry(outbox_at(i).id); }
    let(ms / 1000.);
    kill(getpid(), SIGKILL);
}
static const Json *letters_of(const char *user) {
    Buf b = {0}, ids = {0};
    json_write(json_get(ask(user, "Email/query", "\"sort\":[{\"property\":\"receivedAt\",\"isAscending\":false}],\"limit\":400"), "ids"), &ids); // the newest: the server gives out no more than 500 at once
    buf_fmt(&b, "\"ids\":%s,\"properties\":[\"id\",\"subject\",\"mailboxIds\",\"keywords\",\"messageId\",\"receivedAt\",\"header:Received:asRaw:all\"]", ids.p);
    const Json *r = json_get(ask(user, "Email/get", b.p), "list");
    buf_free(&b); buf_free(&ids);
    return r;
}
static void show(const Json *all, const char *who, const char *subject) {
    for (const Json *x = all ? all->child : NULL; x; x = x->next) if (str_eq(json_str(x, "subject"), subject)) { Buf b = {0}; json_write(x, &b); printf("      %s: %s\n", who, b.p); buf_free(&b); }
}
static int copies[3][20000], asked3, twice3;
static int count_of(const Json *all, const char *subject) { int n = 0; for (const Json *x = all ? all->child : NULL; x; x = x->next) n += str_eq(json_str(x, "subject"), subject); return n; }
static void three_ways(int from, int to, const Json *here, const char *doubts, bool again) {
    const Json *there[3];
    for (int w = 0; w < 3; w++) there[w] = letters_of(WHO[w]);
    for (int i = from; i < to; i++) {
        if (!in_three(i)) continue;
        char subject[40], listed[50], line[900] = "";
        snprintf(subject, sizeof subject, "Once %d", i);
        snprintf(listed, sizeof listed, "[%s]", subject);
        const char *at = strstr(doubts, listed);
        if (at) snprintf(line, sizeof line, "%.*s", (int)strcspn(at, "\n"), at);
        bool whole = *line && !strstr(line, "Bcc copy"), never = strstr(line, "did not happen") || strstr(line, "was ready to go"), good = true;
        for (int w = 0; w < 3; w++) {
            int n = count_of(there[w], subject);
            for (int k = 0; !n && !*line && k < 20; k++) { usleep(500000); there[w] = letters_of(WHO[w]); n = count_of(there[w], subject); }
            int most = again ? copies[w][i] % 10 + (copies[w][i] >= 10) : 1; // once more only for whom it was asked about
            bool named = w ? strstr(line, "Bcc copy") && (strstr(line, WHO[w]) || strstr(line, "more)")) : whole;
            bool may_miss = never || named || (whole && !strstr(line, WHO[w])) || (whole && w == 0);
            good &= n <= most && (n || may_miss);
            twice3 += n > 1 && !again;
            if (!again) copies[w][i] = n + (named || whole ? 10 : 0), asked3 += named;
        }
        int own = 0, left = 0;
        for (const Json *x = here ? here->child : NULL; x; x = x->next) if (str_eq(json_str(x, "subject"), subject)) {
            const Json *kw = json_get(x, "keywords");
            bool part = false;
            for (const Json *k = kw ? kw->child : NULL; k; k = k->next) part |= str_starts(k->key, "fosta-part-") || str_eq(k->key, "$draft");
            if (part) left++; else own++;
        }
        good &= !left && own == !whole;
        if (good) continue;
        bad++;
        printf("  %s%s: beka %d, dato %d, big %d, in Sent %d, left behind %d; asked: %s\n", subject, again ? ", sent again" : "", count_of(there[0], subject), count_of(there[1], subject), count_of(there[2], subject), own, left, line);
        show(here, "ana", subject);
        fflush(stdout);
    }
}
static void forgets_all(int x) { // the person lets the rest be
    (void)x;
    WAIT(rests(), 60);
    for (int i = outbox_count(); i-- > 0;) { OutItem o = outbox_at(i); Draft d = {0}; if (o.doubt) outbox_let_be(o.id); else if (mail_unsend(o.id, &d)) draft_free(&d); }
    WAIT(rests() && !outbox_count(), 60);
    mail_shutdown();
}
int main(void) {
    (void)what_was_made; (void)one_of_each; (void)all_there; (void)settles; (void)moves_and_dies; // of killed.c
    int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 20, kills = getenv("KILLS") ? atoi(getenv("KILLS")) : 6, killed = 0, twice = 0, lost = 0, extra = 0, unsure = 0, arrived = 0;
    seed = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1;
    if (child(set_up, 0)) return 1;
    int next = 0;
    for (int r = 0; r < rounds; r++) {
        int from = next;
        for (int k = 0; k < kills; k++) {
            first = next; many = 1 + dice(4);
            int ms = dice(3) ? dice(25) : dice(200);
            next += many;
                log_msg("test: round %d, the next is killed after %d ms", r, ms);
            CHECK(child(sends_and_dies, ms) == -1);
            killed++;
            dice(7);
        }
        if (child(all_gone, 0)) { printf("  round %d does not come to rest\n", r); bad++; }
        Buf doubt = {0};
        read_file(asked_file(), &doubt);
        const Json *there = letters_of("beka"), *here = letters_of("ana");
        three_ways(from, next, here, doubt.p ? doubt.p : "", false);
        for (int i = from; i < next; i++) {
            if (in_three(i)) continue;
            char subject[40];
            int n = 0, own = 0;
            snprintf(subject, sizeof subject, "Once %d", i);
            for (const Json *x = there ? there->child : NULL; x; x = x->next) n += str_eq(json_str(x, "subject"), subject);
            for (const Json *x = here ? here->child : NULL; x; x = x->next) own += str_eq(json_str(x, "subject"), subject);
            char listed[50];
            snprintf(listed, sizeof listed, "[%s]", subject);
            bool ask_him = doubt.p && strstr(doubt.p, listed);
            unsure += ask_him; arrived += ask_him && n;
            for (int w = 0; n < 1 && !ask_him && w < 20; w++) { usleep(500000); there = letters_of("beka"); n = 0; for (const Json *x = there ? there->child : NULL; x; x = x->next) n += str_eq(json_str(x, "subject"), subject); }
            twice += n > 1; lost += n < 1 && !ask_him; extra += own != !ask_him;
            if (n <= 1 && (n || ask_him) && own == !ask_him) continue;
            bad++;
            printf("  %s: %d times with beka, %d times with ana\n", subject, n, own);
            show(there, "beka", subject); show(here, "ana", subject);
            for (const Json *x = here ? here->child : NULL; x; x = x->next) {
                if (!str_eq(json_str(x, "subject"), subject)) continue;
                char args[200];
                snprintf(args, sizeof args, "\"filter\":{\"emailIds\":[\"%s\"]}", json_str(x, "id"));
                Buf b = {0};
                json_write(json_get(ask("ana", "EmailSubmission/query", args), "ids"), &b);
                Buf g = {0};
                buf_fmt(&g, "\"ids\":%s", b.p);
                Buf s = {0};
                json_write(json_get(ask("ana", "EmailSubmission/get", g.p), "list"), &s);
                printf("      submissions of %s: %s\n", json_str(x, "id"), s.p);
                buf_free(&b); buf_free(&g); buf_free(&s);
            }
            fflush(stdout);
        }
        // Now the person sends again what is in doubt, and is killed at that as well: only what was asked about may come a second time
        CHECK(child(sends_again_and_dies, dice(60)) == -1);
        if (child(all_gone, 0)) { printf("  round %d does not come to rest the second time\n", r); bad++; }
        Buf still = {0};
        read_file(asked_file(), &still);
        three_ways(from, next, letters_of("ana"), still.p ? still.p : "", true);
        buf_free(&still);
        if (child(forgets_all, 0)) bad++;
        buf_free(&doubt);
    }
    printf("%d kills, %d letters: %d twice, %d lost without a word, %d not as they should be with the sender; the person is asked about %d, of which %d had arrived\n", killed, next, twice, lost, extra, unsure, arrived);
    const Json *notes = json_get(ask("ana", "EmailSubmission/query", "\"limit\":5000"), "ids"); // the server takes no more at some number (366), and a letter in three parts makes three
    CHECK(notes && notes->len < 200);
    printf("%d notes of letters sent are left on the server\n", notes ? (int)notes->len : -1);
    printf("in three parts: %d came twice, %d were asked about\n", twice3, asked3);
    printf(bad ? "%d wrong\n" : "sends: good\n", bad);
    return bad != 0;
}
