// The composer's own parts; app.h has what others may call.
#pragma once
#include "app/app.h"
#include "app/emoji.h"
#include "pim/pim.h"

typedef enum { PLACE_DOCK, PLACE_TAB, PLACE_LARGE, PLACE_WINDOW } Place;
enum { FL_TO, FL_CC, FL_BCC, FL_REPLY, FL_N };
typedef struct {
    Buf in;               // what is being typed
    bool shown, dismissed; // dismissed: the suggestions were closed with Esc
    bool listed, entered; // they are showing; the keyboard is here
    int sel_a, sel_b;     // selected tokens, sel_b is where the keyboard is; -1: none
    int row; bool moved;  // the suggestion the arrows went to; without them the typed words decide, see suggested()
    Rect r;               // where it was drawn, for drops
} ToField;

// A picture shown in the editor or on a file's card, decoded away from the interface
typedef struct { char *key; Image *im; bool failed, insert; } Pic; // key: "cid:…" or "file:…"; insert: it goes into the text as soon as it has been read

typedef enum { FIX_NONE, FIX_ATTACH, FIX_SUBJECT, FIX_TO, FIX_DOMAIN, FIX_KEYS, FIX_PLACE } Fix;
typedef struct { char *title, *text; Fix fix; int field, index; char *better; bool stops; Doubt *doubts; int n_doubts; } Problem; // stops: cannot be sent like this; doubts: about certificates

typedef enum { CMP_NONE, CMP_EMOJI, CMP_SNIPPET } Completing;

enum { LINK_ANSWERS, LINK_FORWARDS, LINK_SAVED, LINKS };

// What is secret about the letter that this one answers or passes on: it came in the clear, but with an encrypted file, or as a
// reply to an encrypted one; or it was encrypted itself. UNKNOWN: its words or its files are not here, or nobody has looked into
// a letter that is attached to it, or an earlier letter that it answers is not here. That is never a no: nothing goes out in the
// clear on it unasked. MISSING: an earlier letter is in no mailbox of ours: only said, and only to who has a key
typedef enum { ABOUT_NOTHING, ABOUT_FILE, ABOUT_WITHIN, ABOUT_REPLY, ABOUT_SEALED, ABOUT_UNKNOWN, ABOUT_MISSING } About;

typedef struct { char *mark; int account; } Was;
struct Composer {
    int num;              // names it in ids and in callbacks that come later
    Draft d;
    Editor *ed, *sig, *quote; // three texts on one sheet: the letter, the signature, the quotation
    Editor *last;         // the one written in last: formatting goes there
    char *quote_raw;      // as it came; sent untouched unless edited
    char *body_raw, *sig_raw; u64 body_ver; // as they came: what the person does not touch goes out so, whatever the editor makes of it
    bool body_rough;      // and the editor has only their words
    bool body_unread, sig_unread; // they are kept as they came: the box was not there, or not in time, to clean them
    bool sig_own;         // the signature has come from the sender, and not with a draft
    char *quote_seal; u64 quote_seal_of; bool quote_rough; // quote_raw as it may stand in our letter, and for which; rough: packed, the box was lost
    char *quote_text; u64 quote_text_of; // its words as plain text, and for which quotation
    u64 quote_job; double quote_since; bool quote_busy; // a long one is cleaned and read by a thread (458): which, since when, and whether it still is
    u64 quote_ver, sig_ver;
    bool quote_open, quote_gone, link_new, link_fresh;
    char *answers_to;     // Reply-To as the sender has brought it; NULL: he has not
    char *sig_of;         // the identity whose signature stands there
    char *rich_html, *rich_text; // before switching to plain text, to switch back without loss
    Buf subject;
    ToField f[FL_N];
    bool show_from, addressing; // addressing: the keyboard was last in one of the lines for people
    bool was_draft, redirect; // redirect: somebody's letter passed on as it is, without a word or signature of ours
    Vec(Pic) pics;

    int under;            // written in the field under a letter: its thread. No sheet is drawn, ui stays NULL, it never is in front
    Place place, back;    // back: where a minimised letter returns to
    Window *win;          // its own, or NULL
    UI *ui;
    float x;              // docked: where it glides to
    bool opened, dead, scroll_caret, esc, squeezed;
    int caret_seen[2];
    double used;          // when it was last worked in: the oldest folds first
    int focus_next;       // 1 To, 2 subject, 3 letter
    Rect sheet, body;
    u64 seen;             // of everything that is saved
    int save_timer;
    double changed_at;
    bool dirty, saved_once, touched;
    double unsafe;        // since when there has been no copy of it anywhere; 0: there is one
    double hushed;        // since when it has something to ask, and waits until it is its turn (compose_speaks)
    bool told, asks;      // a message says so; asks: it was a question
    bool told_locked;     // the same behind the lock, by a notification that names nothing
    u32 pressed;          // window_presses() when the person sent it, or closed it: the same number, and he is still waiting for the answer
    double ask_since;     // since when its question stands on the screen; 0: none
    double sent_press;    // when Send was pressed last. The second half of a double click is no answer to what it asks (send_early)
    double woke, typed;   // when it came forward by itself, and the last key that went nowhere for that
    int leaving;          // LEAVE_…: as soon as there is a copy; asking: there will be none
    int taken_back;       // Undo has opened it (mail_taken_back): the outbox keeps it too, until a copy of this one is on the disk
    char *links[LINKS];   // names on the server of emails that d will point at as soon as they are here,
    bool went_out;        // some version of it was given to the server, or was about to be, while it was not encrypted
    About about; u64 about_for; // what it answers or passes on, and for which state of it and of the recipients that was found out
    bool by_itself;       // nobody has touched Encrypt yet: it may go on by itself
    enum { GUESS_NOT, GUESS_LOOKS, GUESS_STAYS } guess; // Encrypt is on only because it is not known what this answers: somebody is looking, or nobody can say
    double guess_since;
    int online;           // how many accounts had a connection when it was looked at last
    bool off_ask;         // Encrypt is to be switched off, and that is asked first
    u64 note_off;         // the note that was waved away
    enum { SHUT_NOT, SHUT_UNQUOTED, SHUT_PASSED } shut; // what was encrypted in the original letter: it is not quoted, or goes along as it is. Said until it is waved away
    bool said_before;     // Encrypt came after something had been saved in the open: said once, until it is waved away, and not at all to whoever read it beside the switch
    int keys_said;        // the popup of the switch is open: 2 with these words in it, 1 without
    bool keys_mine;       // and somebody has a key, but not oneself
    u64 held_as;      // and how it stood then (fingerprint)
    int held;         // such a one, of this rev, and nobody has written on in it: what the server has of it is this very copy, or nothing (compose_save). 0: it is not so
    char *beside;     // it came back older than what lies in Drafts, and is a letter of its own since (bring_back): the mark of that one. NULL: it is not so
    bool nameless, maybe_open; // from a copy of an older build, without a mark: nobody can find its open version
    u64 going; double going_since; // how far the files are, and since when
    Vec(int) taking;      // open versions that are being taken off the server: the numbers draft_take_back gave
    Vec(Was) was;         // and the marks they went by, in the same places: its copy on the disk says them, so the next start knows of them whatever became of the order
    int links_in[LINKS];  // and the accounts they are in: another one may use the same name
    double links_since;
    u64 kept_name;        // keep_name when it was kept last
    bool asking, let_go;  // let_go: the person knows that it is lost

    Vec(Problem) problems;
    AutocryptAdvice advice; u64 advice_for; bool advice_off; // whether their letters brought keys for all
    bool checking, plain_ask, link_open, table_open, wait_files, wait_look, closing; // closing: as soon as what was put in has come
    double cert_since; bool cert_waits; // Send waits for an issuer's list, and since when
    bool cert_again;      // and that was begun once more by itself
    Vec(char *) approved; u64 approved_for; // the questions that were answered with "Send anyway", and in which state of the letter: what is new or has changed is asked
    double ask_from;      // what is new stands where the last question stood, and "Send anyway" where "Show the rest" did: answered only from then on
    float ask_seen, ask_tall, ask_at; // down to here each line has stood on the screen, of so much
    bool ask_read;        // the problems have stood on the screen to the last one: before that they cannot be answered
    i64 check_at;         // the time chosen, while the questions are asked
    bool lock_shown;
    double sent_at;       // the postmark is landing, in the time of its window; since: in ours
    double sent_since;
    int send_timer;       // what follows does not need a window
    Buf link_text, link_url, plus, tpl_search, tpl_name;
    bool tpl_naming;
    int link_from, link_to;
    Rect link_at;
    Completing completing;
    int cmp_row;
    char cmp_off[64];     // closed with Esc for this word
    int pick_y, pick_m;   // the month the time picker shows
    i64 pick_day; int pick_min; Buf pick_time; bool pick_remind;
    char spell_word[64];
    u64 place_shown, place_asked; double place_since; // which photos show where they were taken: said under the files, since when, and asked about at Send
    u64 goes_as, goes_to; // all of the letter, and to whom, in which form and with which files, as it was collected when it was to go
    bool sends, quits; // sends: Send was pressed, and it has neither gone nor asked anything. Its copy says so: if the program ends now, the next start tells it. quits: the end of the program waits for that
    enum { UNSENT_NOT, UNSENT_ASKS, UNSENT_LEFT, UNSENT_SAY, UNSENT_SAID } unsent; // the program ended before it could go (778). ASKS: it has a question that came by itself, and nobody has seen it yet; LEFT: ends just now; SAY: has come back from there; SAID: that has been read, so its copy does not say it any more
    bool unsent_shown; // it stands on the screen
    int seal_waits, seal_unsure; // bits, see sealed_told. waits: the disk has not answered yet. unsure: the disk has not taken the note that Encrypt is on, and the letter's copy does not say so yet
    bool seal_ask, seal_new, sealing; char seal_error[768]; Buf seal_pass; // passphrase of the key, wiped after use
};

// ── compose.c ───────────────────────────────────────────────────
Composer *compose_by_num(int num);
void compose_touch(Composer *c);          // something changed outside of the editors
void compose_redraw(Composer *c);
void compose_save(Composer *c);
u64 compose_state(Composer *c);           // of everything that is on the sheet
void compose_save_soon(Composer *c);
// A reply typed in the field under a letter: kept, saved, sent and asked about like any other, but the reader shows it
Composer *compose_under(Draft *d, int thread); // compose_open without a sheet
Composer *compose_under_of(int thread);   // the one that is being written there, or NULL
bool compose_under_write(Composer *c, const char *text); // its words are these now; without any it is gone, and this is false
void compose_under_watch(Composer *c);    // in every frame that shows it
void compose_show(Composer *c);           // it becomes a sheet like the others
void compose_drop(Composer *c);           // thrown away, with a way back
void compose_step_back(Composer *c);      // it is on its way: the keyboard is not its own any more
void compose_step_up(Composer *c);        // it stays after all
// Nothing that comes by itself takes the keyboard away from what is being done, and nothing typed for one thing lands in another. What a
// letter has to ask (checking, seal_ask, asking) shows at once only while the person still waits for it. Else a message says it, with "Open",
// and its tab does; it comes forward when that is pressed, or when nothing is being done
void compose_speaks(Composer *c);
bool compose_busy(const Composer *c);     // something is being done that is not this letter; NULL: any
bool compose_typing(Composer *c);         // the person has gone on writing in it since he sent it, and is at it
void compose_early(Composer *c, UI *ui);  // in a question that came by itself: keys meant for what was there a moment ago go nowhere
void compose_unsent(Composer *c);         // it was to go, and lies here: compose_speaks, whatever has been pressed
Composer *compose_aside(Draft *d);        // compose_open, but as a tab, and nothing else changes
double sent_undoable(void);               // compose_send.c: when the last letter was sent, if undoing now means that; else 0
void sent_undo(void);
void closed_check(void);                  // the same for "Kept in Drafts, Open again"
void sent_check(void);                    // the letter that "Sent to ..., Undo" speaks of went with its account
void sent_take_back(int outbox);          // opens a letter again that has not left, or says that it is too late
bool sent_opens(const Draft *d);          // it was taken back, and opens as soon as the disk has noted that
void letter_unquoted(Composer *c);        // the quotation is left out, and the pictures that only it shows
void compose_sender(Composer *c, int account, const char *identity); // with the signature; into another account draft and files move along. identity NULL: he stays who he is
void compose_leave(Composer *c, bool keep); // goes away; keep: the draft stays
bool compose_send_rest(bool waits);       // at the end of the program: what was sent goes. False: some of it needs a moment more; without waiting it stays, and the next start says so
bool compose_front(Composer *c);          // the one the keyboard means
bool compose_empty(Composer *c);
Id comp_id(Composer *c, const char *name);

// ── compose_split.c: its parts as strings ──────────────────────
void letter_split(const char *html, char **body, char **sig, char **quote); // malloc'd, never NULL
void letter_split_text(const char *text, char **body, char **sig, char **quote);
char *quote_sure(char *q);               // takes a quotation in plain text, and gives one that letter_split_text reads back whole
bool quote_answered(const char *q);      // in plain text: words of the person's own stand between its lines
char *quote_sure_own(char *q, const char *was); // the same for one that has been written into; was: before that. No word of the person's own becomes theirs
void letter_join(const char *body, const char *sig, const char *quote, Buf *out); // letter_split gives back the same; quote NULL: there is none
char *letter_kept(const char *html, bool *lost); // malloc'd: cleaned and closed, with all its looks; NULL: nothing in it, or it cannot be had, just now when lost
char *letter_seal_quote(const char *quote, bool *rough); // in our own mark, and closed; rough: packed or still so, because the box was lost: ask again
bool letter_is_blank_html(const char *html);
extern _Thread_local double letter_lost;               // letter_words is not asked before
extern bool (*letter_words)(const char *html, size_t n, Buf *out); // how HTML becomes text; tests let it fail
char *to_text(const char *html);         // all malloc'd
char *quote_to_text(const char *html);
char *quote_to_html(const char *text);
void lines_to_html(const char *text, Buf *out);

// ── compose_text.c: what the letter consists of ─────────────────
void letter_load(Composer *c);            // the draft into the editors
void letter_collect(Composer *c);         // and back
void letter_signature(Composer *c);       // of the identity in use, unless it was edited
void letter_plain(Composer *c, bool plain);
bool letter_as_it_came(const Composer *c, Editor *e);
bool letter_unread(const Composer *c);    // the box hung: what another program may have written has not been cleaned, and would go out as it came (857)
void letter_only_words(Composer *c);
char *letter_unread_part(const Composer *c, bool sig); // that, or NULL
void letter_cleaned(Composer *c, bool sig, const char *was, char *html); // a thread has done it. Takes html
bool letter_rough(const Composer *c);     // only its words are shown, and nobody has changed them yet
extern bool (*letter_looks)(Editor *e, const char *html, int n); // how HTML gets into an editor; the same
bool letter_has_format(Composer *c);
Identity *letter_identity(Composer *c);
bool letter_nobody(const Composer *c);    // the chosen sender is gone
void letter_writes(Composer *c);
void letter_answers_to(Composer *c);      // Reply-To of the sender, when he is another one or the letter is new
void letter_answers_known(Composer *c);   // the same for one that was kept
bool letter_answered(Composer *c);        // the person's own words stand in the quotation, too
void letter_unfold(Composer *c);
bool quote_edited(Composer *c);
char *fill_variables(const char *html, const Addr *to, const Identity *me); // {first name} and friends; malloc'd
void complete_view(Composer *c, UI *ui);  // ":smile" and ";name" under the caret; before the editor runs
void templates_view(Composer *c, UI *ui);
void spell_start(void);                   // loads the dictionaries, away from the interface
void spell_menu(Composer *c, UI *ui, Editor *e, Id id, Rect r);

// ── compose_photos.c: where an attached photo was taken ─────────
bool photo_waits(Composer *c, int i);     // file i is being looked at, or is from now on: it does not go up yet, and files_upload is called again
void files_bring(Composer *c, int i);     // compose_files.c: from the server, which then has it no more; files_upload when it is here
void photos_take_out(Composer *c);
const char *photos_untold(Composer *c, bool *can);
bool photo_put_back(Composer *c, int i);  // false: the file is not there any more
float photos_height(Composer *c, float width); // of the line that says so; 0: there is nothing to say
void photos_view(Composer *c, UI *ui, Rect r);

// ── compose_keep.c: letters survive a crash ─────────────────────
void keep_write(Composer *c);             // counts it: c->d.rev
typedef enum { KEEP_NEVER, KEEP_BUSY, KEEP_DONE, KEEP_FAILED } KeepState;
KeepState keep_state(int num);            // of what keep_write was given last
bool keep_reads(int num);                 // and it is only that the file is being read just now
int keep_bare(int num);                   // errno: it is kept, and one of its files has no copy. It counts on the original, which has to stay where it is
bool keep_works(void);                    // false: some open letter could not be kept
const char *keep_trouble(int num);        // why not, in words
bool keep_no_disk(int num);               // it is the disk that takes nothing
bool keep_asks(void);                     // not the disk but the keyring lets us wait
void keep_taken(int num, const char *mark); // a file was taken out: known from here on, as with Encrypt
void keep_seal(int num);                  // Encrypt was switched on: known from here on, before the copy that says so is written
void keep_instead(int num, char *old);    // the letter came out of this file, which stays until it is written again; takes the string
void keep_try_again(void);                // the keyring may be open by now
bool keep_has_old(int num);                // and it is there
bool beside_there(const Composer *c);     // the newer version, which is open, lies in Drafts still (Composer.beside)
void keep_drop(int num);                  // it was sent, closed or thrown away. Its copy goes as soon as what took its place is on the disk
void keep_leave(double seconds);          // the program ends: what cannot go within that time stays, and the next start sees to it
void keep_restore(void);
void keep_flush(double seconds);          // waits until everything is on the disk, but no longer than that: the keyring may be asking for its password
u64 keep_name(const Composer *c);         // what the server calls its draft just now: a new name with each version of it
bool links_wait(const Composer *c);       // it came back, and what it answers or was saved as is not loaded yet
bool links_find(Composer *c, bool now);

// ── compose_to.c: who it goes to ────────────────────────────────
Addrs *field_addrs(Composer *c, int field);
void field_commit(Composer *c, int field); // turns what was typed into tokens
int suggested(const char *typed, const Addr *v, int n); // what Enter and Tab take of these: -1, the typed words as they are
bool field_paste(Composer *c, int field, const char *s);
float field_view(Composer *c, UI *ui, int field, Rect r, bool draw); // returns its height
float label_width(Composer *c, UI *ui);   // of the words before these lines
float from_view(Composer *c, UI *ui, Rect r);
void addr_add(Addrs *a, const char *name, const char *email);
void addr_remove(Addrs *a, int i);
bool addr_better(const char *email, char *out, int n); // "ana@gmial.com" → "ana@gmail.com"
void recipient_stamp(Composer *c, UI *ui, Rect r);
Image *contact_photo(const char *email);
int recipients(const Composer *c);
void keys_view(Composer *c, UI *ui);      // sign and encrypt, and who has a key
bool has_key(const char *email);
const char *key_withdrawn(const char *email); // why there is none for him, if his certificate was withdrawn; else NULL
bool can_encrypt(const Composer *c, const Addr **missing);

// ── compose_bar.c: formatting ───────────────────────────────────
void format_view(Composer *c, UI *ui, Rect r);
void format_keys(Composer *c, UI *ui);
void link_open(Composer *c);
void link_view(Composer *c, UI *ui);
void table_view(Composer *c, UI *ui);
Editor *active_editor(Composer *c);

// ── compose_files.c: attachments and pictures ───────────────────
float files_height(Composer *c, float w);
void files_view(Composer *c, UI *ui, Rect r);
void files_pick(Composer *c, bool pictures);
void file_add_path(Composer *c, const char *path, bool in_letter);
void file_add_data(Composer *c, const void *p, size_t n, const char *type, const char *name, bool in_letter);
void file_remove(Composer *c, int i);
void files_from_text(Composer *c);        // pictures that were pasted with other words become files of the letter
void files_from_raw(Composer *c);         // those in what goes out as it came
void files_into(const Composer *c, Buf *html, void (*done)(Buf *html, bool whole, void *user), void *user); // its pictures into the HTML itself: for a template. Takes html; done comes at once, or when those have come that lie only on the server. whole: none is missing
void files_drop(Composer *c, UI *ui, Rect r);
void files_paste(Composer *c, UI *ui);    // takes ctrl+v when the clipboard holds a picture or files
bool file_as_it_was(Composer *c, int i); // true: it is fetched, for the one at its path has changed
void files_home(Composer *c);             // none of them is on the server any more: they are here, or on their way here
void files_for_seal(Composer *c);         // the same for a letter that is to be signed and goes now; its draft may keep them there
void whole_home(Composer *c);             // the letter that goes along whole becomes a file
void files_again(Composer *c);            // what has failed is tried once more
bool file_failed(const Composer *c, int i);
void files_from_elsewhere(Composer *c);     // those that lie in another account than the letter are fetched, and put into its own
void files_upload(Composer *c);           // those that are not there yet
void files_images(Composer *c);           // decodes what the letter shows
u64 files_total(const Composer *c);
const char *files_too_much(const Composer *c, bool *stops, char *out, size_t n); // in words, or NULL; stops: our own server does not take them
bool files_waiting(const Composer *c);
void letter_quote(Composer *c);           // has a long quotation cleaned and read by a thread, once
bool parts_coming(const Composer *c);     // what was pasted, or a template, has only its words so far
bool parts_lost(Composer *c);             // it will stay so: true once, and says so. Then it does not go out or away yet
int uri_list_paths(const char *s, size_t n, char ***out);
const char *compose_type_of(const char *name);

// ── compose_send.c: sending, now or later ───────────────────────
void send_try(Composer *c, i64 at);       // asks first when something looks wrong
void send_check(Composer *c);             // fills problems
bool send_early(const Composer *c);       // Send was pressed just now
void question_end(Composer *c, UI *ui, bool *open); // ui_modal_end for what sending has to ask
void not_held(UI *ui);                    // Ctrl+Enter that only repeats itself is none
void send_run(Composer *c, UI *ui);       // the questions, the postmark, waiting for uploads
void later_open(Composer *c, UI *ui, Rect anchor, bool remind);
void later_view(Composer *c, UI *ui);
void sent_now(Composer *c);               // over to the engine, and the letter leaves
void goes_note(Composer *c);              // the letter is about to go as it is now
void send_stays(Composer *c, bool asks);  // it does not go: it asks something, or the person has thought better of it
bool send_anew(Composer *c);              // it is another one by now, for somebody has gone on writing in it: it goes once more from the beginning (704)
void seal_view(Composer *c, UI *ui);      // compose_seal.c: asks for the passphrase
void pass_forget(Composer *c);            // the passphrase, once the letter has gone, or stays
const char *not_yet_words(const Composer *c); // why it could not go: still connecting, or the server has a problem
bool seal_letter(Composer *c);            // true: nothing to do, or done; else a thread is at it, or a question is showing
void seal_done(Composer *c);              // compose_send.c: go on
void send_goes_on(Composer *c);           // the same from before the seal: something had to be cleaned first
void advice_ask(Composer *c);             // cheap to call for every frame
void taking_add(Composer *c, int number, const char *mark, int account); // takes note of a draft_take_back
void open_take_back(Composer *c);          // no version that others could read is to stay on the server
About about_secret(const Email *e);      // only from what is here. ABOUT_NOTHING: as far as anybody can know who takes a file for what it says it is
bool about_open_so_far(const Email *e);    // nothing speaks against an answer in the clear yet: enough to offer one, never to send it
bool about_sealed_near(const Email *e);         // one of its files is called as an encrypted one, or a letter that it answers came encrypted: nothing that is found out later makes Reply fit for it
bool about_looking(const Email *e);        // that is under way
void about_learn(const Email *e);          // fetches what is missing for that; cheap when it is under way
void secret_begin(Composer *c, bool isnew);           // compose_seal.c: a new letter: Encrypt goes on by itself when it should and can
bool secret_waits(Composer *c);           // whether what it answers was encrypted is still being looked at
void secret_sends(Composer *c);           // before it goes
bool certs_wait(Composer *c);             // it is to be encrypted, and is still being found out whether somebody's certificate was withdrawn. For some seconds at most
typedef struct { const char *email, *name; char id[65]; bool mine; Withdrawn list; Doubt doubt; } CertUnsure;
typedef Vec(CertUnsure) CertsUnsure;
void certs_unsure(Composer *c, CertsUnsure *out); // those of whom that is not known and was not answered with "Send anyway", or who cannot be encrypted for; the writer among them
bool certs_left(Composer *c);
char **send_approved(Composer *c);        // what was answered with "Send anyway" about this letter as it is now. Copies, NULL at the end
void send_approved_free(Composer *c);
void send_problems_free(Composer *c);
void send_looks(Composer *c);             // it was to go, and something new has come up: looked at once more, and asked
void secret_look(Composer *c);            // the same later on, when recipients or the letter it answers have changed; cheap for every frame
const char *compose_secret_note(const Composer *c); // what to say when something encrypted is answered in the clear, or cannot be answered encrypted; NULL: nothing. Until the next frame
bool was_out(const Composer *c);          // the server may have had it unencrypted
bool open_reached(const Composer *c);
const char *open_left(Composer *c);       // compose_seal.c: while it is not certain that none is there, what to say; NULL: none is
const char *open_stays(const Composer *c); // the same, of one that the server will not delete
void encrypt_chosen(Composer *c);         // the person has decided on it, as it is now: the program never takes it off again
void encrypt_off(Composer *c);            // the person wants it off: asks first when something encrypted is answered or passed on
void off_view(Composer *c, UI *ui);       // that question
void encrypt_set(Composer *c, bool on);   // the only place that switches it: open copies on the server go away
bool advice_take(Composer *c);            // the user wants it
void waiting_open(UI *ui, Rect anchor);   // letters that have not left yet
void waiting_view(UI *ui);
typedef struct { char name[96]; i64 t; } When; // three bytes a letter in Georgian
int times_later(i64 now, When *out, int max);
int times_remind(i64 now, When *out, int max);
void time_words(char *out, int n, i64 t); // "Tomorrow 08:00", "Mon 28 Dec, 08:00"
bool mentions_attachment(const char *text);
bool parse_clock(const char *s, int *minutes); // "8", "8:30", "17.45", "5pm"

enum { LEAVE_CLOSE = 1, LEAVE_QUIT };
static inline Composer *of_user(void *user) { return compose_by_num((int)(intptr_t)user); }
static inline void *as_user(const Composer *c) { return (void *)(intptr_t)c->num; }
