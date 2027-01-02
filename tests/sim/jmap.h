// What person.c may see of the server
#pragma once
#include "sim.h"
typedef struct { int id, thread; u32 boxes; char **kw; int n_kw; i64 received; Bytes raw; u64 made, changed; bool gone, late; u64 went; i64 born; } Mail; // late: made when whoever asked for it had gone
typedef struct { int id, mail; char *from, **to; int n_to; i64 at, send_at; bool canceled, sent, gone; char *refused; } Sub; // refused: the answer for all of them
typedef struct { int id; Bytes data; i64 at; } Blob;
typedef struct { char *to; Bytes raw; i64 at; int sub, mail; } Parted; // a letter that has left the server, to one person
typedef struct { char *name, *role; } Mbox;
typedef struct { int kind, id; char *json; u64 made, changed, went; bool gone; i64 born; } Thing; // a contact, an event, an address book or a calendar (things.h). json: as it is given out, without its id
typedef struct { u64 seq; i64 at; } SeqAt;
struct Server {
    int style;                  // 0: as Stalwart 0.15 answers, 1: as 1.3
    u64 seq;                    // one number for all changes, as Stalwart has it
    u64 at[8];                  // of the last change of each type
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
    bool keeps;                 // contacts and calendars as well: only then are the following of use
    struct { Thing *v; int n, cap; } things;
    struct { SeqAt *v; int n, cap; } times; // of their changes
    int alters;                 // what it makes of a card that it is given, see ALTERS_
    bool one_uid, no_uid;       // it refuses a second one of the same uid; it cannot look for a uid
    i64 remembers;              // what has changed it can say for so long; 0: always
};
enum { ALTERS_KIND = 1, ALTERS_PRODID = 2, ALTERS_UPDATED = 4 }; // it writes down what kind of card it is; it drops which program has made it; it says when it was changed last
enum { S_BOX, S_MAIL, S_THREAD, S_SUB, S_CALENDAR, S_EVENT, S_BOOK, S_CARD };
void server_things(Server *s);                           // it keeps contacts and calendars from now on
Thing *thing_new(Server *s, int kind, const char *json); // by somebody at another computer, this and the next two
void thing_patch(Server *s, Thing *t, const char *patch);
void thing_end(Server *s, Thing *t);
const struct J *thing_read(const Thing *t);              // until js_reset
void things_gone(const Server *s, const Thing *t);       // person.c: the program has had this one deleted
void things_written(const Server *s, const Thing *t, const struct J *old); // and made it, or changed it
void things_other(bool now);                             // it is the other computer's turn. now: in the middle of a request of ours
char *mail_header(const Bytes *raw, const char *name); // malloc'd, as it stands there, unfolded; or NULL
void mail_words(const Bytes *raw, Buf *out);            // all of its text, whatever the part: what a person could read who has it
void person_delivered(const Parted *g);
int person_sends(int mail);                              // it is asked to send that one: a number for the letter and for whom; 0 nobody's
void person_answered(int sends);                        // and the program has the whole answer
void person_twice(int mail, double seconds);            // a draft is made a second time, and the first had been there for so long
bool mail_has(const Mail *m, const char *keyword);
void moves_gone(const Mail *m);                          // person.c: this one is destroyed
void server_letter(bool far, const void *raw, size_t n, int box); // lies there, from somebody else
