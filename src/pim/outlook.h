// What Outlook writes for itself: winmail.dat ([MS-OXTNEF]) and .msg ([MS-OXMSG] in a compound file, [MS-CFB]). Both hold the same things, items with
// properties, and are read into the same shape here; outlook.c makes an ordinary letter of that. All of it is foreign and runs in the box.
#pragma once
#include "pim/civil.h"
#include "pim/pim.h"

typedef enum { SET_PLAIN, SET_APPOINTMENT, SET_MEETING, SET_COMMON, SET_ADDRESS, SET_OTHER } PropSet; // whose number it is: a named property has one of its set
typedef struct { PropSet set; u32 id; u16 type; const u8 *p; size_t n; } Prop; // the bytes, or of a number those that hold it; little-endian
typedef struct Item Item;
struct Item {
    Vec(Prop) props;
    Vec(Item *) people, files; // both items, too
    Item *inside;              // of a file that is a letter
    int codepage;              // of its 8-bit texts, 0: not said
    bool cut;                  // it had more properties than are kept
};
typedef struct { Arena mem; Vec(Item *) all; size_t room; bool worded, lost; const char *beside; const u8 *whole; size_t whole_n; } Outlook; // lost: something in it was not read, or has no place in a letter: then whoever has the letter needs the file as well. beside: those words. whole: that file, if it is to be put into the letter room: so many bytes may still be copied out of the file. worded: the letter around it has its words already
enum { OUTLOOK_DEEP = 8, OUTLOOK_ITEMS = 2000, OUTLOOK_PROPS = 100000 };

Item *item_new(Outlook *o);                                            // NULL: too many
void item_prop(Item *it, PropSet set, u32 id, u32 type, const void *p, size_t n);
const Prop *item_find(const Item *it, PropSet set, u32 id);            // NULL: it has none
PropSet prop_set(const u8 guid[16]);
bool tnef_read(Outlook *o, const u8 *p, size_t n, Item *it, int depth); // false: it is none. One that is cut off or damaged gives what stands before that, and says so in o->lost
bool cfb_read(Outlook *o, const u8 *p, size_t n, Item *it);

static inline u32 le16(const u8 *p) { return (u32)(p[0] | p[1] << 8); }
static inline u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }
static inline u64 le64(const u8 *p) { return le32(p) | (u64)le32(p + 4) << 32; }

// ── RTF ─────────────────────────────────────────────────────────
bool rtf_unpack(const u8 *p, size_t n, Buf *out, bool *lost);        // PidTagRtfCompressed, [MS-OXRTFCP]
bool rtf_words(const char *p, size_t n, Buf *out, bool *lost);       // as UTF-8; true: it was HTML that was packed into it ([MS-OXRTFEX]), else it is text
