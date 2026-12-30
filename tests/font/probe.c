// Answers compare.py: what our code makes of a font. Commands on stdin, one a line:
//   F path index weight | O glyph | A glyph | G codepoint | S script rtl byte:cp ...
#include "font/font_i.h"
#include <math.h>

const char *__lsan_default_options(void) { return "detect_leaks=0"; }
int main(void) {
    char *line = NULL;
    size_t room = 0;
    Face *f = NULL;
    int weight = 400;
    static Shape s;
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    while (getline(&line, &room, stdin) > 0) {
        char *p = line + 2;
        p[strcspn(p, "\n")] = 0;
        if (line[0] == 'F') {
            char *w = strrchr(p, ' '), *i = NULL;
            *w = 0;
            i = strrchr(p, ' ');
            *i = 0;
            face_free(f);
            f = face_from(map_file(p), (u32)atoi(i + 1));
            weight = atoi(w + 1);
            printf("%d %d", f ? f->units : 0, f ? f->nglyphs : 0);
        } else if (line[0] == 'O') {
            Outline o = {0};
            face_outline(f, atoi(p), weight, &o, NULL);
            for (int i = 0, c = 0; i < o.pts.n; i++) {
                bool end = c < o.ends.n && o.ends.v[c] == i;
                c += end;
                printf("%.2f,%.2f,%d%s ", o.pts.v[i].x, o.pts.v[i].y, o.pts.v[i].on, end ? "e" : "");
            }
            outline_free(&o);
        } else if (line[0] == 'A') printf("%.2f", face_advance(f, atoi(p), weight));
        else if (line[0] == 'G') printf("%d", face_glyph(f, (u32)strtoul(p, NULL, 16)));
        else if (line[0] == 'S') {
            u32 cp[4096];
            int at[4096], n = 0, script = 0;
            char *t = strtok(p, " ");
            for (int k = 0; k < 256; k++) if (!strcmp(uni_script(k), t)) { script = k; break; }
            bool rtl = atoi(strtok(NULL, " "));
            while ((t = strtok(NULL, " ")) && n < 4096) { at[n] = (int)strtol(t, &t, 10); cp[n++] = (u32)strtoul(t + 1, NULL, 16); }
            shape_run(f, (TextStyle){.size = 16, .weight = (u16)weight}, script, rtl, cp, at, n, 0, 0, &s);
            for (int i = 0; i < s.it.n; i++) printf("%d,%d,%.0f,%.0f,%.0f ", s.it.v[i].glyph, s.it.v[i].byte, s.it.v[i].adv, s.it.v[i].dx, s.it.v[i].dy);
        }
        putchar('\n');
        fflush(stdout);
    }
}
