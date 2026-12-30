// The keymap that the compositor sends, and what keys mean. Private to src/wl.
#pragma once
#include "base/base.h"

// What a key gives: a Unicode character, a KEY_* from wl.h, or one of the
// kinds below with something in the low bits. 0: nothing.
typedef u32 Sym;
#define SYM_OTHER  (1u << 31) // modifiers, media keys: a hash of the name
#define SYM_KEYPAD (1u << 30) // added to a character or KEY_*
#define SYM_DEAD   (1u << 29) // the combining mark
#define SYM_LIST   (1u << 28) // several at once: an index
#define SYM_COMPOSE (1u << 27)
#define SYM_VALUE(s) ((s) & 0x1FFFFF)

Sym sym_from_name(const char *s, size_t n);
u32 cp_upper(u32 cp);

typedef struct Keymap Keymap;
Keymap *keymap_parse(const char *text, size_t n); // NULL when it is no keymap
void keymap_free(Keymap *k);
// Codes are XKB's: evdev + 8. mods as the compositor sends them. consumed: the modifiers that chose the level
int keymap_syms(const Keymap *k, u32 code, u32 mods, u32 group, Sym *out, int max, u32 *consumed);
Sym keymap_sym(const Keymap *k, u32 code, u32 mods, u32 group, u32 *consumed); // the first one
u32 keymap_base(const Keymap *k, u32 code, u32 group);  // first level, lower case; 0 unless a character
u32 keymap_latin(const Keymap *k, u32 code, u32 group); // the same, from a layout with Latin letters
int keymap_mods(const Keymap *k, u32 mods); // MOD_*
bool keymap_repeats(const Keymap *k, u32 code);

// Dead keys and the Compose key: by the user's or the system's Compose file, and by our own rules
typedef struct { u32 mark[4]; int n; char seq[16]; bool multi; } ComposeRules;
typedef struct {
    bool busy, file, rules; // in a sequence; which of the two still knows how it goes on
    u32 at;                 // where in the file's tree
    ComposeRules r;
    char held[32];          // what the rules made while the file waits for more
} Compose;
enum { COMPOSE_NONE, COMPOSE_WAIT, COMPOSE_TEXT }; // not concerned; key used up; out holds what to type
int compose_feed(Compose *c, Sym s, char out[32]); // reads the file when it is first needed
void compose_forget(void);
int compose_rules(ComposeRules *c, Sym s, char out[32]); // only for characters, dead keys and SYM_COMPOSE; c zero: over
u32 compose_pair(u32 base, u32 mark); // one character, or 0
