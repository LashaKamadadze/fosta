// Between jmap_ops.c and jmap_send.c.
#pragma once
#include "mail/jmap.h"
extern atomic_int jmap_settle;      // 15 seconds after a send that got no answer: the server may still be at it, so nobody looks before
enum { SHORT_HOLD = 120 }; // seconds up to which a letter waits here and not on the server: that is the time to undo
void jmap_rec_done(Acc *a, Rec *r);                      // frees it
void jmap_rec_failed(Acc *a, Rec *r, const char *why);   // frees it
void jmap_post_done(Acc *a, u64 uid);                    // the interface need not wait for it
void jmap_refs_in(Acc *a, Rec *r);
i64 jmap_settling(const Rec *r); // for so many seconds the server may still be at a letter whose answer never came: "none" is no answer yet, "it is there" is one
void jmap_sub_over(Acc *a, const char *id);              // a submission of ours that nobody asks about any more. Written down with whatever is written next: what came of the letter first
void jmap_sub_forget(Acc *a, const char *id);
bool jmap_taken(Acc *a, int temp);             // the person has it back
bool jmap_wire(Acc *a, int temp, i64 at);     // its sending begins. False: it has been taken back
void jmap_unwire_told(Acc *a, int temp);       // the interface has heard what came of it
void jmap_unwire(Acc *a, int temp);            // it certainly has not gone
void jmap_litter_add(Acc *a, const char *id);  // to be deleted on the server when it can; all of these on the worker
void jmap_litter_gone(Acc *a, const char *id);
Net jmap_whose(Acc *a);                       // before anything is done after a connection: do the ids here still mean the same letters? If not, they are forgotten (542)
void jmap_names_forget(Acc *a);               // all that names something on the server by its id: refs, litter, submissions
void jmap_held_forget(Acc *a);
void jmap_finished_keep(const Acc *a, const Rec *r); // the finished message of a letter that has just been ordered, and its files that are only in memory: to the disk, by a thread of its own
void jmap_finished_drop(const char *key);     // not needed any more, written or not
void jmap_finished_end(void);                 // waits for that thread
void jmap_ops_elsewhere(Acc *a);              // the ops that were made for another store: letters go on as new ones, the rest is not done, and the person is told
bool jmap_letter_elsewhere(Acc *a, Rec *r);   // for one letter or draft, which is in the queue. False: it is over, and r is gone
void jmap_litter_adopt(Acc *a);
bool jmap_digits(const char *name); // Stalwart 0.15 refuses "mailboxIds/7" and "keywords/2024": such a name goes only with the whole property
void jmap_post_made(Acc *a, const char *kind, int temp, const char *jid);
void jmap_post_sent(Acc *a, int temp, Sent how, const char *why);
void jmap_post_partly(Acc *a, int temp, Sent how, const char *why, bool partly, const char *jid); // partly: To and Cc have it for certain; jid: that one, in Sent, or NULL if it is known already
void jmap_post_begun(Acc *a, int temp);                 // tells the model so
void jmap_submitting(Acc *a, bool on);                  // a letter is on the wire: a program that ends waits for that
bool jmap_begun(const Rec *r);                          // one of its parts has gone, or may have: there is no way back
void jmap_set_error_text(const Json *e, char out[ERR_TEXT]);
const Json *jmap_stored(Acc *a, Arena *arena, Type t, const char *id); // an object as the server last told it
bool jmap_is_passing(const char *type);
Net jmap_box_resolve(Acc *a, const char *ref, char **jid, char why[ERR_TEXT]); // NET_REFUSED: there is none, and why
Net jmap_run_draft(Acc *a, Rec *r);
Net jmap_run_withdraw(Acc *a, Rec *r);
bool jmap_withdrawn(Acc *a, const Rec *r);              // has the interface said meanwhile that this draft must not go out?
Net jmap_run_send(Acc *a, Rec *r);
Net jmap_run_filed(Acc *a, Rec *r);
Net jmap_run_unsend(Acc *a, Rec *r);
Net jmap_held_touch(Acc *a);                             // moved or deleted while it waits to be sent: then it is not sent
