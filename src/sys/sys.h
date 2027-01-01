// The desktop around us: D-Bus, spoken directly.
#pragma once
#include "base/base.h"
#include "draw/image.h"

void sys_no_dumps(void); // first thing in main: a crash leaves no core dump, which would hold passwords and letters; FOSTA_DEBUG=1 allows it
void self_lock(void);    // next, before there are other threads: takes from the program what it never needs (self.c); box_holds().self says whether it did
void self_fence(const char *const *folders, int n); // later, still before other threads: from now on it writes nowhere but in these. See write_chosen in base.h
void sys_outside(void (*fn)(void *user), void *user); // runs fn on a thread without that lock, and waits: for starting programs, which would inherit it
bool bus_start(void); // connects to the session bus and joins the loop; the rest does nothing without it
void sys_stop(void);  // before leaving: takes the tray icon away, closes every connection, frees everything

// Our own pictures, square: the program's icon; the stamp for the tray, its print in ink, or in post yellow when there is
// unread mail. They belong to a small cache: use them at once, do not free them
typedef enum { BRAND_APP, BRAND_TRAY, BRAND_TRAY_UNREAD } Brand;
const Image *brand_image(Brand what, int px); // 64 for the tray, 128 for a notification

// Notifications. actions: "id", "Label", ..., NULL. fn(id) runs on a click ("default" for the body), with an activation token
typedef struct { const char *title, *body; const Image *icon; const char *const *actions; const char *sound; bool resident, urgent; int replaces; void (*taken)(void *user); } Note; // taken: runs once the person's desktop has it, and never if it does not take it
int notify(const Note *n, void (*fn)(const char *action, const char *token, const char *reply, void *user), void *user);
void notify_close(int id);
bool notify_there(int id); // nobody has closed it yet, as far as we were told

// title and body are plain text, never markup: they may come from a stranger. A "reply" action asks for its text in the
// notification where that is offered (reply is the text); elsewhere it is a button, and reply is NULL. An action "default"
// is added if missing. replaces: an id from before, which is kept. token may be NULL. Strings live as long as the callback

// Tray (StatusNotifierItem and com.canonical.dbusmenu)
typedef struct { const char *label; int id; bool separator, disabled, checked; } TrayItem;
void tray_show(const Image *icon, const char *tooltip, bool attention);
void tray_menu(const TrayItem *items, int n, void (*fn)(int id, void *user), void (*activate)(const char *token, void *user), void *user);
void tray_hide(void);
bool tray_visible(void); // something shows it: only then may closing the window leave the app running in the tray

// Secrets: in the Secret Service (the desktop's keyring). Only where no such service exists at all, neither running nor
// startable, and none ever had anything of ours, in a private file (mode 0600). Never the one silently for the other: a
// keyring that refuses, stays locked, does not answer or has not started yet makes the call fail, and secret_why says so.
// Blocking and thread-safe
typedef enum { SECRET_SERVICE, SECRET_FILE, SECRET_NOWHERE, SECRET_UNKNOWN } SecretStore; // unknown: cannot be told just now
SecretStore secret_store(void); // where a new secret goes; unknown: nowhere just now, the keyring does not answer or is not running
bool secret_set(const char *account, const char *kind, const char *value); // false: not saved anywhere, what was there before is still there
// A key that is made once: value counts only if there is none yet. *stands (malloc'd) is the one that is there then, read back: another process may have been
// quicker. false: none is there for certain
__attribute__((weak)) bool secret_make(const char *account, const char *kind, const char *value, char **stands);
// Between the two nobody else changes anything, no thread and no other process of ours; the calls in between are made as ever. false: not to be had, nothing is held.
// Weak: tests of single modules go without
__attribute__((weak)) bool secret_hold(void);
__attribute__((weak)) void secret_release(void);
char *secret_get(const char *account, const char *kind); // malloc'd; NULL if absent, or if it cannot be read
void secret_del(const char *account, const char *kind);  // secret_why() is set if it could not be done
typedef enum {
    SECRET_READ,
    SECRET_ABSENT, // surely not there: a new one may be made
    SECRET_LATER,  // cannot be told: locked, no answer, no chip, a file that does not open, or a newer one is somewhere else. It may well be there, so nothing takes its place
} SecretStatus;
char *secret_read(const char *account, const char *kind, SecretStatus *status); // like secret_get, and says why there is none
SecretStore secret_where(const char *account, const char *kind); // where this one lies; never asks to unlock
bool secret_unlocked(void); // secrets can be read now without a question to the person; false also while somebody else is asking
// The keyring came or went, or something in it was locked or unlocked: ask secret_unlocked, on a thread, and try again
// what waited. fn runs in the loop; each call adds one
void sys_on_keyring(void (*fn)(void *user), void *user);
// Why the last secret_ call of this thread failed: a sentence to show, translated; "" if it did not. Valid until the next one
const char *secret_why(void);
bool secret_full(void); // and that was because the disk is full
bool secret_file_shut(void); // or because the file does not open: see secret_begin_anew
// What keeps them from somebody who has the disk: the keyring's password; a file sealed by this computer's security chip;
// or a file whose key can be made from the disk itself, so that only encryption of the whole disk protects it. Up to 0.3 s
typedef enum { GUARD_KEYRING, GUARD_CHIP, GUARD_DISK_ONLY } SecretGuard;
SecretGuard secret_guard(void);
// Secrets from before a service appeared stay in the file until asked to move; one that is set anew moves by itself.
// true: some are in the file and a service is there, so offer it. secret_migrate moves them all; false: something failed,
// and the file is still whole
bool secret_can_migrate(void);
bool secret_migrate(void);
// The file does not open: its security chip cannot be used now, or it is damaged or from another computer. Nothing is saved there then, for it may hold what nobody else has.
// secret_begin_anew keeps it under another name, and the next one begins empty. Only after a question
typedef enum { ANEW_DONE, ANEW_NO_NEED, ANEW_FAILED } Anew; // no need: it opens again, and nothing was done. failed: nothing has changed, and secret_why says why
bool secret_file_stuck(void);
// Some were put into a keyring, and none is running. Should it never come back, secret_without_keyring forgets what was in it (they have to be typed again), and new ones go into
// the file as long as there is no service. Only after a question; no need: one is running
bool secret_keyring_gone(void);
Anew secret_without_keyring(void);
Anew secret_begin_anew(void);
// The service may ask for its password: then these calls last as long as the user takes, two minutes at most.
// Call them from a worker thread where that matters

// Settings portal, open and save dialogs, opening links
void portal_on_proxies(void (*fn)(bool sure)); // for http_ways_changed: the settings say that they changed, or (not sure) another portal is there
char *portal_proxies(const char *url); // for http_ask_desktop (net/net.h), from any thread but that of the interface
int portal_color_scheme(void); // 0 no preference, 1 dark, 2 light
void portal_on_color_scheme(void (*fn)(int scheme, void *user), void *user);
// Each fn runs once, later. Cancelled: NULL (and n 0). Without a portal, opening gives n = -1: use another way in;
// saving and the folder give a new name in, and the path of, the download folder
void portal_open_files(bool many, void (*fn)(char **paths, int n, void *user), void *user);
void portal_save_file(const char *name, void (*fn)(const char *path, void *user), void *user);
void portal_choose_folder(void (*fn)(const char *path, void *user), void *user);
void open_uri(const char *uri, const char *token); // http, https, mailto, tel only
void open_path(const char *path); // with its program; what could run code (.desktop, .exe, scripts) is shown in its folder instead

// argc and argv are like main's, with argv[0] the program's name; paths are made absolute, file:// addresses become paths.
// An action from the desktop file arrives as "--action". fn runs later, from the loop; also call this without a bus
// One instance: true if we are the first. Otherwise our arguments went to the running one
bool single_instance(int argc, char **argv, void (*fn)(int argc, char **argv, const char *token, void *user), void *user);
bool instance_silent(void);            // single_instance said no because the first one is there and does not answer: it may hang
void instance_say(const char *text);   // then, to the person: in a notification, and where it was started
char *uri_to_path(const char *uri); // the path of a file:// address with its %20 and so on, or NULL: not one of this machine; malloc'd
bool autostart_get(void);
void autostart_set(bool on, bool hidden);

// Another program: by its name in PATH, no shell, none of our open files, signals as usual, a session of its own.
// env NULL: ours. false: it could not be started
bool sys_spawn(char *const argv[], char *const env[]);

// What happens around us. fn runs in the loop; each call adds one
void sys_on_network(void (*fn)(bool up, void *user), void *user); // up or down, and up again when we moved to another network
bool sys_network_up(void); // there is a way out; true if it cannot be told
void sys_on_wake(void (*fn)(void *user), void *user);  // the machine slept and is back: connections are stale
void sys_on_clock(void (*fn)(void *user), void *user); // the clock or the time zone was changed: dates must be written anew
