#pragma once
#include "jmap.h"
enum { WORDS = 16, FIRST = 12, LETTERS = 3, SHAPES = 4, GOS = 5 }; // FIRST: at most so many are written at first, the rest when it was taken back
typedef struct {
    char text[20], shapes[SHAPES][24]; // as it is, and as base64 has it at each of the three offsets
    i64 typed; int life;               // when, and in which life; 0: not yet
    bool secret;                       // Encrypt was on when it was typed
} Word;
typedef struct {
    char name[20], was[20];
    Word w;            // it begins with this
    struct { Word w; bool secret; } old[4]; int n_old; // those of the letters in the place of which this one was written: a draft of them may still wait, and go to the server
    Bytes data;        // n 0: the letter has none
    int after;         // attached after so many words
    bool open;         // this very one hung at it before, when Encrypt was off: the server may have its bytes since then, and the order of that time may still be done
    bool on, secret;   // it hangs at the letter; Encrypt was on when it was put there
    double out; bool never; // the person takes it out again so long after it was put there; and it stays out
    bool goes, away;   // the person deletes it once the letter is on its way; and has
    bool leaves, kept, promised; // the program has called the letter kept with it; this start has to bring it back
} File;
typedef struct { bool pressed, back, doubt, again, file; i64 back_at; int undone, filed, then[2], words, allowed[2], arrived[2], before[2], loose; } Go; // one version of it as it was sent. loose: earlier tries that nobody knew the end of when it was sent again: they may still arrive, whatever becomes of the last one; allowed: so often may it arrive, at beka's and at dato's.
                                   // before: what had arrived when it was sent the last time. back: taken back, and seen open again. doubt: while nobody
                                   // knew whether it had gone: whoever sends it again wants it twice, if need be. again: Send again was pressed last, out of failure or doubt. then: what had arrived at that moment. filed: so often it was let be, and each time a copy goes to Sent. undone: 1, 2: while it waited for the connection
typedef enum { D_LEAVE, D_AGAIN, D_BACK, D_BE, D_COUNT } Decision;
typedef enum { L_NEW, L_WRITING, L_PRESSED } LetterState;
typedef struct {
    char subject[24];
    Word w[WORDS];
    int words, typed;
    int encrypt;       // 0 no; 1 before the first word; 2 after some
    int encrypt_at;    // after so many words
    bool on; i64 on_at; // Encrypt is on, and since when
    LetterState state;
    bool ever;         // Send has been pressed once, also when the letter came back since
    i64 pressed, pressed_last; // when Send was pressed first, and last
    int life;          // in which life
    int kept; i64 kept_at; // so many words the program has called kept, and when it did
    int old, was_old;  // so many words were typed more than 9 seconds ago; when the last life ended
    int promised;      // what this start has to bring back
    bool both;         // known.txt: it lies open and is on its way
    i64 out_at;        // it was seen in the outbox first, in this version
    bool copied;       // there was a copy of it on the disk for certain. Only when there is one letter: they have no names of their own there
    bool taken;        // it was seen in the outbox, and all of that was on the disk
    int taken_life; i64 taken_at;    // in which life that was seen first
    bool copy;         // dato gets one in Bcc
    File file;
    Go go[GOS];
    int ver;           // the version on the table, from 1
    double undo_after; bool undo_tried; // Undo is pressed when so much of its time is over; 0: not
    bool waited;       // it said "Waits for the connection" when it was taken back
    i64 stood;         // SIM_AT=still: for this press
    i64 wants_back;    // Undo or Take back was pressed
    i64 back_at;       // when it was seen open again
    int newer;        // the outbox has said that what stands there is older than a draft: of that version, and the later one has to be in Drafts at the end
    int beside, beside_life; // so often it came back older than what lies in Drafts, and he has read that a newer version is there; and in which life last
    bool told_copy;    // and then, with Encrypt on, that an unencrypted copy may be in Drafts and that he is to delete it
    i64 told_doubt; // when he read, with its name, that nobody can tell whether it arrived
    bool just_back; // it was taken back, and the end came before the disk had its next copy
    i64 twice_at; // since when it is open and lies in the outbox as well, as one that was not sent
    i64 noted_at, noted_for; // noted_for: how long the program has run since then, up to its last end
    bool asked, noted, no_time; // no_time: the end came so soon after Send that nothing may be written about it. since Send was pressed last the program has asked something about it, so it has not gone; or has said that it closed too soon (778)
    u32 told_unsure;   // a bit for each version: it was taken back, and "the disk is full and cannot note it": then it may go after all
    int unsaved_ver;   // at this version, while it was written, "Not saved: the disk is full" stood at its foot, and nothing else since
    bool told_open;    // "The disk has not noted yet that Encrypt is on" stood there
    bool told_unsaved; // "This letter is not saved on the disk yet" stood there instead
    bool told_sent;    // "Sent to" or "Will be sent" stood there since Send was pressed last: from then on no end may lose it
    bool told_bcc;     // it was said that somebody in Bcc did not get it, since Send was pressed
    bool doubted;      // it was in doubt once
    struct { int mail; bool came[2]; } earlier[16]; int n_earlier; // the letters on the server that were there when it was sent again out of doubt
    bool taking;       // it is in doubt, and Take back is being pressed
    bool rests;        // taken back, and the person leaves it at that
    int undos, decided; i64 asked_at; // so many decisions about a letter that failed or is in doubt; when it was first seen so
    bool be;           // "it has arrived", said the person
    int air[2], air_life[2]; // for beka and for dato: so many orders to send it whose answer the program has not got; and the life in which it had one
    char thrown[25]; i64 thrown_at; bool stays; // the mark of an empty one under this subject that was thrown away, and when; the program ended before the time for its Undo was over: its draft stays
    bool hurt;         // the program ended soon after Send was pressed: the finished message may not have been on the disk yet
    bool anew;         // it was written in place of one that never was kept, of which a draft with the same file may still wait
    i64 dark;          // since when it is not where it belongs, and nothing says so; 0: all is well
} Letter;
enum { C_QUIET, C_SENDER, C_WORD, C_COLOUR, C_LOCK, C_ACCOUNT, C_N };
struct Choices { int asked[C_N], sure[C_N], life[C_N], acting; i64 at[C_N]; int step, steps; double pace; int quiet_n; bool up; }; // life: in which it was chosen; acting: it is just being chosen, 1 and which. quiet: of the quiet hours that stood for the .4 s which they gather. up: the second account has been in, with its password saved
struct Person {
    int kind;          // 0 writes and sends; 1 the first day: signs in, and quits soon
    Letter l[LETTERS];
    int letters;
    double pace;       // seconds between words
    double wait_first, quit_after; // quit_after: the program is ended in peace so long after Send; 0 not
    int undo;          // seconds
    bool quit_done, told_open; // told_open: that an open version could not be taken back
    i64 password_at;
    int password;      // 1: it is being saved, 2: it is saved
    i64 quit_at; double quit_took; // ended in peace: how long that took
    int arm;           // 0 from the first word, 1 from Send on
    i64 calm_at;       // from here on no more faults
    int starts;
    struct Choices *choices; // kind 3: he changes settings, the lock and accounts
    Moves *moves;      // kind 2: he takes letters from one account into another
    Things *things;    // kind 4: contacts or events (cards.h)
};
void moves_new(void);
void moves_play(void);
void things_new(void);
void things_play(void);
void things_delivered(const Parted *g);
void person_new(bool sweep);
void person_setup(void);  // the life in which the disk is prepared
void person_plays(void);
void person_last_look(void); // the life ends: what stands on the screen at that moment has been seen, also when the program was busy and he with it
void person_ends(void);   // after the last life, in the simulator itself
extern bool setting_up;
