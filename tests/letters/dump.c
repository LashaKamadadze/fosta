// What the engine made of a letter, for letters.py to compare with Chromium: every word with its
// place, size and colour, every picture, every box with a ground or a border, and a drawing.
//   dump [-l light | -k dark sheet, own colours] [-b pictures blocked] [-u unfold] [-z zoom] [-s scale]
//        [-i directory of pictures] [-t find] -w width -o directory file...
// Pictures: "cid:name" and http://…/name both come from the directory of pictures.
#include "html/internal.h"
#include <unistd.h>

static void unbase64(const char *s, Buf *b) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    u32 v = 0;
    for (int n = 0; *s && *s != '='; s++) {
        const char *p = strchr(set, *s);
        if (!p) continue;
        v = v << 6 | (u32)(p - set);
        if (++n % 4 == 0) { buf_ch(b, (char)(v >> 16)); buf_ch(b, (char)(v >> 8)); buf_ch(b, (char)v); v = 0; n = 0; }
        else if (!s[1] || s[1] == '=') { v <<= 6 * (4 - n); buf_ch(b, (char)(v >> 16)); if (n == 3) buf_ch(b, (char)(v >> 8)); }
    }
}
static const char *img_dir = ".";
static bool block;
typedef struct { char *name; Image *im; } Pic;
static Vec(Pic) pics;
static const Image *image(const char *url, bool *pending, bool *blocked, void *user) {
    (void)pending, (void)user;
    bool remote = str_istarts(url, "http");
    if (remote && block) { *blocked = true; return NULL; }
    Buf b = {0};
    const char *name = url;
    if (!str_istarts(url, "data:")) {
        name = str_istarts(url, "cid:") ? url + 4 : strrchr(url, '/') + 1;
    }
    for (int i = 0; i < pics.n; i++) if (!strcmp(pics.v[i].name, name)) return pics.v[i].im;
    Pic p = {.name = xstrdup(name)};
    if (str_istarts(url, "data:")) {
        const char *c = strstr(url, ";base64,");
        if (c) unbase64(c + 8, &b);
        else if ((c = strchr(url, ','))) buf_add(&b, c + 1, strlen(c + 1));
    } else {
        char path[2048];
        int n = (int)strcspn(name, "?#@");
        snprintf(path, sizeof path, "%s/%.*s", img_dir, n, name);
        read_file(path, &b);
    }
    if (b.n) p.im = image_decode(b.p, b.n);
    buf_free(&b);
    vec_push(&pics, p);
    return p.im;
}

static FILE *out;
static bool comma;
static void item(void) { if (comma) fputs(",\n", out); comma = true; }
static void quoted(const char *s, int n) {
    fputc('"', out);
    for (int i = 0; i < n; i++) {
        u8 c = (u8)s[i];
        if (c == '"' || c == '\\') fprintf(out, "\\%c", c);
        else if (c < 32) fprintf(out, "\\u%04x", c);
        else fputc(c, out);
    }
    fputc('"', out);
}

static int count_tag[T_COUNT + 2];
typedef struct { const Node *n; int nth; } Nth;
static Nth *nths; // open addressing
static u32 nth_cap;
static u32 nth_slot(const Node *n) {
    u32 k = (u32)((uintptr_t)n * 0x9E3779B97F4A7C15ull >> 40) & (nth_cap - 1);
    while (nths[k].n && nths[k].n != n) k = (k + 1) & (nth_cap - 1);
    return k;
}
static void number_nodes(const Tree *t) { // the third <td> of the letter is "td3", here and in Chromium
    memset(count_tag, 0, sizeof count_tag);
    free(nths);
    for (nth_cap = 1024; nth_cap < (u32)t->nodes * 2 + 64; nth_cap *= 2) {}
    nths = xcalloc(nth_cap, sizeof *nths);
    for (Node *n = t->body; n; n = node_next(n, t->body)) {
        if (n->tag == T_TEXT || n->tag >= T_COUNT) continue;
        nths[nth_slot(n)] = (Nth){n, ++count_tag[n->tag]};
    }
}
static int nth_of(const Node *n) { return nths[nth_slot(n)].nth; }

static void words(const Box *b, const Line *l, float ox, float oy) {
    for (int k = l->frag; k < l->frag + l->nfrag; k++) {
        const Frag *f = &b->lines->frags.v[k];
        if (f->kind != FR_TEXT || f->box->st->hidden || !f->n) continue;
        const char *s = f->box->t.text + f->at;
        TextStyle ts = text_style(f->box->st);
        float a = text_ascent(ts), d = text_descent(ts);
        for (int i = 0; i < f->n;) {
            if ((u8)s[i] <= ' ') { i++; continue; }
            int j = i;
            while (j < f->n && (u8)s[j] > ' ') { // as letters.py does it: a word, or one ideograph
                const char *p = s + j;
                u32 cp = utf8_next(&p, s + f->n);
                bool cjk = (cp >= 0x2E80 && cp < 0xA000) || (cp >= 0xFF00 && cp < 0xFFF0);
                if (cp == 0xA0 || (cjk && j > i)) break;
                j = (int)(p - s);
                if (cjk) break;
            }
            if (j == i) { i += 2; continue; } // a space that does not break
            float x0 = frag_x(f, i), x1 = frag_x(f, j);
            if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
            item();
            fputs("{\"t\":", out);
            quoted(s + i, j - i);
            fprintf(out, ",\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"size\":%.2f,\"weight\":%d,\"italic\":%d,\"fam\":%d,\"c\":\"%08x\",\"deco\":%d,\"line\":[%.1f,%.1f]}", (double)(ox + f->x + x0),
                    (double)(oy + f->y - a), (double)(x1 - x0), (double)(a + d), (double)f->box->st->size, f->box->st->weight, f->box->st->italic, f->box->st->family, f->box->st->color,
                    f->box->st->deco, (double)(oy + l->y), (double)l->h);
            i = j;
        }
    }
}
static int depth;
static void walk(const Box *b, float x, float y, int what) {
    if (++depth > 400) { depth--; return; }
    if (b->kind == BX_LINES) {
        const Lines *L = b->lines;
        for (int i = 0; i < L->lines.n; i++) if (what == 0) words(b, &L->lines.v[i], x, y);
        for (int i = 0; i < L->items.n; i++) {
            const Item *it = &L->items.v[i];
            if (it->kind == IT_ATOM || it->kind == IT_FLOAT || it->kind == IT_ABS) walk(it->box, x + it->box->x + it->box->dx, y + it->box->y + it->box->dy, what);
        }
        depth--;
        return;
    }
    if (b->kind == BX_IMAGE) {
        if (what == 1 && b->node) {
            const char *src = image_url(b->node);
            item();
            fputs("{\"src\":", out);
            quoted(src ? src : "", src ? (int)MIN(strlen(src), 120) : 0);
            fprintf(out, ",\"n\":%d,\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"there\":%s}", nth_of(b->node), (double)(x + b->pl), (double)(y + b->pt), (double)(b->w - b->pl - b->pr),
                    (double)(b->h - b->pt - b->pb), b->img.im ? "true" : "false");
        }
        depth--;
        return;
    }
    if (what == 2 && b->node && b->node->tag < T_COUNT && b->st) {
        const Style *s = b->st;
        bool edge = false;
        for (int i = 0; i < 4; i++) edge |= s->bwidth[i] > 0 && s->bstyle[i] && s->bcolor[i] >> 24;
        if (s->bg >> 24 || s->grad || s->bg_url || edge || b->kind == BX_TABLE) {
            float c = b->kind == BX_TABLE && b->table->caption ? b->table->caption->h : 0;
            item();
            fprintf(out, "{\"id\":\"%s%d\",\"x\":%.1f,\"y\":%.1f,\"w\":%.1f,\"h\":%.1f,\"bg\":\"%08x\",\"edge\":%d}", tag_name(b->node), nth_of(b->node), (double)x, (double)(y + c), (double)b->w, (double)(b->h - c),
                    s->bg, edge);
        }
    }
    if (b->kind == BX_TABLE && b->table->caption) walk(b->table->caption, x + b->table->caption->x, y, what);
    for (const Box *c = b->first; c; c = c->next) walk(c, x + c->x + c->dx, y + c->y + c->dy + b->drop, what);
    depth--;
}

int main(int argc, char **argv) {
    bool dark = true, keep = false, unfold = false, copy = false;
    float width = 700, scale = 1, zoom = 1;
    const char *dir = ".", *find = NULL, *drags = NULL;
    int c;
    while ((c = getopt(argc, argv, "lkubcs:z:w:o:i:t:p:")) != -1) switch (c) {
        case 'l': dark = false; break;
        case 'k': keep = true; break;
        case 'u': unfold = true; break;
        case 'b': block = true; break;
        case 's': scale = strtof(optarg, NULL); break;
        case 'z': zoom = strtof(optarg, NULL); break;
        case 'w': width = strtof(optarg, NULL); break;
        case 'o': dir = optarg; break;
        case 'i': img_dir = optarg; break;
        case 't': find = optarg; break;
        case 'c': copy = true; break; // everything selected, as HTML, to standard output
        case 'p': drags = optarg; break; // "x0 y0 x1 y1 word to find" on each line of this file: what a drag takes up, how often the word is found
        default: return 2;
    }
    font_init();
    const char *mode = keep ? "keep" : dark ? "dark" : "light";
    for (int i = optind; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) { fprintf(stderr, "cannot read %s\n", argv[i]); return 1; }
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
        DocOptions o = {.image = image, .dark = dark, .keep_colors = keep, .body = {.size = 15, .weight = 400, .family = FAM_UI}, .clean_links = true};
        o.text = dark ? 0xFFEDF1F5 : 0xFF17202C; // as the reader has them
        o.link = dark ? 0xFF7FB2EE : 0xFF1C5C9E;
        o.quote = dark ? 0xFFA6AFB9 : 0xFF6F7680;
        o.sheet = dark ? 0xFF263445 : 0xFFFFFFFF;
        o.select = with_alpha(o.link, 0.28f);
        o.find = 0x73FFCB2E;
        double t0 = now_s();
        bool text = str_ends(name, ".txt");
        Page *d = text ? page_text(b.p ? b.p : "", b.n, str_ends(name, ".flowed.txt"), &o) : page_html(b.p ? b.p : "", b.n, &o);
        double t1 = now_s();
        if (unfold && page_has_quote(d)) page_toggle_quote(d);
        page_layout(d, width, zoom);
        double t2 = now_s();
        char path[2048];
        float h = page_layout(d, width, zoom), w = page_width(d);
        int found = find ? page_find(d, find) : -1;
        if (find) page_find_goto(d, 0, NULL);
        if (copy) {
            Buf got = {0};
            page_select_all(d);
            page_selection_html(d, &got);
            fwrite(got.p ? got.p : "", 1, got.n, stdout);
            buf_free(&got);
            page_free(d);
            buf_free(&b);
            continue;
        }
        if (drags) {
            FILE *f = fopen(drags, "r");
            float q[4];
            char word[500];
            printf("[");
            for (int k = 0; f && fscanf(f, "%f %f %f %f %499[^\n]", &q[0], &q[1], &q[2], &q[3], word) == 5; k++) {
                Buf got = {0};
                page_select_start(d, q[0], q[1], 1);
                page_select_to(d, q[2], q[3]);
                page_selection_text(d, &got);
                printf("%s{\"found\":%d,\"got\":", k ? ",\n" : "", page_find(d, word));
                out = stdout;
                quoted(got.p ? got.p : "", (int)MIN(got.n, 100000));
                printf("}");
                buf_free(&got);
            }
            puts("]");
            if (f) fclose(f);
            page_free(d);
            buf_free(&b);
            continue;
        }
        snprintf(path, sizeof path, "%s/%s-%d-%s.json", dir, name, (int)width, mode);
        out = fopen(path, "w");
        if (!out) die("cannot write %s", path);
        number_nodes(&d->tree);
        Buf all = {0};
        page_plain(d, &all);
        fprintf(out, "{\"w\":%.1f,\"h\":%.1f,\"parse\":%.2f,\"layout\":%.2f,\"designed\":%s,\"quote\":%s,\"folded\":%s,\"trackers\":%d,\"blocked\":%d,\"found\":%d,\"plain\":", (double)w, (double)h, (t1 - t0) * 1e3,
                (t2 - t1) * 1e3, d->designed ? "true" : "false", page_has_quote(d) ? "true" : "false", d->folded ? "true" : "false", page_trackers(d), page_blocked_images(d), found);
        quoted(all.p ? all.p : "", (int)MIN(all.n, 400000));
        buf_free(&all);
        static const char *const lists[] = {"words", "images", "boxes"};
        for (int k = 0; k < 3; k++) {
            fprintf(out, ",\n\"%s\":[\n", lists[k]);
            comma = false;
            if (d->root) walk(d->root, 0, 0, k);
            fputs("]", out);
        }
        fputs(",\n\"links\":[\n", out);
        comma = false;
        DocHit hit;
        for (int k = 0; k < 2000 && page_link(d, k, &hit); k++) {
            item();
            fputs("{\"href\":", out); quoted(hit.href ? hit.href : "", hit.href ? (int)strlen(hit.href) : 0);
            fputs(",\"text\":", out); quoted(hit.text ? hit.text : "", hit.text ? (int)strlen(hit.text) : 0);
            fprintf(out, ",\"deceptive\":%s,\"r\":[%.1f,%.1f,%.1f,%.1f]}", hit.deceptive ? "true" : "false", (double)hit.r.x, (double)hit.r.y, (double)hit.r.w, (double)hit.r.h);
        }
        fputs("]}\n", out);
        fclose(out);

        float pad = 16, ph = MIN(h + 2 * pad, 5000), pw = w + 2 * pad;
        int iw = (int)(pw * scale), ih = (int)(ph * scale);
        u32 *px = xcalloc((size_t)iw * (size_t)ih, 4);
        DrawList *dl = dl_new();
        Target *t = target_new();
        IRect dmg[8];
        dl_begin(dl, pw, ph, scale);
        dl_rect(dl, rect(0, 0, pw, ph), o.sheet, 0);
        page_draw(d, dl, pad, pad, rect(0, 0, pw, ph));
        dl_render(dl, t, px, iw, ih, iw, dmg, 8);
        snprintf(path, sizeof path, "%s/%s-%d-%s.png", dir, name, (int)width, mode);
        png_write(path, px, iw, ih, iw);
        page_free(d);
        dl_free(dl);
        target_free(t);
        free(px);
        buf_free(&b);
    }
    fprintf(stderr, "fonts: %s | %s | %s\n", font_describe(FAM_UI), font_describe(FAM_MONO), font_describe(FAM_SERIF));
    render_shutdown();
}
