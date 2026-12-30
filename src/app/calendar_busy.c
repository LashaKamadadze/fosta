// When the guests have time: what the server says about them, asked once for
// each guest and day and remembered for a while.
#include "app/calendar.h"

enum { KEPT = 64, MOST = 48, FRESH = 300 };
typedef struct {
    int account;
    char *email;
    i64 from, to;
    double asked;       // 0: free
    int serial;         // answers that come after the place was given to another question find nothing
    int n;              // GUEST_ASKED while the answer is on its way
    Busy v[MOST];
} Answer;
static Answer kept[KEPT];
static int serial;

static void answered(const char *email, const Busy *b, int n, bool known, void *user) {
    (void)email;
    for (int i = 0; i < KEPT; i++) {
        Answer *a = &kept[i];
        if (!a->email || a->serial != (int)(intptr_t)user) continue;
        a->n = known ? 0 : GUEST_UNKNOWN;
        for (int k = 0; known && k < n; k++) {
            if (b[k].to <= a->from || b[k].from >= a->to || b[k].to <= b[k].from) continue;
            if (a->n < MOST) a->v[a->n++] = b[k];
            else a->v[MOST - 1].to = MAX(a->v[MOST - 1].to, b[k].to); // rather busy for too long than free by mistake
        }
        if (app.ui) ui_repaint(app.ui);
        return;
    }
}
int guest_busy(int account, const char *email, i64 from, i64 to, const Busy **out) {
    double now = now_s();
    Answer *a = NULL, *oldest = &kept[0];
    for (int i = 0; i < KEPT; i++) {
        Answer *k = &kept[i];
        if (k->email && k->account == account && k->from == from && k->to == to && str_ieq(k->email, email)) a = k;
        if (k->asked < oldest->asked) oldest = k;
    }
    if (!a || now - a->asked > FRESH) {
        bool again = a != NULL;
        if (!a) a = oldest;
        if (!again) {
            free(a->email);
            *a = (Answer){.account = account, .email = xstrdup(email), .from = from, .to = to, .n = GUEST_ASKED};
        } // an old answer stays until the new one is here
        a->asked = now;
        a->serial = ++serial;
        mail_busy(account, email, from, to, answered, (void *)(intptr_t)serial); // may answer before it returns
    }
    *out = a->v;
    return a->n;
}
