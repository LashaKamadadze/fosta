// Between jmap_ops.c and jmap_send.c.
#pragma once
#include "mail/jmap.h"
extern atomic_int jmap_busy;        // 15 minutes that a server may say that it is busy, before an order is given up
bool jmap_once_more(Acc *a, Rec *r); // it said so again: is it to be tried once more?
void jmap_late_seen(Acc *a, const Mail *m); // so the server has this letter now
void jmap_late_gone(Acc *a);
Net jmap_bring_unmark(Acc *a);
void jmap_over_forget(Acc *a);
void jmap_step_aside(Rec *r, double seconds); // it waits so long, in this run, and the others go first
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
void jmap_litter_tried(Acc *a, const char *id, const char *letter); // the same, and it was a try of this letter (Draft.letter)
bool jmap_litter_of(const Acc *a, const char *id, const char *letter);
void jmap_litter_whole(Acc *a, const char *id); // the same for one that is no draft any more, as the server has taken it for sent, and that certainly went to nobody
bool jmap_litter_is_whole(const Acc *a, const char *id);
void jmap_litter_gone(Acc *a, const char *id);
Net jmap_sure(Acc *a);                        // the same before anything is changed: over the connection that this will go over (never while an order is under way: it may end them)
Net jmap_whose(Acc *a);                       // before anything is done after a connection: do the ids here still mean the same letters? If not, they are forgotten (542)
void jmap_names_forget(Acc *a);               // all that names something on the server by its id: refs, litter, submissions
void jmap_held_forget(Acc *a);
void jmap_finished_keep(const Acc *a, const Rec *r); // the finished message of a letter that has just been ordered, and its files that are only in memory: to the disk, by a thread of its own
void jmap_finished_drop(const char *key);     // not needed any more, written or not
void jmap_finished_end(void);                 // waits for that thread
bool jmap_finished_sure(const Acc *a, const Rec *r); // the finished message of this letter, with the parts for all whom it goes to, lies on the disk for certain; or it has none that lies beside it
bool jmap_finished_there(bool all, int temp); // it has everything of that letter on the disk; or all is kept, by whomever
void jmap_ops_elsewhere(Acc *a);              // the ops that were made for another store: letters go on as new ones, the rest is not done, and the person is told
static inline void jmap_file_ours(const Acc *a, OutFile *f) { memcpy(f->store, a->whose_is, sizeof f->store); } // its name has just come from the server
bool jmap_files_before(Acc *a, Rec *r);       // files that are only with the server of before; true: there were some
bool jmap_letter_elsewhere(Acc *a, Rec *r);   // for one letter or draft, which is in the queue. False: it is over, and r is gone
void jmap_litter_adopt(Acc *a);
bool jmap_digits(const char *name); // Stalwart 0.15 refuses "mailboxIds/7" and "keywords/2024": such a name goes only with the whole property
void jmap_post_made(Acc *a, const char *kind, int temp, const char *jid);
void jmap_post_sent(Acc *a, int temp, Sent how, const char *why);
void jmap_post_unsent(Acc *a, Rec *r, Sent how, const char *why); // and the order is over
void jmap_post_partly(Acc *a, int temp, Sent how, const char *why, bool partly, const char *jid); // partly: To and Cc have it for certain; jid: that one, in Sent, or NULL if it is known already
void jmap_post_begun(Acc *a, int temp);                 // tells the model so
void jmap_part_failed(Acc *a, Rec *of, const Strs *jids, const char *why); // these letters of it are refused, and told; it goes on without them, and has others left
void jmap_op_without(Acc *a, Rec *of, const char *jid, const char *why); // this letter is taken out of an order that has not come to it: why, for the person, or NULL. The order may be over with that
void jmap_submitting(Acc *a, bool on);                  // a letter is on the wire: a program that ends waits for that
bool jmap_begun(const Rec *r);                          // one of its parts has gone, or may have: there is no way back
void jmap_set_error_text(const Json *e, char out[ERR_TEXT]);
const Json *jmap_stored(Acc *a, Arena *arena, Type t, const char *id); // an object as the server last told it
typedef enum { OTHERS_NONE, OTHERS_NOT, OTHERS_GIVEN } Others;
Others jmap_others_read(Acc *a, const char *jid);       // where the server has nothing but an error for this letter, or no word: does it give another one, as it should? OTHERS_NONE: no other is known
Net jmap_box_resolve(Acc *a, const char *ref, char **jid, char why[ERR_TEXT]); // NET_REFUSED: there is none, and why
Net jmap_run_draft(Acc *a, Rec *r);
Net jmap_run_withdraw(Acc *a, Rec *r);
bool jmap_withdrawn(Acc *a, const Rec *r);              // has the interface said meanwhile that this draft must not go out, or taken this letter back?
Net jmap_run_send(Acc *a, Rec *r);
Net jmap_run_filed(Acc *a, Rec *r);
Net jmap_run_unsend(Acc *a, Rec *r);
// jmap_bring.c: letters that come from another account
void jmap_bring_free(Bring *b);
void jmap_bring_told(Acc *a, Rec *r, Arrived *x);       // what the other account has said
Net jmap_bring_run(Acc *a);                              // for some seconds at most; nothing else is held up by it
double jmap_bring_next(const Acc *a);                    // when it wants to go on, monotonic
bool jmap_behind_bring(Acc *a, const Rec *r);            // names a letter that is still to come, or deletes the mailbox into which one comes
void jmap_bring_read(Acc *a, HttpClient *h, u64 gen, u64 uid, const char *jid, const char *json); // on a thread of the other account
void jmap_bring_say(u64 gen, u64 uid, Brought how, const char *why); // from any thread
// Which mailboxes letters are leaving for another account: they are not deleted before those have gone
void jmap_leaving_add(const Acc *to, const Rec *r);
void jmap_leaving_end(int to, u64 key);                  // key 0: all that were to go there
bool jmap_leaving(int from, const char *box);            // box NULL: any
bool jmap_goes_soon(Acc *a, const char *id);    // on its way into another account, or to be deleted, also by an order that the worker has not taken yet
void jmap_leaving_named(int to, u64 key, const char *jid); // "#17" has its id by now
void jmap_leaving_handed(int to, u64 key);               // jmap_leaving_end does nothing for this one: its end is that the old account has the order to delete it
Net jmap_held_touch(Acc *a);                             // moved or deleted while it waits to be sent: then it is not sent
