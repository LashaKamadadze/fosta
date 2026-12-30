// Inside src/font: font files, outlines and shaping. Not for others.
#pragma once
#include "font/font.h"
#include "font/uni.h"

// ── Reading big-endian tables, always inside their bounds ───────
typedef struct { const u8 *p; u32 n; } Tab;
static inline u8 t8(Tab t, u32 o) { return o < t.n ? t.p[o] : 0; }
static inline u16 t16(Tab t, u32 o) { return t.n >= 2 && o <= t.n - 2 ? (u16)(t.p[o] << 8 | t.p[o + 1]) : 0; }
static inline i16 ts16(Tab t, u32 o) { return (i16)t16(t, o); }
static inline u32 t32(Tab t, u32 o) { return t.n >= 4 && o <= t.n - 4 ? (u32)t.p[o] << 24 | (u32)t.p[o + 1] << 16 | (u32)t.p[o + 2] << 8 | t.p[o + 3] : 0; }
static inline float tf2(Tab t, u32 o) { return (float)ts16(t, o) / 16384; }
static inline Tab tsub(Tab t, u32 o) { return o < t.n ? (Tab){t.p + o, t.n - o} : (Tab){0}; }
static inline Tab toff16(Tab t, u32 at) { u32 o = t16(t, at); return o ? tsub(t, o) : (Tab){0}; } // an offset of 0 is nothing
static inline Tab toff32(Tab t, u32 at) { u32 o = t32(t, at); return o ? tsub(t, o) : (Tab){0}; }

typedef struct { u32 count, off_size, offsets, data; } CffIndex;

enum { MAX_AXES = 16 };
typedef struct { // a place on the axes of a variable font
    int n;             // 0: the default place, nothing varies
    float at[MAX_AXES];
} Coord;

// What the grid fitting knows about a face at one weight, in font units
typedef struct { bool looked; u8 n; float flat[8], round[8]; } Zones;

struct Face {
    const struct FaceInfo *info;
    float opsz;        // optical size to set, if the font has that axis
    Map map;
    bool ok, var, is_cff2;
    Tab cmap, glyf, loca, hmtx, hvar, gpos, gsub, gdef, kern, cff, gvar, avar, fvar, cblc, cbdt;
    u32 cmap_sub, cmap_uvs;
    int cmap_format;
    bool symbol;
    int units, nglyphs, nhm, loca_long;
    float ascent, descent;
    int naxes, wght_axis, opsz_axis;
    CffIndex charstrings, gsubrs, fdarray;
    u32 fdselect;
    Tab vstore;        // CFF2's variations
    float cff_scale;
    u16 ascii[128];    // glyphs, found once
    struct Plan *plans;
    struct { u16 weight; Coord c; Zones z; } inst[4];
    int ninst, last_inst;
};

// ── find.c ──────────────────────────────────────────────────────
typedef struct FaceInfo { // as it is in the index file; a multiple of 4 bytes
    u32 path, family;  // offsets into the strings
    u32 index;         // in a collection
    u16 weight;
    u8 width;          // 5 is normal
    u8 italic, variable, color; // variable: has a weight axis
    u8 pages[0x200 / 8]; // which 256 code points it has something of
} FaceInfo;
const char *info_str(u32 off);
int find_font(const char *family); // for tests: its number, or -1
const char *find_path(int font);
int find_reload(void);             // reads the index again; the number of faces
Face *style_face(TextStyle st);
Face *emoji_face(void);
// A face that has this character. han: 0, or the script that tells which kind of Han
Face *fallback_face(u32 cp, TextStyle st, int han);

// ── face.c ──────────────────────────────────────────────────────
Tab find_table(Tab file, u32 off, const char *tag);
Face *face_from(Map m, u32 index); // NULL when broken; else the face owns the map
int face_glyph(Face *f, u32 cp);
int face_variant(Face *f, u32 cp, u32 selector);   // 0: none, -1: the usual glyph
const Coord *face_coord(Face *f, int weight);
Zones *face_zones(Face *f, int weight);
float face_advance(Face *f, int glyph, int weight); // font units
float store_delta(Tab store, const Coord *c, u32 outer, u32 inner);
void store_scalars(Tab store, const Coord *c, u32 outer, float *out, int max, int *n);
CffIndex cff_index(Tab c, u32 at, u32 *end, bool cff2);
Tab cff_item(Tab c, CffIndex ix, u32 i);
int cff_dict(Tab d, int want, double *out, int max);

// ── outline.c ───────────────────────────────────────────────────
typedef struct { float x, y; u8 on; } Pt; // on: 1 on the curve, 0 quadratic control, 2 cubic control
typedef struct { Vec(Pt) pts; Vec(int) ends; } Outline;
void face_outline(Face *f, int glyph, int weight, Outline *o, float *adv); // font units, y up
void outline_free(Outline *o);

// ── fit.c ───────────────────────────────────────────────────────
void outline_fit(Face *f, int weight, Outline *o, float scale); // moves points up and down onto the pixel grid

// ── raster.c ────────────────────────────────────────────────────
void glyphs_gc(void); // once per frame
void glyphs_drop(void); // all of them

// ── layout.c: GSUB and GPOS ─────────────────────────────────────
typedef struct {
    u32 cp;
    u16 glyph;
    u8 gclass;         // GDEF: 1 base, 2 ligature, 3 mark; 0 unknown
    u8 attach_class;
    u32 mask;          // the features that apply here
    int byte;          // the cluster
    u8 ccc, cat, pos, syl, join;
    u8 lig_id, lig_comp, lig_n; // which ligature a mark belongs to, and where in it
    bool subst, ligated, multiplied, ignorable, hidden; // hidden: ignorable, but substitutions do see it
    i16 attach;        // relative index of what it hangs on
    u8 attach_kind;    // 1 mark, 2 cursive
    float adv, dx, dy;
} Item;
typedef struct { // the glyphs while they are shaped
    Vec(Item) it;
    bool rtl;
    int lig_ids;
    int ops, most; // steps left, and the number of glyphs it may grow to: hostile fonts must come to an end
} Shape;

enum { MAX_STAGES = 24 };
typedef struct { // one lookup of a plan
    u16 lookup;
    bool zwnj, zwj;    // these are looked past by themselves
    bool per_syl, dug;
    u32 mask;
    u64 dig[3];        // which glyphs it may start at, roughly
} PlanLookup;
typedef struct Plan {
    struct Plan *next;
    int script, weight;
    bool rtl, tabular, tracked;
    Vec(PlanLookup) sub, pos;
    int stage_end[MAX_STAGES], nstages; // in sub
    u32 has;           // the features found, by bit
    bool kern_table, pos_marks, old_spec, zero_marks, indic;
    Coord coord;
    int dig_work;      // steps left for finding out where lookups may start
} Plan;
typedef struct { char tag[5]; u32 mask; u8 stage; u8 flags; } Feature; // flags: FF_*
enum { FF_MANUAL_ZWNJ = 1, FF_MANUAL_ZWJ = 2, FF_POS = 4, FF_SYL = 8 };
void plan_build(Face *f, Plan *p, const Feature *feat, int n);
void layout_sub(Face *f, Plan *p, Shape *s, int stage);
void layout_pos(Face *f, Plan *p, Shape *s);
bool layout_would(Face *f, Plan *p, u32 mask, const u16 *glyphs, int n); // would a substitution happen?
bool layout_knows(Face *f, int script);
void layout_forget(void); // a font went away
void layout_props(Face *f, Item *it); // class and marks of its glyph, from GDEF

// ── indic.c ─────────────────────────────────────────────────────
bool indic_is(int script);
int indic_features(int script, Feature *out);
void indic_shape(Face *f, Plan *p, Shape *s); // substitutions, and the order of the parts

// ── shape.c ─────────────────────────────────────────────────────
// Shapes n characters of one font, script and direction; the result is in
// the order it is drawn, in font units.
void shape_run(Face *f, TextStyle st, int script, bool rtl, const u32 *cp, const int *byte, int n, int join_before, int join_after, Shape *out);
void face_free(Face *f);
