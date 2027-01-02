// Settings: ~/.config/fosta/settings, "key = value" lines a person can edit.
#pragma once
#include "base/base.h"
typedef struct {
    int theme;             // 0 system, 1 light, 2 dark
    int density;           // 0 roomy, 1 normal, 2 compact
    int accent;            // 0 post yellow, then as in accents[] of prefs.c
    int preview_lines;     // 0..3
    int layout;            // 0 three columns, 1 list over letter, 2 list only
    float text_scale;
    int reading_font;      // 0 sans, 1 serif, 2 mono
    bool threads, newest_first, split_inbox, reduce_motion, group_by_date, show_stamps;
    int images;            // 0 ask, 1 always, 2 never
    bool withdrawn;        // look whether certificates were withdrawn: their issuers' lists may be loaded
    bool clean_links;
    int receipts;          // 0 ask, 1 always, 2 never
    double undo_send;      // seconds
    int mark_read;         // seconds, -1 by hand
    int after_action;      // 0 next, 1 previous, 2 back to the list
    bool notify, notify_sound;
    int notify_shows;      // 0 only that there is new mail, 1 sender and subject, 2 the first words of the letter too
    int quiet_from, quiet_to; // minutes of the day, -1 off
    bool tray, start_hidden, spell, markdown, dark_letters, photo_place; // photo_place: taken out of attached photos
    int clock, week_start; // 0 as is usual for the language and the country, 1 24 hours, Monday, 2 AM and PM, Sunday
    bool clock24, week_monday; // what comes of them; not in the file
    char spell_langs[128]; // "en_US,ka_GE"
    char keys[32];         // preset: default, gmail, vim
    int swipe_left, swipe_right; // CMD_*
    char language[8];      // "", "en", "ka"
    int side_w, list_w;    // column widths
    bool lock_on_idle; int lock_minutes;
    char translate_cmd[256], summarize_cmd[256];
} Settings;
extern Settings cfg;
void settings_load(void);
void settings_save(void);          // soon, not at once
const char *tr(const char *english); // the interface language; unknown strings stay as they are
void time_short(char *out, int n, i64 t);   // "14:02", "Mon", "3 Dec", "Dec 2024"; to come: "Fri 09:00"
void time_long(char *out, int n, i64 t);    // "Thursday 24 December 2026, 14:02"
void time_relative(char *out, int n, i64 t);// "in 3 hours", "2 days ago"
void size_text(char *out, int n, u64 bytes);

// ── More, for whoever needs it ──────────────────────────────────
void settings_on_unsaved(bool (*fn)(const char *why)); // the file could not be written: said once in a run, and only when fn could show it (true)
void settings_now(void);           // write soon what is waiting; the window does not wait for the disk
bool settings_looks(void);         // it is about to: the file is being read for that
void settings_flush(void);         // write now what is waiting; also runs at exit
void settings_on_change(void (*fn)(void *user), void *user); // the file was edited outside, or a page of the settings changed something
// Anything that has no field above ("key.archive", "notify.box.12"): kept in the same file. NULL when absent, NULL removes
const char *setting_get(const char *key);
void setting_set(const char *key, const char *value); // saves soon
bool lang_is_ka(void);             // the interface speaks Georgian
const char *tr_month(int month, bool brief);  // 0..11, in the interface language
const char *tr_weekday(int day, bool brief);  // 0 Sunday .. 6 Saturday
void time_clock(char *out, int n, i64 t);   // "14:02", "2:02 PM"
void time_minutes(char *out, int n, int minutes); // the same for a minute of the day
void time_day(char *out, int n, i64 t);     // "Thursday 24 December", with the year when it is another one
void time_exact(char *out, int n, i64 t);   // "24 Dec 2026, 14:02"
// Senders whose pictures load without asking: addresses, or "@domain"
bool sender_allowed(const char *email);
void sender_allow(const char *email, bool on);
int sender_allowed_count(void);
const char *sender_allowed_at(int i);
// Notifications: may this mailbox of this account ring now? Knows the switch, quiet hours and what was silenced
bool notify_wanted(int account, int box);
bool quiet_now(void);
bool notify_silenced(int account, int box); // box 0: the account
void notify_silence(int account, int box, bool on);
int cache_limit_mb(void);          // of letters and attachments on this disk
void cache_limit_set(int mb);
void cache_limit_apply(void);      // tells the engine; after mail_init
void settings_forget(void);        // nothing is written any more (everything is being deleted)
void settings_anew(void);          // from the beginning, out of the folder that is ours now: see dirs_apart. What waits to be written is given up
const char *app_version(void);
void settings_changed(void);       // after changing cfg from anywhere: saves and tells the listeners
bool lock_enabled(void);           // a passphrase is set (lock.c); app.locked = lock_enabled() at the start
