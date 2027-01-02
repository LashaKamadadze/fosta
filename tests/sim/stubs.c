// In the place of what is left out of the simulation (README.md): painting, the boxes, the lock-down, the log, and how long the keyring takes
#include "app/app.h"
#include "person.h"
#include "sys/box.h"
#include "sys/sys.h"

#define P (W->person)
int dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max);
int __wrap_dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max);
int __wrap_dl_render(DrawList *d, Target *t, u32 *px, int w, int h, int stride, IRect *dmg, int max) { (void)d, (void)t, (void)px, (void)w, (void)h, (void)stride, (void)dmg, (void)max; return 0; } // nothing is painted
void __wrap_box_warm(void); void __wrap_box_warm(void) {}
Box *__wrap_box_take(BoxKind kind); Box *__wrap_box_take(BoxKind kind) { (void)kind; return NULL; }
bool __wrap_box_job(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu);
bool __wrap_box_job(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu) {
    static void (*const jobs[JOB_KINDS])(const u8 *, size_t, Buf *) = {box_do_image, box_do_image, box_do_mime, box_do_ics, NULL, box_do_paste, box_do_html_clean, box_do_html_text, box_do_table, box_do_crl, box_do_outlook};
    (void)stop, (void)seconds;
    if (cpu) *cpu = 0;
    out->n = 0;
    if (jobs[job]) jobs[job](p, n, out);
    pass_time((i64)(between(R_TIME, .1, 5) * 1e6));
    return out->n;
}
void __wrap_self_lock(void); void __wrap_self_lock(void) {}
void __wrap_self_fence(const char *const *dirs, int n); void __wrap_self_fence(const char *const *dirs, int n) { (void)dirs, (void)n; }
void __wrap_sys_no_dumps(void); void __wrap_sys_no_dumps(void) {}
void __wrap_log_msg(const char *f, ...);
void __wrap_log_msg(const char *f, ...) {
    if (!W || !W->loud || !sim_on) return;
    char s[1300];
    va_list ap;
    va_start(ap, f);
    vsnprintf(s, sizeof s, f, ap);
    va_end(ap);
    say("   | %s", s);
}
// The keyring takes its time, as this seed says
static void keyring(void) { if (W->mood.secret_slow > 0 && !setting_up) pass_time((i64)(between(R_DISK, .2, 1) * W->mood.secret_slow * 1e9)); }
bool __real_secret_set(const char *a, const char *k, const char *v); bool __wrap_secret_set(const char *a, const char *k, const char *v);
bool __wrap_secret_set(const char *a, const char *k, const char *v) {
    if (P && str_starts(a, "ana@example.org")) P->password = 1, P->password_at = W->now;
    say("keyring: %s of %s is to be saved", k, a);
    keyring();
    bool ok = __real_secret_set(a, k, v);
    if (ok && P && str_starts(a, "ana@example.org")) P->password = 2;
    return ok;
}
bool __real_secret_make(const char *a, const char *k, const char *v, char **stands); bool __wrap_secret_make(const char *a, const char *k, const char *v, char **stands);
bool __wrap_secret_make(const char *a, const char *k, const char *v, char **stands) { say("keyring: %s of %s is made, if there is none", k, a); keyring(); return __real_secret_make(a, k, v, stands); }
char *__real_secret_read(const char *a, const char *k, SecretStatus *s); char *__wrap_secret_read(const char *a, const char *k, SecretStatus *s);
char *__wrap_secret_read(const char *a, const char *k, SecretStatus *s) { say("keyring: %s of %s is asked for", k, a); keyring(); return __real_secret_read(a, k, s); }
