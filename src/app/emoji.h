// Emoji: our table of them, search, and the picker.
#pragma once
#include "ui/ui.h"

typedef struct { const char *s, *name, *words; u8 n, name_n, tone, group; u16 words_n; } Emoji; // s, name and words are not terminated
int emoji_count(void);
const Emoji *emoji_at(int i);
const char *emoji_name(int i, int *n);                 // in the language of the interface; not terminated
const char *emoji_group(int g, int *first, int *n);
int emoji_search(const char *words, int *out, int max); // best first
int emoji_exact(const char *shortname);                // "red_heart", "+1"; -1 if there is none
const char *emoji_short(int i);                        // what to type for it between two colons; "" if nothing means this one
void emoji_with_tone(const Emoji *e, int tone, char out[64]); // tone 0: none, 1..5
void emoji_used(int i);
int emoji_recent(int *out, int max);
int emoji_tone(void);
void emoji_set_tone(int tone);
void emoji_open(UI *ui, Id id, Rect anchor);
bool emoji_picker(UI *ui, Id id, char out[64], bool *more); // every frame; true once with what was chosen; more: shift was held, stay open
