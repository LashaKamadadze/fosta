// What the contacts' own files share. Everybody else uses app.h.
#pragma once
#include "app/app.h"

// ── Without the interface: contacts_data.c ──────────────────────
Contact *contact_copy(const Contact *c);       // deep, but the photo is shared
void contact_free(Contact *c);
void photo_free(Image *im);                    // after this frame, which may have drawn it already
void field_add(void *fields, const char *label, const char *value); // any Vec(Field)
u32 contact_letter(const Contact *c);          // where it stands in the list: upper case; '#', at the end, for the rest
int contact_matches(const Contact *c, const char *words); // each word somewhere in it; digits also in phone numbers. 0: no, 1: as it is written, 2: only in the other alphabet
// The same for many people with every letter typed: contact_hay once for each of them, sought_begin once for what is typed
typedef struct { char *low, *digits, *folded; } SoughtWord;
typedef Vec(SoughtWord) Sought;
void contact_hay(const Contact *c, Buf *out);  // adds what hay_matches looks through
void sought_begin(const char *words, Sought *out);
void sought_end(Sought *s);
int hay_matches(const char *hay, const Sought *s);
const char *contact_label(const char *label, const char *fallback); // "home" → "Home", translated
void phone_plain(const char *s, char *out, int n); // digits and a leading +
bool birthday_parse(const char *s, int *out);  // "24 May 1990", "24 May" → yyyymmdd, mmdd; "" → 0
void birthday_text(int b, char *out, int n);
int birthday_age(int b, int year, int month, int day); // years on that date, -1 without a year
int birthday_days(int b, int year, int month, int day); // until the next one
bool contacts_alike(const Contact *a, const Contact *b); // probably one person: when in doubt, not
typedef struct { int *v; int n; } Twins;       // ids of one person
int contacts_twins(const Contact *const *c, int n, Twins *out, int max, Arena *a); // on any thread; everybody in one is like everybody else in it
Contact *contacts_merged(const Contact *const *c, int n); // the first one leads; everything the others know is added

// ── Files of other programs: contacts_table.c ───────────────────
bool contacts_file(const char *path);          // by its ending: .vcf, .csv, .tsv, .ldif
bool contacts_bring(const char *path, char err[256]); // contacts_import for all of them
void *contacts_bring_read(const char *path);              // the part of it that may take seconds, for a worker; then
void contacts_bring_at_hand(const char *path, void *read); // before contacts_bring asks for this path. NULL, NULL: what nobody asked for goes
// Of a vCard file that does not say its character set, contacts_set.c: contacts_read_in(read)->unsure, and the same file read in this one
ContactFile *contacts_read_in(void *read);
void *contacts_bring_read_as(const char *path, const char *set);
void contacts_read_drop(void *read);
// True: one of them is unsure, so the person is asked, and `then` runs with the answer: another read is in its place, or path is "" and read NULL
// because it is to be left out. It may have to be asked again about the next one
bool contacts_set_ask(char **paths, void **read, int n, void (*then)(void *user), void *user);
const char *contacts_set_said(UI *ui, const char *name); // of a file of this name: that it does not say its set, and what to do
const char *contacts_set_pick(UI *ui, Id id, Rect r, const char *set); // the choice of it; NULL: none was made
void contacts_left_question(void);             // the same of an import that was cut short
void contacts_bring_files(int account, char **paths, int n); // as if they had been chosen, for this account
void contacts_set_question(void);              // the dialog; once per frame
// What contacts_bring did since this was asked last: "Imported 2 contacts, 3 were there already. 1 line had no name, address
// or number." Everything that was left out is in it. out NULL: only begins to count anew
void contacts_brought(char *out, int n);
typedef struct { int lines, exchange; } TableLeft; // lines without a person in them, addresses of an Exchange server
bool contacts_table_cards(const char *data, size_t size, bool ldif, Buf *out, TableLeft *left); // rewritten as vCards

// ── The view ────────────────────────────────────────────────────
void contacts_show(int contact);               // opens the view with this one
void contacts_group_menu(UI *ui, Id owner, int contact); // membership, as a menu
void contacts_ask_name(int group);             // a dialog for the name of a group; 0: a new one
void contacts_ask_name_with(int contact);      // a new group with this one in it
void contacts_dialogs(void);
bool contacts_only_read(const int *ids, int n); // somebody shares one of these with us only to read: says so
void contacts_delete(const int *ids, int n);
void contacts_merge(const int *ids, int n);
void contacts_twins_open(void);
bool contact_in_group(int contact, int group);
bool contact_fits_group(int contact, int group); // both of one account: a group cannot name anybody of another
void contact_set_group(int contact, int group, bool in); // does nothing for one that does not fit
void write_to(const char *name, const char *email);
void see_all_mail(const char *email);

void phone_icon(UI *ui, float x, float y, Color c); // 16 x 16

// ── Choosing and cropping a photo: contacts_photo.c ─────────────
void photo_choose(void (*done)(Image *im, void *user), void *user); // im belongs to the receiver
void photo_drop(const char *uris, size_t n, void (*done)(Image *im, void *user), void *user); // from a file dragged in
void photo_view(void);                         // the dialog; once per frame
bool photo_open(void);
bool photo_reading(UI *ui);                    // one has been read for so long that it should be seen
bool photo_pending(void);                      // one has been chosen, and it is not decided yet how it stands in the stamp
void photo_close(void);                        // the one who asked for it is gone; a file chosen later is left alone
Image *photo_cut(const Image *im, float cx, float cy, float zoom, int w, int h); // the middle at cx, cy (0..1); zoom 1 fills
