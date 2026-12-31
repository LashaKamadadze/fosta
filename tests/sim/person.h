#pragma once
#include "sim.h"
enum { WORDS = 16, FIRST = 12, LETTERS = 3, SHAPES = 4, GOS = 5 }; // FIRST: at most so many are written at first, the rest when it was taken back
typedef struct {
    char text[20], shapes[SHAPES][24]; // as it is, and as base64 has it at each of the three offsets
    i64 typed; int life;               // when, and in which life; 0: not yet
    bool secret;                       // Encrypt was on when it was typed
} Word;
typedef struct {
    char name[20];
    Word w;            // it begins with this
    Bytes data;        // n 0: the letter has none
    int after;         // attached after so many words
    bool on, secret;   // it hangs at the letter; Encrypt was on when it was put there
    double out; bool never; // the person takes it out again so long after it was put there; and it stays out
    bool short_;       // it cannot be asked for: see person_plays
    bool goes, away;   // the person deletes it once the letter is on its way; and has
    bool kept, promised; // the program has called the letter kept with it; this start has to bring it back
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
    int kept_before;   // the same, but older than what a power cut may still take
    bool both;         // known.txt: it lies open and is on its way
    i64 out_at;        // it was seen in the outbox first, in this version
    bool copied;       // there was a copy of it on the disk for certain. Only when there is one letter: they have no names of their own there
    bool taken;        // it was seen in the outbox, and all of that was on the disk
    int taken_life;    // in which life that was seen first
    bool copy;         // dato gets one in Bcc
    File file;
    Go go[GOS];
    int ver;           // the version on the table, from 1
    double undo_after; bool undo_tried; // Undo is pressed when so much of its time is over; 0: not
    bool waited;       // it said "Waits for the connection" when it was taken back
    i64 wants_back;    // Undo or Take back was pressed
    i64 back_at;       // when it was seen open again
    i64 noted_at;
    bool asked, noted, no_time; // no_time: the end came so soon after Send that nothing may be written about it. since Send was pressed last the program has asked something about it, so it has not gone; or has said that it closed too soon (778)
    bool told_bcc;     // it was said that somebody in Bcc did not get it, since Send was pressed
    bool doubted;      // it was in doubt once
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
    Moves *moves;      // kind 2: he takes letters from one account into another
};
void moves_new(void);
void moves_play(void);
void person_new(bool sweep);
void person_setup(void);  // the life in which the disk is prepared
void person_plays(void);
void person_last_look(void); // the life ends: what stands on the screen at that moment has been seen, also when the program was busy and he with it
void person_ends(void);   // after the last life, in the simulator itself
extern bool setting_up;
