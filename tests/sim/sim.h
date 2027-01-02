// The world in which the program runs: README.md. All of it that outlives the program lies in W, in shared memory at one
// fixed address; what dies with a life of the program (threads, descriptors) is private to the process of that life.
#pragma once
#include "base/base.h"
#include <errno.h>
#include <pthread.h>

// ── The world's memory ──────────────────────────────────────────
#define WORLD_AT ((void *)0x100000000000)
enum { WORLD_MB = 192 };
void *w_alloc(size_t n);  // zeroed
void w_free(void *p);
void *w_grow(void *p, size_t n);
char *w_dup(const char *s);
typedef struct { u8 *p; size_t n, cap; } Bytes; // in the world
void bytes_add(Bytes *b, const void *p, size_t n);
void bytes_set(Bytes *b, const void *p, size_t n);
void bytes_free(Bytes *b);
#define w_push(a, x) ((a)->n == (a)->cap ? ((a)->cap = (a)->cap * 2 + 8, (a)->v = w_grow((a)->v, (size_t)(a)->cap * sizeof *(a)->v)) : (void *)0, (a)->v[(a)->n++] = (x))

// ── Chance: a stream for each kind of thing, so that one more question here does not change everything there ─
typedef enum { R_ORDER, R_TIME, R_DISK, R_NET, R_SERVER, R_FAULT, R_PERSON, R_PROGRAM, R_ROT, R_FILE, R_COUNT } Stream;
u64 dice64(Stream s);
int dice(Stream s, int n);          // 0 to n-1
bool chance(Stream s, double p);
double between(Stream s, double a, double b);

// ── Faults ──────────────────────────────────────────────────────
// An effect is a step that changes what is outside of the program: the disk, or the wire. Between two of them it makes no
// difference to the world where the program is killed, so faults are placed by their number
typedef enum { F_NONE, F_KILL, F_CUT, F_FULL, F_SLOW, F_DOWN,
               F_REQ_BEFORE, F_REQ_PART, F_REQ_GONE, F_REQ_LATE, F_REQ_ANSWER, F_REQ_SILENT, F_REQ_HALF, F_REQ_BUSY, F_KINDS } Fault;
extern const char *const FAULTS[F_KINDS];
typedef struct { Fault kind; int at; u32 arg; bool done; } Plan; // at: so many effects after the arming
enum { PLANS = 5 };

// ── The disk ────────────────────────────────────────────────────
// What a power cut leaves, by the file system (README.md). FS_ANY: only what POSIX promises
typedef enum { FS_EXT4, FS_BTRFS, FS_ANY, FS_COUNT } Fs;
extern const char *const FS_NAMES[FS_COUNT];
typedef struct { bool used, dir, dirty, ram; int mode; i64 mtime, dirtied, synced; Bytes now, kept; } Ino; // synced: brought to the disk last, 0 never. ram: it lies in $XDG_RUNTIME_DIR, which is memory: never full nor slow, there after a kill, and gone when the power goes
typedef struct { char *path; int ino; } Name;
typedef struct { Name *v; int n, cap; } Names;
typedef struct { i64 at; char *path, *to; int ino; bool noted; } NameOp; // to: renamed; ino < 0: gone; noted: stands in btrfs's log, which the next fsync of whatever file brings
typedef struct {
    struct { Ino *v; int n, cap; } inos;
    Names now, kept;                 // the names as programs see them, and as the disk has them for certain
    struct { NameOp *v; int n, cap; } ops; // between the two, in order
    i64 full_until, slow_until;
    size_t room;                     // while it is full: so many bytes still fit
} Disk;

// ── The wire ────────────────────────────────────────────────────
typedef struct Wire {
    int id, life;
    bool open, refused, broken, eof, told, program_gone, mute; // broken: the program sees ECONNRESET; eof: the end; told: the server has heard of the end; mute: nothing passes any more, and nobody is told
    i64 opens_at;
    Bytes up, down;        // what the server has got and not used; what lies ready for the program or is on its way there
    size_t took, there;    // of `down`: taken by the program; arrived
    size_t sent;           // bytes of this request that have left
    i64 up_at, down_at;    // when the last piece arrives: they do not overtake each other
    bool asking;           // a request is under way
    Fault fault; size_t fault_at; int fault_arg; // of this request
    bool stream, far;      // an event stream; of W->far
    u32 owed; bool pushing;  // which states it has not been told of yet
    int asked;             // so many requests so far on this one
    int serving;           // events of the server's work that are still to come for it
    int sends; bool plain; // what person_sends said of this request; and the answer to it was a whole one with 200
} Wire;

// ── What is due ─────────────────────────────────────────────────
typedef enum { EV_ARRIVES, EV_ANSWERS, EV_BREAKS, EV_WORK, EV_PUSH, EV_IDLE, EV_OTHER, EV_KINDS } EvKind;
typedef struct { i64 at; u64 order; EvKind kind; int wire; size_t n; void *data; } Ev;

typedef struct Server Server; // jmap.c
typedef struct Person Person; // person.c
typedef struct Moves Moves;   // person.c
typedef struct Things Things; // cards.h

typedef struct {
    u64 seed, chance[R_COUNT];
    u64 heap, free[48];              // the next free byte, and lists by size
    i64 now, wall;                   // nanoseconds since the machine was started, and what to add for the clock on the wall
    u64 hash, steps, threads, switches;
    int effects, armed_at;           // armed_at: the number of the effect from which plans count; -1 not yet
    i64 ended; bool ended_full;      // the life before this one; and the disk was full then
    i64 first_end;                   // of the lives since the person was there last: some are over before he can look
    i64 log_sure, began;             // when the power went last: local.log was certain up to there; when this life began
    i64 starts[32], ends[32]; int hows[32]; // when each life began and ended, and how
    i64 cuts[8], sures[8], lit[8]; int n_cuts; // when the power went, and log_sure then, and since when that run had been there
    int life, last_end;              // last_end: how the life before this one ended
    u8 kinds[4096]; int met[F_KINDS]; // what each effect after the arming was: 'd' of the disk, 's' on the wire, 'r' the first of a request; and the faults that were met
    int only_fs;                     // SIM_FS: power cuts of this file system only, + 1
    int at;                          // SIM_AT=sent, back or gone: the power goes in the very moment in which "Sent to" is said, a letter opens again after Undo, or the person deletes his file. 1, 2, 3
    bool all_choices;                // SIM_CHOICES=1: every run is about the settings, the lock and the list of accounts (choices_play in person.c)
    bool all_moves;                  // SIM_MOVES=1: every run is about letters that go from one account into another (moves_play in person.c)
    bool all_cards, all_events;      // SIM_CARDS=1, SIM_EVENTS=1: every run is about contacts, or events, in two accounts, and another computer writes into the same ones (cards.h)
    bool all_encrypt;                // SIM_ENCRYPT=1: every run is about the open version of a letter that is encrypted now
    bool all_files;                  // SIM_FILES=1: files in every run
    bool all_photos;                 // SIM_PHOTOS=1: and each is a photo that says where it was taken, which may never leave this computer
    bool all_full;                  // SIM_FULL=1: after Send the server has no time, then the disk becomes full, an answer is lost, and the program is killed
    bool all_closes;                 // SIM_CLOSES=1: until the trouble is over the server closes the connection after every answer, and says so
    bool all_slow;                   // SIM_SLOW=1: in every run the disk is slow for a while, and mostly the program dies or the power goes meanwhile
    bool all_busy; i64 busy_from, busy_to; // SIM_BUSY=1: the server says for up to five minutes, and to everything, that it is busy. That costs the person no order
    bool all_rot;                    // SIM_ROT=1: every run is killed once, and then the file with the letters cannot be read
    bool loud, quiet_faults;         // loud: the log; quiet_faults: no more of them, the rest is for coming to an end
    Plan plan[PLANS];
    struct { double stay; bool ranks; int slowness; double requests, late; double idle; bool short_io, hiccups; Fs fs; double secret_slow, doubt; bool rot, files; double up; } mood; // what this seed is like
    Disk disk;
    struct { Wire **v; int n, cap; } wires;
    struct { Ev *v; int n, cap; } due;
    u64 order;
    i64 down_until;                  // no network
    int requests;
    i64 refused;                     // when it last would not take a letter, because a file in it had been forgotten, or for what else
    bool key_old;                    // a power cut brought back the secrets of before: a key made since is gone
    i64 bad_wire, bad_server;        // when something went wrong last on the way to the server; and when it last said that it cannot or will not
    Server *server, *far;            // far: another server, or somebody's account at the first one, see Server.shared. Only where letters move
    Person *person;
    char *known;                     // known.txt: what the program is known to do wrong. Counted, and the run goes on
    int knowns; char known_what[300];
    int did[8];                      // Undo, taken back from failure or doubt, sent again, let be, changed and sent, sent as it was
    int came[4];                     // letters that arrived, that are in doubt, that were refused and said so, that lie open
    char failed[1500], failed_at[200];
} World;
extern World *W;

// ── Saying ──────────────────────────────────────────────────────
// Every step goes into the hash of the run; with W->loud it is written out as well, and that text is the log
void step(const char *what, i64 a, i64 b);   // hash, and nothing else
void say(const char *fmt, ...) PRINTF(1, 2); // the log
void wrong(const char *fmt, ...) PRINTF(1, 2); // a rule is broken: the first one counts, and the run ends. It returns only when this is known
_Noreturn void sim_bug(const char *fmt, ...) PRINTF(1, 2); // the simulator itself cannot go on

// ── Threads and time (order.c) ──────────────────────────────────
extern bool sim_on;                  // false: the functions of libc are the real ones
void order_begin(void);              // this thread is the first one
void turn(void);                     // others may come first
void pass_time(i64 ns);              // it took so long, and others go on meanwhile
bool window_up(void);                // the program has one, and is not ending (person.c)
void still_disk(i64 from);           // and it was the disk that was waited for, since then
bool sleep_on(const void *what, i64 until); // until somebody calls rouse(what), or the time (0: for ever); false: the time
void rouse(const void *what, bool all);
void due_run(void);                  // what the world has to do by now
i64 due_next(void);                  // INT64_MAX: nothing
void due_add(i64 at, EvKind kind, int wire, size_t n, void *data);
int thread_no(void);
#define SECOND 1000000000ll

// ── Ends of a life ──────────────────────────────────────────────
enum { END_QUIT = 40, END_KILLED, END_CUT, END_DONE, END_WRONG, END_BUG };
_Noreturn void life_ends(int how);

// ── Effects ─────────────────────────────────────────────────────
// Before and after each one the plans are looked at. torn: this one is cut, and *torn bytes of n are done; then call effect_end
typedef struct { Fault kind; size_t torn; } Strike;
Strike effect(const char *what, size_t n);
void effect_end(Strike h);

// ── The parts ───────────────────────────────────────────────────
void disk_put(const char *path, const void *p, size_t n, int mode); // for preparing it
void disk_rot(void);
i64 disk_sure_to(const char *path);     // whatever was written into it before this moment is on the disk for certain
bool disk_has_copy(i64 since);         // made after that moment, of an open letter there is a copy on the disk for certain, under its name
void disk_remove(const char *path);  // the person deletes a file
int disk_find(const char *path);     // the number of its ino, or -1
void disk_power_cut(void);
void disk_tick(void);                // what the kernel brings to the disk by itself after a while
bool disk_full(void);
void wire_ev(const Ev *e);           // EV_ARRIVES, EV_ANSWERS, EV_BREAKS, EV_IDLE
void wire_answer(Wire *w, const void *p, size_t n, bool last); // the server speaks
void wire_life_over(void);
Wire *wire_of(int id);
void server_new(void);
void server_far(bool shared);        // the other one
void server_post(int n);              // so many letters from somebody else come into the inbox
void server_bytes(Wire *w);          // more has come
void server_gone(Wire *w);
void server_ev(const Ev *e);         // EV_WORK, EV_PUSH
void watch_bytes(const char *where, const void *p, size_t n); // person.c: words that must not be there
