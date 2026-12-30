// Outlines straight from font files, for SVG and PDF: TrueType, CFF and Type 1,
// from memory or from the system. Safe to use from any thread.
#pragma once
#include "draw/image_path.h"

typedef struct OFont OFont;
OFont *ofont_open(const u8 *p, size_t n); // the bytes must stay; NULL if it cannot be read
void ofont_free(OFont *f);
int ofont_glyphs(const OFont *f);
bool ofont_outline(const OFont *f, int glyph, Path *out); // y up, the em is 1
double ofont_advance(const OFont *f, int glyph);          // in ems; negative if the font does not say
int ofont_by_cp(const OFont *f, u32 cp);                  // 0 when missing
int ofont_by_name(const OFont *f, const char *name, int n); // -1 when missing
int ofont_by_code(const OFont *f, int code);              // the font's own encoding; -1 when missing
int ofont_by_cid(const OFont *f, int cid);                // through the charset of a CID font
bool ofont_is_cid(const OFont *f);
bool ofont_has_names(const OFont *f);                     // CFF or Type 1: glyphs are found by name
bool ofont_symbolic_cmap(const OFont *f);                 // TrueType with a (3,0) table

typedef enum { GENERIC_SANS, GENERIC_SERIF, GENERIC_MONO, GENERIC_SYMBOL } Generic;
// The system's font of that name ("Helvetica-Bold", "Arial,Italic"), or one that can stand in for it. Never freed.
const OFont *ofont_system(const char *name, Generic generic, int weight, bool italic);
void ofont_box_init(void); // finds and maps every one of them, so that no file is opened later: for a box, before its lock-down (sys/box.h)
const OFont *ofont_with(u32 cp, bool serif, int weight); // any font on the system that has this character

// ── Where fonts are ─────────────────────────────────────────────
// Calls dir for each directory that the settings of fontconfig name (FONTCONFIG_FILE and FONTCONFIG_PATH count;
// the same one may come twice), and conf, if given, for each of these files and directories read, the first first.
void font_dirs(void (*dir)(const char *path, void *user), void (*conf)(const char *path, void *user), void *user);
void font_conf(char *out, size_t n); // the first of these files

// ── Names and encodings ─────────────────────────────────────────
typedef enum { ENC_STANDARD, ENC_WIN, ENC_MAC, ENC_SYMBOL, ENC_DINGBATS } Encoding;
u32 encoding_cp(Encoding e, int code);        // 0 when empty
u32 glyph_name_cp(const char *s, int n);      // 0 when unknown
const char *glyph_cp_name(u32 cp, int *n);    // NULL when it has none
const char *standard_name(int code, int *n);  // in Adobe's standard encoding
const char *cff_string(int sid, int *n);      // the 391 every CFF font knows
