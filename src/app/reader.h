// The open conversation: what its files share.
// reader.c        toolbar, order and scrolling of the letters, find, keys, menus
// reader_letter.c one letter: head, stamp, notices, body, invitation, files
// reader_data.c   what a letter needs to be shown: pictures, files, signatures, warnings
#pragma once
#include "app/app.h"
#include "app/reader_look.h"
#include "pim/pim.h"
#include "draw/image_box.h"

// ── Work off the interface thread ───────────────────────────────
typedef void (*WorkFn)(void *user);
void work_post(WorkFn run, WorkFn done, void *user); // run on a worker, then done on the interface thread

// What a worker does may become useless while it does it: the letter was closed. All of this on the interface thread
typedef struct { bool on; int refs; _Atomic i64 worked, held; } Halt; // worked, held: what the pictures of the letter took together, see halt_image
Halt *halt_use(Halt **h);     // for one more job; makes it at first
void halt_drop(Halt *h);      // the job is done
void halt_now(Halt **h);      // whoever decodes for it stops
// On a worker: one picture of a letter, no bigger than `most` on its longer side (small: only its first frame, `most` on
// the shorter one). NULL also when all pictures of the letter together have had their time or their memory. got may be NULL
enum { PIC_MOST = 2600, PIC_BEGIN = 256 << 10 }; // how large a picture in a letter is kept at most; how much of its file is given to the box that looks for its size
void pic_begins(Buf *b, const void *p, size_t n);
Image *halt_image(Halt *h, const Buf *data, int most, bool small, ImageGot *got);
// A picture that moves: where it is, and how many rounds it still goes (-1: no end)
typedef struct { int frame, rounds; double due; } Moving;
// The frame to show now, and asks to be drawn again when the next is due. Asked only while the picture is drawn, so it
// rests out of sight and in a hidden window, and it rests for good after its last round
int image_moves(UI *ui, const Image *im, Moving *m);

// ── A letter as it is shown ─────────────────────────────────────
typedef struct LetterPic {
    struct LetterPic *next;
    char *url;
    Image *im;
    enum { PIC_WAIT, PIC_READY, PIC_BROKEN } state;
    Buf begin;                // while it waits: the first bytes, which tell its size
    u64 key;                  // of what it is, for the next time; 0: none
    Moving move;
} LetterPic;

typedef enum { WARN_NONE, WARN_FIRST, WARN_REPLY_TO, WARN_LINKS, WARN_AUTH, WARN_NAME, WARN_LOOKALIKE } Warning; // the most telling last

typedef struct { float subject, head, details, notices, invite, body_y, body, files, total; } LetterSize;

// The box in which a letter or a file is read has died on it, or does not answer (docs/sandbox.md)
typedef enum { LOST_NOT, LOST_SAID, LOST_WORDS } Lost; // a sentence stands there; or, when that was asked for, the bare words
typedef struct Plain Plain; // these

typedef struct Letter {
    u32 serial;               // for answers that arrive when the letter may be gone
    int email;
    bool open, details, first_layout;
    bool stuck; // it did not go, or not to everybody: seen, and unfolded for that
    // The body
    Doc *doc;
    u64 doc_key, shown_key, opt_key, type_key; // type_key: of opt what the lines depend on, not the colours. what the letter consists of now; what the Doc was built from, and shown with
    u64 hollow_key;           // for what hollow was found out
    bool hollow;              // the HTML part is empty: the text part is shown
    DocOptions opt;
    int blocked;              // pictures of it that are kept back. Like all findings it holds until the box says something else, so that nothing moves while that is slow (369)
    u64 known_key;            // the text of which trackers and lying links are known
    int learnt;               // what is kept of the Doc's answers is known: 1 how it wants to look, 2 whether it paints its page, 3 whether there is anything to be seen in it. They may come late, see doc_waits
    bool reading;             // nothing of it is laid out yet: the box still reads
    double reading_since;
    bool designed;            // laid out by its sender: natural width instead of our measure
    bool bleeds;              // it paints its whole page: then the sheet is that page, from edge to edge
    bool original;            // its own colours on a white sheet
    u64 fit_key;              // for what body_scale was found
    float body_h, body_scale; // scale: a letter wider than the sheet is shrunk to fit
    DocBox *box;              // of its conversation, see letters_rescue; NULL: it gets one of its own
    bool paper;               // it is laid out to be printed
    bool alone;               // it was tried again: in a box of its own, so that it takes no other letter along
    Lost lost;
    const char *why;          // the sentence
    Plain *words;
    float words_w;            // how wide they stand
    bool unfolded;            // what is quoted was, when its Doc went to rest
    bool moved;               // the pointer selected something since the press
    Buf plain;                // for screen readers
    u64 plain_key;
    LetterSize size;
    LetterPic *pics;
    Halt *halt;
    bool pics_changed, pics_allowed;
    Vec(Image *) thumbs;      // per attachment, NULL until there
    Vec(u8) thumb_state;      // 0 not asked, 1 asked, 2 done
    char trackers[256];       // whose tracking pictures were found
    int tracker_n;
    // The stamp
    bool was_seen, land_wanted;
    double land_at;           // when the postmark began to fall, 0: never seen falling
    // Findings
    bool checked;
    Warning warning;
    char warn_text[1024];     // Georgian takes three bytes a letter
    bool warn_hidden;
    int link_warnings;
    // Signed and encrypted
    int crypto;               // 0 not looked at, 1 working, 2 done
    char winmail_mark[40];    // the boundary of the part that holds what was in it (winmail_open)
    bool winmail;             // it is only opened for what Outlook has packed into it
    bool unlocking;           // with a passphrase: what is shown stays meanwhile
    CryptoResult *sec;
    bool sec_details, sec_smime, sec_lost; // lost: a box died on it, so it may be tried again
    Mime *inner_mime;
    Email *inner;             // the decrypted letter
    bool wrapped;             // only a part of the letter is protected: a list, a gateway or the sender put something around it
    bool outside;             // that is looked at now; never both at once, or the one could carry the other away
    Buf source, pass;
    bool key_told;            // the key that its header brings along was passed on
    int setup;                // a secret key from another program: 0 not looked, 1 loading, 2 asks for its code, 3 working, 4 taken, 5 none
    char setup_begin[8], setup_error[768];
    Buf code;
    // Invitation
    bool invite_asked;        // since the letter was opened: what could not be read then is tried again
    const char *invite_why;   // it could not: what to say of it, or NULL
    u64 invite_version;       // of the mail when it was looked at: answers and late files change it
    CalEvent *invite;
    char invite_method[16];
    // Small states
    int unsub;                // 0, 1 working, 2 done, 3 failed
    char unsub_text[768];
    int receipt;              // 0 undecided, 1 sent, 2 declined, 3 sent without asking
    int asked;                // outside command: 0, 1 working, 2 done, 3 failed
    bool asked_summary;
    Buf answer;
    int hits, find_step;      // of the search in the conversation; how far find_in has got
    int turned;               // how often what is quoted was folded or unfolded by hand while the search looks for the same words
    bool dug;                 // the search has unfolded what is quoted, for it found something there
} Letter;

Letter *letter_new(int email);
void letter_free(Letter *l);
Letter *letter_find(u32 serial);              // NULL when gone
const Email *letter_mail(const Letter *l);    // the decrypted one if there is one; NULL when gone

// reader_data.c
void letter_prepare(UI *ui, Letter *l);       // body, options, findings; cheap when nothing changed
void letter_rest(Letter *l);                  // lets go of its Doc, before its box ends; the next letter_prepare reads it again
void letter_again(Letter *l);                 // it was lost: another try
void letter_bare(Letter *l);                  // it was lost: its bare words
// To be asked after whatever was done with the Docs of letters that share *box: whether one is lost. The one it happened on
// says so from now on, the others are read again in a new box and nobody notices. *times: how often that was; after a few times all are given up
bool letters_rescue(Letter **v, int n, DocBox **box, int *times);
void letter_allow_pictures(Letter *l, bool always);
bool letter_picture_may(const Letter *l, const char *url); // whether this one can be saved without asking somebody who was not to be asked
const char *letter_receipt_to(const Letter *l); // whom a receipt would tell, when that is not the sender; else NULL
void letter_check(Letter *l);
void letter_unlock(Letter *l, const char *passphrase);
void letter_outside(Letter *l, bool on);      // shows what lies around the protected part
void letter_setup(Letter *l);                 // takes the key with the code that was typed
bool letter_sealed(const Letter *l);          // it was encrypted: nothing of it may reach the web, nor an answer in the clear
bool letter_said(const Letter *l);            // it brings the answer of a guest, not an invitation
bool letter_card(const Letter *l);            // the invitation of the letter as the server has it stands above the text. Never that of an opened one (436)
bool letter_opened(int email);                // it is shown, and what is shown came encrypted: what is made of it anywhere else lies there in the clear
bool letter_locked(const Letter *l);          // and could not be opened, and there is nothing else to show
bool seal_wants_pass(const CryptoResult *s);
typedef enum { SEAL_NONE, SEAL_GOOD, SEAL_UNCHECKED, SEAL_DOUBTFUL, SEAL_STRANGER, SEAL_BROKEN, SEAL_CHECKING } Seal; // CHECKING: good but for what its issuer says of the certificate, and that is still being loaded. Last, so that nothing goes out on the strength of it
Seal seal_of(const CryptoResult *s);          // what the signature is worth
void letters_look_again(void);                // more is known of withdrawn certificates
void letter_ask(Letter *l, bool summary);     // cfg.translate_cmd or cfg.summarize_cmd
void letter_unsubscribe(Letter *l);
void letter_thumb(Letter *l, int file);
bool reader_is_me(const char *email);
bool account_has(int account, const char *email); // it is the address or an identity of this one
bool host_of(const char *url, char *out, int n);
void site_of(const char *host, char *out, int n); // "mail.shop.co.uk" → "shop.co.uk"

const Attachment *file_get(int email, int i);  // also of decrypted letters
int file_count(const Email *e);                // without the pictures shown in the text
bool file_shown(const Email *e, int i);
void file_data(int email, int i, BlobFn fn, void *user);
void data_url_bytes(const char *url, Buf *out);  // what a data: address holds
void file_safe_name(char *out, int n, const char *name); // no path, no tricks with direction or dots
bool file_dangerous(const char *name, const char *type);
void file_open(int email, int i);              // asks first when it could run
void file_save(int email, int i);
void file_save_all(int email);
void file_drag(int email, int i);              // hands it to another program
void save_bytes(const char *name, const void *p, size_t n); // a save dialog, then a toast
void files_dialogs(UI *ui);
void handed_dir(char *out, int n);             // where files for other programs are put
bool hand_file(const char *name, const void *p, size_t n, char *path, int max); // puts one there, to be read only, until we end; path: where it is
bool in_path(const char *program);

// reader_letter.c
float letter_measure(UI *ui, Letter *l, float w, bool subject); // height of the open sheet
void letter_draw(UI *ui, Letter *l, Rect r, Rect view, bool subject);
void letter_draw_folded(UI *ui, Letter *l, Rect r, bool first, bool last);
// Lays a letter out as wide as `want`. If it needs more than `avail` it is shrunk; *known and *scale remember how much and
// how far it has got, so that this is tried once and not in every frame. key: what else it depends on. Returns the height
int letter_empty(Doc *d, const char *text);    // the HTML is laid out: 1 when it shows neither words nor pictures, and the text part has words. 0: no, -1: not known yet, see doc_waits
float doc_fit(Doc *d, float want, float avail, float zoom, u64 key, u64 *known, float *scale);
Rect letter_body(const Letter *l, Rect sheet); // where the text stands
float letter_pad(float w);
float subject_block(UI *ui, const Letter *l, Rect r, bool draw); // the subject and its labels; returns the height
void recipients_short(const Email *e, char *out, int n);
void subject_text(const Email *e, char *out, int n);

// reader_lost.c: what stands in the place of a letter or a file that was lost
// Why it was lost, to be asked when it happens: that this computer can start no box at all now, or else this
const char *lost_why(const char *else_say);
const char *lost_letter(void);                 // the same with the sentence for a letter
typedef enum { LOST_STAYS, LOST_PLAIN, LOST_AGAIN } LostSay;
float lost_height(UI *ui, const char *sentence, float w, bool words);
LostSay lost_view(UI *ui, Rect r, const char *sentence, bool words, bool centred); // words: they can be had without a look
Plain *plain_new(const char *words, size_t n);
Plain *plain_of(const Email *e);               // of a letter: its text part, or the words of its HTML
void plain_free(Plain *p);
const char *plain_words(const Plain *p);
float plain_height(UI *ui, Plain *p, float w);
void plain_view(UI *ui, Id id, Plain *p, Rect r, bool letter); // letter: the keys go on to the conversation
bool plain_marked(const Plain *p);
void plain_mark(Plain *p, bool all);           // all of it or nothing
void plain_marked_text(const Plain *p, Buf *out);
int plain_find(UI *ui, Plain *p, const char *needle, int k, float w, float *y); // marks the k-th place, counted from 0 (-1: none), and says how many there are. y: how far down it is, for a text as wide as w

// reader.c: what the letters ask of the conversation
typedef enum { MENU_NONE, MENU_LINK, MENU_ADDR, MENU_IMAGE, MENU_TEXT, MENU_LETTER, MENU_FILE } MenuKind;
void reader_menu(Letter *l, MenuKind kind, const char *a, const char *b, int index); // at the pointer
void reader_answer(int email, bool all, bool forward, bool file, const char *quote); // opens a letter that answers this one, encrypted when this one was
bool reader_sealed(int email);                 // it came encrypted: what answers it must not lie about in the clear
void reader_follow(const DocHit *h);           // a click on a link; asks first when it deceives
void reader_status(const char *url, bool deceptive); // the address at the bottom
void reader_select_only(Letter *l);            // clears the selection in the others
void reader_details(Letter *l, int page);      // 0 checks, 1 headers, 2 source
void reader_fold(Letter *l, bool open);
void reader_copy(Letter *l);
void reader_marked(Letter *l);                 // something was marked with the mouse: for the middle button
// For what asks a Doc and cannot do with half an answer: true when that was not there in time. Then it is done once more when it is
typedef enum { LATER_COPY = 1, LATER_MARKED, LATER_QUOTE, LATER_SEARCH, LATER_TRANSLATE, LATER_SUMMARY } Later;
bool reader_later(const Letter *l, Later what);
void reader_focus(void);
float reader_zoom(void);
float reader_scrolled(void);                   // how far down the open conversation one is
bool window_there(const UI *ui);               // it is still open: the main one, or a letter's own
const CalEvent *reader_invitation(void);       // the one in the letter that was drawn in this frame, or NULL
int reader_meant(int thread);                  // the letter that an open conversation is about: the newest, or the one that was chosen
void reader_auto_scroll(float dy);
void reader_away(const UI *ui);                // nobody looks at the letters of this window any more, or of any (NULL): it was closed, or Fosta locked. Their boxes end

// preview.c
float preview_zoom(void);                      // of the open file; 0: none is open

// print.c
void print_view(UI *ui);
