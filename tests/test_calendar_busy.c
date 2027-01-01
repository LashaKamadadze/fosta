// uses: base/base.c app/calendar_busy.c
// What is remembered of the guests' free and busy times, with a server that answers when we want it to.
#include "app/calendar.h"

App app;
static int bad, asked;
#define CHECK(c) do { if (!(c)) { bad++; printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void ui_repaint(UI *ui) { (void)ui; }
static struct { char email[64]; BusyFn fn; void *user; } wait[200];
static bool at_once;
void mail_busy(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user) {
    (void)account; (void)from; (void)to;
    snprintf(wait[asked].email, sizeof wait[asked].email, "%s", email);
    wait[asked].fn = fn;
    wait[asked++].user = user;
    if (at_once) fn(email, NULL, 0, false, user);
}
static void tell(int i, const Busy *b, int n, bool known) { wait[i].fn(wait[i].email, b, n, known, wait[i].user); }

int main(void) {
    const Busy *v;
    // Asked once, however often the window is drawn; the answer is for that guest, day and account
    CHECK(guest_busy(1, "nino@post.example", 1000, 2000, &v) == GUEST_ASKED);
    CHECK(guest_busy(1, "Nino@post.example", 1000, 2000, &v) == GUEST_ASKED && asked == 1);
    CHECK(guest_busy(1, "nino@post.example", 2000, 3000, &v) == GUEST_ASKED && asked == 2);
    CHECK(guest_busy(2, "nino@post.example", 1000, 2000, &v) == GUEST_ASKED && asked == 3);
    tell(0, (Busy[]){{1100, 1200, 0}, {1500, 1500, 0}, {900, 1000, 0}, {1900, 2600, 2}}, 4, true); // nothing long, before, and into the next day
    CHECK(guest_busy(1, "nino@post.example", 1000, 2000, &v) == 2 && v[0].from == 1100 && v[1].to == 2600);
    tell(1, NULL, 0, true);
    CHECK(guest_busy(1, "nino@post.example", 2000, 3000, &v) == 0); // free
    tell(2, NULL, 0, false);
    CHECK(guest_busy(2, "nino@post.example", 1000, 2000, &v) == GUEST_UNKNOWN && asked == 3); // which is not the same as free
    // An answer before the question returns
    at_once = true;
    CHECK(guest_busy(1, "here@post.example", 1000, 2000, &v) == GUEST_UNKNOWN);
    at_once = false;
    // However many there are, and in whatever order: each of them, or the one that clashes would be missing
    static Busy many[300];
    for (int i = 0; i < 300; i++) many[i] = (Busy){10000 + i * 100, 10000 + i * 100 + 50, 0};
    guest_busy(1, "full@post.example", 10000, 90000, &v);
    tell(asked - 1, many, 300, true);
    int n = guest_busy(1, "full@post.example", 10000, 90000, &v);
    CHECK(n == 300 && v[299].to == many[299].to);
    many[48] = (Busy){70000, 71000, 0}, many[49] = (Busy){60000, 61000, 0};
    guest_busy(1, "mixed@post.example", 10000, 90000, &v);
    tell(asked - 1, many, 50, true);
    CHECK(guest_busy(1, "mixed@post.example", 10000, 90000, &v) == 50 && v[49].from == 60000 && v[48].to == 71000);
    // So many guests that the first ones are forgotten: their late answers reach nobody
    guest_busy(1, "late@post.example", 1, 2, &v);
    int late = asked - 1;
    for (int i = 0; i < 100; i++) {
        char email[64];
        snprintf(email, sizeof email, "guest%d@post.example", i);
        CHECK(guest_busy(1, email, 1, 2, &v) == GUEST_ASKED);
    }
    tell(late, (Busy[]){{1, 2, 0}}, 1, true);
    CHECK(guest_busy(1, "guest99@post.example", 1, 2, &v) == GUEST_ASKED);
    printf(bad ? "%d failures\n" : "busy ok\n", bad);
    return bad != 0;
}
