// One dictionary in memory; shared by the spell*.c files.
#pragma once
#include "pim/letters.h"
#include "pim/pim.h"

typedef struct { int at, n; } FlagSet;                  // sorted, in Speller.flags
typedef struct { const char *word; u32 flags; i32 next; u32 letters; u16 len; u8 count; bool hidden; } Entry; // flags: a FlagSet; next: the same word with other flags; letters: a bit for each that occurs, count: how many; hidden: made up for words in capitals
typedef struct { bool not; int n; u32 *cp; } CondItem;   // not and empty: any letter
typedef struct { int n; CondItem *item; } Cond;
typedef struct { u16 flag; bool cross, prefix; const char *strip, *add; u16 strip_n, add_n; u32 cont; int cond; i32 next; } Affix; // next: the same letters added
typedef struct { const char *from, *to; bool start, end; } Swap;
typedef struct { char *a, *b; u16 flag_a, flag_b; } Seam; // CHECKCOMPOUNDPATTERN
typedef struct { u16 flag; char repeat; } RuleItem;       // 0, * or ?
typedef struct { int n; RuleItem *item; } CompoundRule;
typedef struct {
    char name[32];
    Arena text;
    enum { FLAG_BYTE, FLAG_UTF8, FLAG_LONG, FLAG_NUMBER } flag_kind;
    char charset[32];
    bool utf8; char bytes[256][4]; // else: what each byte of the files means
    Vec(u16) flags;
    Vec(FlagSet) sets;           // 0 is empty
    Vec(Entry) entries;
    i32 *table; u32 mask;        // word → entry + 1
    Vec(Affix) affixes;
    struct { i32 *table; u32 mask; u64 lengths; int longest; } by_add[2]; // suffixes, prefixes
    Vec(i32) by_flag;            // affixes, ordered by their flag
    Vec(Cond) conds;
    Vec(u32) aliases;            // AF: numbers for flag sets
    Vec(Swap) rep, iconv, oconv;
    Vec(char *) map, breaks;
    Vec(Seam) seams;
    Vec(CompoundRule) rules;
    char *try, *keys;
    u32 ignore[32]; int n_ignore;
    u16 f_need_affix, f_forbidden, f_keep_case, f_no_suggest, f_only_compound, f_circumfix, f_force_upper, f_warn, f_substandard;
    u16 f_compound, f_begin, f_middle, f_end, f_permit, f_forbid, f_root;
    int cpd_min, cpd_max;
    size_t rule_longest;         // of the words that a COMPOUNDRULE may use
    bool full_strip, sharps, complex_prefixes, has_breaks, cpd_dup, cpd_rep, cpd_case, cpd_triple, cpd_simple_triple, cpd_more_suffixes, two_suffixes, no_split;
    u8 slot[0x600];              // the bit of a letter in Entry.letters, the same with and without accents
    u32 scripts;                 // which alphabets its words are written in
} Speller;

Speller *speller_load(const char *aff, const char *dic, const char *name); // NULL if it cannot be read
void speller_free(Speller *s);
bool spell_set_has(const Speller *s, u32 set, u16 flag);          // false for flag 0
bool spell_cond_fits(const Speller *s, int cond, const char *p, size_t n, bool prefix);
i32 speller_find(const Speller *s, const char *w, size_t n); // entry or -1
i32 spell_affix_find(const Speller *s, bool prefix, const char *add, size_t n);
u32 spell_plain(u32 cp);                                   // without its accent
u32 spell_letters_bit(const Speller *s, u32 cp);
u32 spell_script_bit(u32 cp);                                     // of a letter; 0 for signs and digits

bool spell_valid(const char *p, size_t n);                   // UTF-8 without damage

bool speller_check(const Speller *s, const char *w, size_t n);
int speller_judge(const Speller *s, const char *w, size_t n); // may it be offered? 0 no, 1 a word, 2 put together from words
typedef struct { char word[64]; float cost; } Guess;
void speller_suggest(const Speller *s, const char *w, size_t n, Guess *out, int *count, int max);

typedef enum { CASE_LOWER, CASE_FIRST, CASE_ALL, CASE_MIXED, CASE_MIXED_FIRST } Casing;
Casing spell_casing(const char *w, size_t n);
size_t spell_lower(const char *w, size_t n, char *out);  // out holds 2n + 8
size_t spell_title(const char *w, size_t n, char *out);  // the first letter large, the others as they are
size_t spell_upper(const char *w, size_t n, char *out);
