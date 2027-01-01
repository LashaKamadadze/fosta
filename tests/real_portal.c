// What src/sys/portal.c hears from a real xdg-desktop-portal: tests/real_portal.sh runs it, once for each address, over one line of commands.
#include "sys/sys.h"

const char *tr(const char *english) { return english; }
int main(void) {
    char url[500];
    while (fgets(url, sizeof url, stdin)) {
        url[strcspn(url, "\n")] = 0;
        const double begun = now_s();
        char *w = portal_proxies(url);
        for (char *c = w; c && *c; c++) if (*c == '\n') *c = ' ';
        printf("%s\n", w ? *w ? w : "no proxy" : "no answer");
        fprintf(stderr, "%s: %.2f s\n", url, now_s() - begun);
        fflush(stdout);
        free(w);
    }
    return 0;
}
