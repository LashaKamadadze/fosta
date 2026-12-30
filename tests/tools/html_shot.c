// Draws letters to pictures, to be looked at beside a browser's:
//   html_shot [-l light] [-k keep colours] [-u unfold] [-b block pictures] [-s scale] -w width file… -o directory
// "cid:name" is taken from img/ next to the letter. Files ending in .txt are plain text (.flowed.txt: format=flowed)
#include "html/html.h"
#include <unistd.h>

static char base[1024];
static bool block;
typedef struct { char name[200]; Image *im; } Pic;
static Vec(Pic) pics;
static const Image *image(const char *url, bool *pending, bool *blocked, void *user) {
    (void)pending; (void)user;
    if (block || !str_starts(url, "cid:")) { *blocked = str_starts(url, "http") || block; return NULL; }
    for (int i = 0; i < pics.n; i++) if (!strcmp(pics.v[i].name, url + 4)) return pics.v[i].im;
    Pic p = {0};
    snprintf(p.name, sizeof p.name, "%s", url + 4);
    char path[2048];
    snprintf(path, sizeof path, "%s/img/%s", base, url + 4);
    Buf b = {0};
    if (read_file(path, &b)) p.im = image_decode(b.p, b.n);
    buf_free(&b);
    vec_push(&pics, p);
    return p.im;
}
DocOptions options(bool dark, bool keep) {
    DocOptions o = {.image = image, .dark = dark, .keep_colors = keep, .body = {.size = 15, .weight = 400, .family = FAM_UI}, .clean_links = true};
    o.text = dark ? 0xFFEDF1F5 : 0xFF17202C;
    o.link = dark ? 0xFF7FB2EE : 0xFF1C5C9E;
    o.quote = dark ? 0xFF7FB2EE : 0xFF1C5C9E;
    o.sheet = dark ? 0xFF263445 : 0xFFFFFFFF;
    o.select = dark ? 0x667FB2EE : 0x551C5C9E;
    o.find = 0xFFFFCB2E;
    return o;
}
int main(int argc, char **argv) {
    bool dark = true, keep = false, unfold = false;
    float width = 700, scale = 1;
    const char *out = ".", *find = NULL;
    int c;
    while ((c = getopt(argc, argv, "lkubs:w:o:f:")) != -1) switch (c) {
        case 'l': dark = false; break;
        case 'k': keep = true; break;
        case 'u': unfold = true; break;
        case 'b': block = true; break;
        case 's': scale = strtof(optarg, NULL); break;
        case 'w': width = strtof(optarg, NULL); break;
        case 'o': out = optarg; break;
        case 'f': find = optarg; break;
        default: return 2;
    }
    font_init();
    for (int i = optind; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) { fprintf(stderr, "cannot read %s\n", argv[i]); return 1; }
        snprintf(base, sizeof base, "%s", argv[i]);
        char *slash = strrchr(base, '/');
        if (slash) *slash = 0; else strcpy(base, ".");
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
        DocOptions o = options(dark, keep);
        double t0 = now_s();
        Doc *d = str_ends(name, ".txt") ? doc_text(b.p, b.n, str_ends(name, ".flowed.txt"), &o) : doc_html(b.p, b.n, &o);
        double t1 = now_s();
        if (unfold && doc_has_quote(d)) doc_toggle_quote(d);
        float pad = 16, h = doc_layout(d, width - 2 * pad, 1), w = doc_width(d) + 2 * pad;
        double t2 = now_s();
        if (find) doc_find(d, find), doc_find_goto(d, 0, NULL);
        h = MIN(h + 2 * pad, 6000);
        int pw = (int)(w * scale), ph = (int)(h * scale);
        u32 *px = xcalloc((size_t)pw * (size_t)ph, 4);
        DrawList *dl = dl_new();
        Target *t = target_new();
        IRect dmg[8];
        dl_begin(dl, w, h, scale);
        dl_rect(dl, rect(0, 0, w, h), o.sheet, 0);
        doc_draw(d, dl, pad, pad, rect(0, 0, w, h));
        dl_render(dl, t, px, pw, ph, pw, dmg, 8);
        char path[2048];
        snprintf(path, sizeof path, "%s/%s-%d-%s.png", out, name, (int)width, keep ? "keep" : dark ? "dark" : "light");
        png_write(path, px, pw, ph, pw);
        printf("%-34s %4.0f x %5.0f  parse %.1f ms, layout %.1f ms%s\n", name, doc_width(d), doc_layout(d, width - 2 * pad, 1), (t1 - t0) * 1e3, (t2 - t1) * 1e3, doc_has_quote(d) ? ", quote" : "");
        doc_free(d);
        dl_free(dl);
        target_free(t);
        free(px);
        buf_free(&b);
    }
    for (int i = 0; i < pics.n; i++) image_free(pics.v[i].im);
    vec_free(&pics);
    render_shutdown();
}
