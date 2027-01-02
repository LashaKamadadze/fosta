// What person.c may see of the server
#pragma once
#include "sim.h"
typedef struct { int id, thread; u32 boxes; char **kw; int n_kw; i64 received; Bytes raw; u64 made, changed; bool gone, late; u64 went; i64 born; } Mail; // late: made when whoever asked for it had gone
typedef struct { int id, mail; char *from, **to; int n_to; i64 at, send_at; bool canceled, sent, gone; char *refused; } Sub; // refused: the answer for all of them
typedef struct { int id; Bytes data; i64 at; } Blob;
typedef struct { char *to; Bytes raw; i64 at; int sub, mail; } Parted; // a letter that has left the server, to one person
typedef struct { char *name, *role; } Mbox;
struct Server {
    int style;                  // 0: as Stalwart 0.15 answers, 1: as 1.3
    u64 seq;                    // one number for all changes, as Stalwart has it
    u64 at[4];                  // of the last change of each type
    struct { Mail *v; int n, cap; } mails;
    struct { Sub *v; int n, cap; } subs;
    struct { Blob *v; int n, cap; } blobs;
    struct { Parted *v; int n, cap; } out;
    struct { Mbox *v; int n, cap; } boxes;
    int threads;
    i64 forgets;                // an upload that no letter has taken is forgotten after so long; 0: never
    i64 looked;                 // when the program asked last what letters there are
    double stubborn;            // so often an order to delete letters is answered with an error of that method, while there is trouble
    int refusals;               // so many of them
    bool kept_one;              // it was asked to delete or to move letters, and answered with an error of that method
    bool chunks;                // answers come in pieces with their lengths, as through some proxies
    bool line_ends;             // a letter that is taken in gets an empty line more after its head, and at the end (James)
    double cranky;              // so often one method of a request fails by itself
    bool shared;                // of W->far: it is no server of its own, but what somebody shares with ana, in her session
    i64 full;                   // it takes no letters until then
    int full_said;              // so often it has said so
    bool alone;                 // whoever asked for what is being done has gone
};
enum { S_BOX, S_MAIL, S_THREAD, S_SUB };
char *mail_header(const Bytes *raw, const char *name); // malloc'd, as it stands there, unfolded; or NULL
void mail_words(const Bytes *raw, Buf *out);            // all of its text, whatever the part: what a person could read who has it
void person_delivered(const Parted *g);
int person_sends(int mail);                              // it is asked to send that one: a number for the letter and for whom; 0 nobody's
void person_answered(int sends);                        // and the program has the whole answer
void person_twice(int mail, double seconds);            // a draft is made a second time, and the first had been there for so long
bool mail_has(const Mail *m, const char *keyword);
void moves_gone(const Mail *m);                          // person.c: this one is destroyed
void server_letter(bool far, const void *raw, size_t n, int box); // lies there, from somebody else
