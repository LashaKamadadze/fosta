// uses: base/base.c base/loop.c draw/*.c font/*.c html/*.c sys/box.c sys/box_lock.c
// A letter that is laid out anew while somebody is in it: folded, zoomed, another width or theme, pictures that arrive.
// Whatever was held before (a selection, a hit, the number of a link) has to be harmless afterwards, asked in any order.
// Every other letter has both sides of its box in this process, where the sanitizers see what is wrong.
//   test_doc_again [seed [file]]     run it with SAN=1
#include "draw/draw.h"
#include "font/font.h"
#include "html/html.h"
#include "box_here.h"
#include <dirent.h>

static u64 state;
static u32 dice(u32 n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return (u32)(state >> 33) % n; }
static Image *pics[4];
static int stage; // how many of the pictures have come
static const Image *picture(const char *url, bool *pending, bool *blocked, void *user) {
    (void)user;
    u32 k = (u32)(hash_str(url) % 6);
    if (k == 5) { *blocked = true; return NULL; }
    if (k == 4) return NULL;
    if ((int)k >= stage) { *pending = true; return NULL; }
    return pics[k];
}
static int frame_of(const Image *im, void *user) { (void)user; return (int)dice((u32)im->frames); }
static DocOptions options(void) {
    static const float sizes[] = {13, 15, 19};
    bool dark = dice(2);
    return (DocOptions){.image = picture, .frame = frame_of, .dark = dark, .keep_colors = dark && !dice(3), .text = dark ? 0xFFEDF1F5 : 0xFF17202C, .link = 0xFF1C5C9E, .quote = 0xFF55606E,
                        .sheet = dark ? 0xFF263344 : 0xFFFFFFFF, .select = 0x4400FF00, .find = 0x44FFFF00, .body = {.size = sizes[dice(3)], .weight = 400}, .clean_links = dice(2)};
}
static size_t eyes; // so that every string is read to its end
static void see(const char *s) { if (s) eyes += strlen(s); }
static void hit_seen(const DocHit *h) { see(h->href); see(h->text); see(h->raw_href); see(h->image_src); see(h->alt); }

static void trouble(const char *html, size_t n, bool text, int steps) {
    char *own = xmalloc(n + 1); // the letter goes back to the model: nothing may point into it later
    memcpy(own, html, n);
    own[n] = 0;
    stage = 0;
    static int turn;
    doc_box_test(turn++ & 1 ? NULL : &box_here);
    DocOptions o = options();
    Doc *d = text ? doc_text(own, n, false, &o) : doc_html(own, n, &o);
    memset(own, 'x', n);
    free(own);
    static const char *const words[] = {"", "a", "the", "attic", "\xE1\x83\x90", " ", "e c", "zzzz"};
    DrawList *dl = dl_new();
    float w = 600, zoom = 1, h = 0;
    for (int i = 0; i < steps; i++) {
        float x = (float)dice(900) - 20, y = (float)dice((u32)MAX(h, 1) + 200) - 50;
        DocHit hit;
        Rect r = {0};
        Buf b = {0};
        bool folded;
        switch (dice(24)) {
        case 0: doc_toggle_quote(d); break;
        case 1: o = options(); doc_set_options(d, &o); break;
        case 2: stage = (int)dice(5); doc_images_changed(d); break;
        case 3: w = (float)dice(1200); zoom = (float)(dice(30) + 1) / 10; break;
        case 4: case 5: case 6: case 7: h = doc_layout(d, w, zoom); break;
        case 8: doc_select_start(d, x, y, (int)dice(4)); break;
        case 9: case 10: doc_select_to(d, x, y); break;
        case 11: doc_select_all(d); break;
        case 12: doc_selection_text(d, &b); break;
        case 13: doc_selection_html(d, &b); break;
        case 14: doc_plain(d, &b); break;
        case 15: doc_find(d, words[dice(COUNT(words))]); break;
        case 16: doc_find_goto(d, (int)dice(9) - 1, &r); break;
        case 17: if (doc_hit(d, x, y, &hit)) hit_seen(&hit); break;
        case 18: case 19:
            for (int k = 0; k < 40 && doc_link_place(d, k, &r); k++) {
                if (doc_link(d, k, &hit)) { if (!hit.href || !hit.text) die("a link without an address or words"); hit_seen(&hit); }
                if (!dice(12)) doc_toggle_quote(d); // as the button between them did
            }
            break;
        case 20: doc_quote_button(d, &folded, &r); doc_width(d); doc_blocked_images(d); break;
        case 21: doc_deceptive(d, &hit); hit_seen(&hit); break;
        default:
            dl_begin(dl, 800, 600, 1);
            doc_draw(d, dl, 0, -y, rect(0, 0, 800, 600));
        }
        see(b.p);
        buf_free(&b);
    }
    if (doc_lost(d)) die("the box of a letter was lost");
    dl_free(dl);
    doc_free(d);
}

int main(int argc, char **argv) {
    static const char *const mean[] = {
        "<p>Hello <img src=http://a/1.png alt='a long alternative text'> world <img src=http://a/2.gif alt=x> and <a href=http://x.test>a link <img src=http://b/3.png alt=in></a></p>"
        "<div class=gmail_quote>On Monday Ana wrote:<blockquote class=gmail_quote>the attic <a href=http://y.test/a>one</a> <a href=http://y.test/b>two</a><img src=cid:4 alt=there></blockquote></div>",
        "<style>@media (max-width:500px){.a{display:none}.b{display:block!important}}</style><p class=a>the words <a href=http://q.test>wide</a></p><p class=b style=display:none>narrow <img src=http://c/5.png alt='the narrow one'></p>",
        "<table><tr><td background=http://a/6.png>e c<td><img src=http://a/7.png alt=the><td><select><option>one<option selected>the attic</select></table>",
        "<div style='background:linear-gradient(#fff,#000)'>the <span style='text-transform:uppercase'>stra\xC3\x9F" "e</span><blockquote>&gt; <a href=//z.test>\xE1\x83\x90\xE1\x83\x91</a></blockquote></div>", "", "<a href=http://only.test></a>"};
    u64 seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 293;
    font_init();
    box_warm();
    for (int i = 0; i < COUNT(pics); i++) {
        int frames = i == 2 ? 3 : 1, pw = 8 << i;
        pics[i] = image_new(pw, 20);
        if (frames > 1) { pics[i]->px = xrealloc(pics[i]->px, (size_t)(pw * 20 * frames) * 4); memset(pics[i]->px, 0x80, (size_t)(pw * 20 * frames) * 4); pics[i]->frames = frames; pics[i]->delay_ms = xcalloc((size_t)frames, sizeof(int)); }
    }
    int letters = 0;
    if (argc > 2) {
        Buf b = {0};
        state = seed;
        if (read_file(argv[2], &b)) trouble(b.p, b.n, str_ends(argv[2], ".txt"), 4000), letters++;
        buf_free(&b);
    } else {
        for (int k = 0; k < COUNT(mean); k++) for (int round = 0; round < 12; round++) { state = seed + (u64)(k * 100 + round) * 7919 + 1; trouble(mean[k], strlen(mean[k]), false, 400); letters++; }
        DIR *d = opendir("tests/html");
        for (struct dirent *e; d && (e = readdir(d));) {
            bool text = str_ends(e->d_name, ".txt");
            char path[400];
            Buf b = {0};
            if ((!text && !str_ends(e->d_name, ".html")) || snprintf(path, sizeof path, "tests/html/%s", e->d_name) < 0 || !read_file(path, &b)) continue;
            state = seed ^ hash_str(e->d_name) ^ 1;
            trouble(b.p, b.n, text, 120);
            letters++;
            buf_free(&b);
        }
        if (d) closedir(d);
    }
    for (int i = 0; i < COUNT(pics); i++) image_free(pics[i]);
    printf("%d letters laid out anew in every way, %zu bytes read\n", letters, eyes);
    return 0;
}
