// What the engine keeps on disk. Two things, both encrypted under one random
// key that lives with the secrets:
//
// A Db is a file of key and value pairs, written as a log. Every commit is
// one frame, sealed as a whole: after a crash it is there or it is not, and the
// log goes on after the last whole one. When more than half of the file is
// history, the live part is written anew beside it and takes its place.
//
// Blobs are single files (attachments, message bodies): a cache with a size
// limit in dir_cache(), the least recently used go first; and things that must
// not be lost (files of letters not sent yet) in dir_data().
//
// The key may be there and yet not to be had: the keyring is locked. Then nothing
// on the disk is touched; a Db lives in memory until jmap_db_unlock.
//
// Every function takes NULL for the Db: then nothing is kept. Thread-safe.
//
// Locks. Whoever holds one takes only those that stand below it here, and calls nothing that takes one above. On the same line: never two of them
//   keeping_mu (jmap_ops.c)
//   Acc.mu of one account                                    never those of two accounts at once
//   Cred.mu, HttpClient.mu, web.mu before HttpClient.mu
//   `one` in jmap_db_unlock, then ask_lock (the question for the key), then that of the question itself
//   the pen of a Db: held while the disk is waited for       so never by the interface
//   the lock of a Db: of `local`, or of an account's store   both only in jmap_db_unlock; jmap_db_together keeps it until its end
//   line_run: whoever does what stands in line for the disk  held while the disk is waited for, so never by the interface
//   early_lock (the box of what came before the key)
//   key_lock, blob_lock, key_one, line_mu (what stands in line), note_mu, and that of the loop (loop_post): nothing is taken under these
// By themselves, with nothing else held: reap_mu, end_mu, disk_lock (draft.c), k.lock (compose_keep.c), those of pgp_*.c and secret.c.
// The outbox has none: it belongs to the interface. tests/lock_order.h sees every pair that a test takes, and ends it at the first two that contradict each other (676)
#pragma once
#include "base/base.h"
#include "sys/sys.h"
#include <stdatomic.h>

typedef struct Db Db;
// NULL when it cannot be used (another process has it, no space, no permission)
Db *jmap_db_open(const char *name);
void jmap_db_close(Db *s);
bool jmap_db_in_memory(Db *s);
// Tries for the key again, which may ask the person: on a worker thread. True when s has just moved to its file: what
// lies there is back (jmap_db_each, then jmap_db_loaded), what was put meanwhile under the prefix `ours` is added, and of the rest what was not there.
// False with the key known: the disk does not give the file, or could not take for certain what was written while the keyring was closed. Nothing has changed then: try again
bool jmap_db_unlock(Db *s, const char *ours, const atomic_bool *stop);
void jmap_db_early(Db *s, const char *prefix); // while in memory, what has this prefix is written down all the same, sealed so that only the key opens it
Db *jmap_db_memory(const char *name); // begins in memory without asking for anything
bool jmap_key_known(void);
bool jmap_key_full(void);           // there is none yet, for the disk is full: with room on it the next question makes one
bool jmap_key_file(void);           // the file with the passwords does not open: only the settings help (secret_begin_anew)
bool jmap_key_lost(void);           // it will not come back by waiting: only starting afresh helps
bool jmap_anything_kept(void);      // is there a file of ours that needs the key?
// secret_read and secret_set can last minutes, while the keyring asks for its password. These come back when *stop becomes
// true (then: SECRET_LATER, false), and the question is left to itself. why may be NULL: a sentence, "" when all went well (ERR_TEXT of net.h)
char *jmap_secret_read(const char *account, const char *kind, SecretStatus *st, char why[768], const atomic_bool *stop);
bool jmap_secret_save(const char *account, const char *kind, const char *value, char why[768], const atomic_bool *stop);
bool jmap_secret_saving(void);     // one is being written just now: the chip that seals the file, or the keyring, may take seconds. Or it is coming:
void jmap_secret_coming(bool on);  // the server is about to answer with one, and may not take the old one any more (487)
void jmap_secret_delete(const char *account, const char *kind, const atomic_bool *stop);
void jmap_key_forget(void);         // for tests
bool jmap_key_afresh(const atomic_bool *stop); // the person gives up what the lost key opens: old files are set aside, a new key is made
bool jmap_db_damaged(const Db *s); // a frame in the middle was unreadable: do not trust that the rest fits together
// After opening, everything live, in the order it was written; the pointers hold until jmap_db_loaded
typedef void (*DbFn)(const char *key, const char *value, size_t n, void *user);
void jmap_db_each(Db *s, const char *prefix, DbFn fn, void *user);
void jmap_db_loaded(Db *s);        // jmap_db_each is over: frees the text
// Changes gather in memory until the commit, which writes them as one; durable: also survives a power cut
enum { RECORD_MAX = 1 << 24 }; // bytes
bool jmap_db_put(Db *s, const char *key, const void *p, size_t n); // false: it is larger than that, and nothing is kept
void jmap_db_del(Db *s, const char *key);
bool jmap_db_commit(Db *s, bool durable);
// This thread shows a window. What it commits to a store that is dear (jmap_db_early), and which kept files it deletes, is waited for a tenth of a second at most, and else done after that,
// in the same order. False from the commit then says: not yet. As long as the disk hangs it lies in $XDG_RUNTIME_DIR too: a program that is killed then gives it to the disk at its next start
bool jmap_db_hurry(bool on); // what it was
bool jmap_kept_sure(void);          // false: the disk does not say so
bool jmap_late_through(void);       // sees to all that stands in line, and waits. Never by the window
void jmap_db_tidy(Db *s);           // now and then: when most of the file is history it is written anew. Waits for the disk, so never on the interface thread, and nobody else waits meanwhile
// What this thread puts and deletes between (s, true) and (s, false) is one frame: after a crash all of it is there, or nothing.
// Commits in between wait for the end; other threads wait as well, so not for long. However large it is, it counts as one
void jmap_db_together(Db *s, bool on);
void jmap_db_hand_on(Db *s); // for the window: what somebody has put there and not written yet goes on its way to the disk. Waits for nobody
bool jmap_db_kept(Db *s);           // is everything on the disk? Never waits: false also while somebody is writing
bool jmap_db_settled(Db *s);        // writes what an earlier commit could not; false: there still is something the disk did not take (in memory only: of what is early)
bool jmap_db_has(Db *s, const char *key); // includes what is not committed yet
bool jmap_db_get(Db *s, const char *key, Buf *out);
int jmap_db_count(Db *s);
void jmap_db_remove(const char *name); // deletes the file

bool jmap_cache_put(const char *key, const void *p, size_t n);  // cache
bool jmap_cache_get(const char *key, Buf *out);
bool jmap_cache_has(const char *key);
void jmap_cache_del(const char *key);
void jmap_cache_limit(u64 bytes);          // default 1 GB
u64 jmap_cache_size(void);
void jmap_cache_trim(void);                // reads the directory: not on the interface thread
bool jmap_kept_put(const char *key, const void *p, size_t n);  // until jmap_kept_del; false: it is not on the disk
bool jmap_kept_has(const char *key); // here and in jmap_kept_get also one that was kept before the key was there and that a full disk has not taken since
bool jmap_kept_get(const char *key, Buf *out);
void jmap_kept_del(const char *key);
// Deletes what runs that were killed have left half-written among the kept files, and never a finished one. keys: those that
// something still names. Only when s is open, ours, and was read whole, and only what nobody can be writing any more. Returns how many
int jmap_kept_sweep(Db *s, const char *const *keys, int n);
int jmap_kept_sweep_all(Db *s, const char *const *keys, int n, bool *certain); // certain: none of them is left, and the disk has that. Else it is to be tried again, at the next start; and finished ones that nothing names: after an account was removed, whose they may be
int jmap_kept_noted(void); // for the tests: how many keys of this run are remembered
int jmap_kept_forgotten_gone(void); // the same for those that jmap_kept_sweep has let stay in this run: an account is removed now
