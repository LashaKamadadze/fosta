// An encrypted letter with somebody in Bcc leaves as several finished messages: one for To and Cc, which is the one that lies in
// Sent, and one for each hidden person, so that nothing in any of them tells that there was anybody else. For the person, the
// outbox and the disk they are one: this is how they lie together in one string. An ordinary finished message is itself
#pragma once
#include "base/base.h"

typedef struct { const char *msg; size_t n; const char *to; int to_n; bool done; } Piece; // to: "a@x.ge b@x.ge", for part_to; empty: whoever the letter names. done: whoever this one is for has it, or never will: it is not sent again
void part_put(Buf *out, const char *const *to, int n_to, bool done, const char *msg, size_t n); // appends one; the first is that for To and Cc
void part_again(Buf *out, const Piece *p, bool done); // the same once more, with another mark
bool parts_many(const char *s);          // is it several?
bool part_at(const char *s, int i, Piece *out); // false: there is none, or it is damaged. An ordinary one is part 0
int parts_count(const char *s);          // 0: damaged
typedef struct { const char *at, *end; } PartWalk; // {0} to begin with
bool parts_next(const char *s, PartWalk *w, Piece *out); // one after the other: part_at measures the whole string each time. At the end at == end, or it is damaged
char *part_to(const Piece *p, int i);     // malloc'd; NULL: no more
