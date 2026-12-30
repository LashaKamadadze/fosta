// The one font of the simulated computer: as many characters as there are, in five widths, and nothing to see. Those of the host are never
// looked at: with other fonts other files are opened, some steps more or less, and a seed would tell another story on another machine (570)
#include "sim.h"

static void b2(Buf *b, int v) { buf_ch(b, (char)(v >> 8)), buf_ch(b, (char)v); }
static void b4(Buf *b, u32 v) { b2(b, (int)(v >> 16)), b2(b, (int)(v & 0xFFFF)); }
static void zeros(Buf *b, size_t n) { while (b->n < n) buf_ch(b, 0); }
static int width_of(int cp) { return strchr(" !',.:;ijl|()[]I", cp) ? 1 : strchr("frt-\"/", cp) ? 2 : strchr("mwMW@%", cp) ? 5 : cp >= 'A' && cp <= 'Z' ? 4 : 3; } // the glyph
void font_put(void) {
    enum { CMAP, GLYF, HEAD, HHEA, HMTX, LOCA, MAXP, NAME, TABLES, GLYPHS = 6 };
    static const char tags[TABLES][5] = {"cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name"};
    static const int widths[GLYPHS] = {560, 280, 380, 560, 680, 860}; // of 1000
    Buf t[TABLES] = {0}, all = {0};
    b2(&t[CMAP], 0), b2(&t[CMAP], 1), b2(&t[CMAP], 3), b2(&t[CMAP], 10), b4(&t[CMAP], 12); // one table, by Unicode
    b2(&t[CMAP], 13), b2(&t[CMAP], 0), b4(&t[CMAP], 16 + 12 * 96), b4(&t[CMAP], 0), b4(&t[CMAP], 96); // format 13: a range of characters has one glyph
    for (int c = 32; c < 127; c++) b4(&t[CMAP], (u32)c), b4(&t[CMAP], (u32)c), b4(&t[CMAP], (u32)width_of(c));
    b4(&t[CMAP], 0xA0), b4(&t[CMAP], 0x10FFFF), b4(&t[CMAP], 3);
    zeros(&t[GLYF], 4);
    zeros(&t[HEAD], 18), b2(&t[HEAD], 1000), zeros(&t[HEAD], 54);
    zeros(&t[HHEA], 4), b2(&t[HHEA], 960), b2(&t[HHEA], -240), zeros(&t[HHEA], 34), b2(&t[HHEA], GLYPHS);
    for (int i = 0; i < GLYPHS; i++) b2(&t[HMTX], widths[i]), b2(&t[HMTX], 0);
    zeros(&t[LOCA], 2 * (GLYPHS + 1)); // every glyph is empty
    b4(&t[MAXP], 0x10000), b2(&t[MAXP], GLYPHS), zeros(&t[MAXP], 32);
    static const char name[] = "Simulated";
    b2(&t[NAME], 0), b2(&t[NAME], 1), b2(&t[NAME], 18), b2(&t[NAME], 1), b2(&t[NAME], 0), b2(&t[NAME], 0), b2(&t[NAME], 1), b2(&t[NAME], sizeof name - 1), b2(&t[NAME], 0); // the family
    buf_str(&t[NAME], name);
    b4(&all, 0x10000), b2(&all, TABLES), zeros(&all, 12);
    size_t at = 12 + 16 * TABLES;
    for (int i = 0; i < TABLES; i++) buf_str(&all, tags[i]), b4(&all, 0), b4(&all, (u32)at), b4(&all, (u32)t[i].n), at += (t[i].n + 3) & ~(size_t)3;
    for (int i = 0; i < TABLES; i++) { buf_add(&all, t[i].p, t[i].n); zeros(&all, (all.n + 3) & ~(size_t)3); buf_free(&t[i]); }
    disk_put("/usr/share/fonts/simulated.ttf", all.p, all.n, 0444);
    buf_free(&all);
}
