// What may be true of one secret after all that happened to it. Written from what the calls promise (src/sys/sys.h), not from how they do it: slow, simple, and it knows
// nothing of files, keyrings or numbers.
#pragma once
#include "base/base.h"

enum { NOTHING = 0, VALUES = 8 }; // what it can be: nothing at all, or one of the values 1 to 7
typedef u32 May; // the set of them, one bit each
#define IS_(v) (1u << (v))
typedef enum { OP_READ, OP_SAVE, OP_DELETE, OP_MOVE, OP_ANEW, OP_WITHOUT, OP_MAKE, OPS } Op;
// said: what the call answered. not at all (killed), no, yes; for OP_ANEW and OP_WITHOUT yes only if something was begun anew. value: what was given to it, got: what it gave (NOTHING: "certainly not
// there" for OP_READ); told: it has answered OP_READ with "cannot be told"
typedef struct { Op op; int value, got; bool killed, yes, untold; } Said;

// The set after one call that had it for itself; 0: that answer cannot be right
static May after_one(May may, const Said *s) {
    switch (s->op) {
    case OP_READ: return s->killed || s->untold ? may : may & IS_(s->got) ? IS_(s->got) : 0;
    case OP_SAVE: return s->yes ? IS_(s->value) : may | IS_(s->value);
    case OP_DELETE: return s->yes ? IS_(NOTHING) : may | IS_(NOTHING);
    case OP_MOVE: return may;
    case OP_ANEW: case OP_WITHOUT: return s->yes ? may | IS_(NOTHING) : s->killed ? may | IS_(NOTHING) : may; // the person has given it up
    case OP_MAKE:
        if (!s->yes) return may & IS_(NOTHING) ? may | IS_(s->value) : may; // it may have made one, but only where there was none
        if (may & IS_(s->got) & ~IS_(NOTHING)) return IS_(s->got);          // the one that was there
        return may & IS_(NOTHING) && s->got == s->value ? IS_(s->value) : 0; // or its own
    case OPS: break;
    }
    return 0;
}
// Two at the same time: as if one had come after the other, in one of the two orders
static May after_two(May may, const Said *a, const Said *b) {
    const May ab = after_one(may, a), ba = after_one(may, b);
    return (ab ? after_one(ab, b) : 0) | (ba ? after_one(ba, a) : 0);
}
