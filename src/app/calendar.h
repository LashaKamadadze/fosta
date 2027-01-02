// What the calendar's own files share. Everybody else uses app.h.
#pragma once
#include "app/app.h"

// ── Days and clock times: calendar_date.c ───────────────────────
typedef int Day; // days since 1 January 1970, a date without a clock or zone
enum { DAY_MIN = 60 * 24 };
Day day_make(int y, int month, int d);          // month may run over 12 or under 1
void day_split(Day d, int *y, int *month, int *dom);
int month_length(int y, int month);
int day_weekday(Day d);                         // 0 Monday .. 6 Sunday
int day_week_number(Day d);                     // ISO 8601
Day day_add_months(Day d, int n);               // 31 January and one month: 28 or 29 February
Day week_first(Day d, bool monday);
Day month_first(Day d);
Day day_of(i64 t, const char *zone, int *minute); // the date in a zone, and the minute of the day; zone NULL: here
i64 day_at(Day d, int minute, const char *zone);  // the moment a clock shows it; minute may leave the day
Day today(void);
const char *weekday_name(int weekday);          // translated
const char *weekday_short(int weekday);
const char *month_name(int month);              // 1..12
const char *month_short(int month);
void clock_text(char *out, int n, int minute);  // "14:05", or "2:05 pm"
void clock_brief(char *out, int n, int minute); // "14:05", or "2 pm" on the hour
void range_text(char *out, int n, int from, int to); // "14:00 to 15:30", "2:00 to 3:30 PM"
void day_text(char *out, int n, Day d, bool weekday); // "Thu 24 Dec", with the year when it is another one
void day_text_long(char *out, int n, Day d);    // "Thursday 24 December"
void length_text(char *out, int n, i64 minutes);// "1 h 30 min"

// Where an event lies on the planner. All-day events count whole dates, their
// last day included; others have the minutes a wall clock shows.
typedef struct { Day first, last; int from, to; bool all_day; } Span;
Span span_of(i64 start, i64 end, bool all_day, const char *zone);
void span_text(char *out, int n, Span s);       // "Thu 24 Dec, 14:00 to 15:30"
void span_times(Span s, bool all_day, const char *zone, i64 *start, i64 *end);

// ── Laying out: calendar_layout.c ───────────────────────────────
typedef struct { int from, to; int col, cols, span; int tag; } Slot; // minutes in; column, columns, width in columns out
void slots_layout(Slot *s, int n, int min_len); // sorts by start; events that overlap sit side by side
typedef struct { Day first, last; int row; int tag; } Bar;
int bars_layout(Bar *b, int n);                 // sorts; returns how many rows
int snap(int minute, int step);                 // to the nearest

// ── Repeating: calendar_repeat.c ────────────────────────────────
typedef struct {
    int freq;       // 0 never, 1 day, 2 week, 3 month, 4 year
    int every;      // 1: each
    u32 days;       // weekly: bit 0 Monday
    int by;         // monthly: 0 the same date, 1 the nth weekday, 2 the last weekday
    int end;        // 0 never, 1 on `until`, 2 after `count`
    Day until;
    int count;
    bool custom;    // says more than the editor can show; the text is kept as it is
} Repeat;
void repeat_parse(const char *rrule, Day start, Repeat *r);
void repeat_write(const Repeat *r, Day start, bool all_day, const char *zone, char *out, int n); // "" for never
void repeat_text(const Repeat *r, Day start, char *out, int n); // "Every 2 weeks on Tuesday and Friday, until 3 June"

// ── Plain words: calendar_words.c ───────────────────────────────
typedef struct {
    bool has_date, has_time, has_end;           // has_end: `to` or date_to was said
    Day date, date_to;
    int from, to;                               // minutes; `to` may pass midnight
    bool any_day;                               // the rule goes by week, on whichever day it begins
    char rrule[160], title[256], place[128];
    char guests[256];                           // addresses, separated by commas
} Said;
void words_parse(const char *s, i64 now, const char *zone, Said *out); // what is not understood is the title
bool words_when(const char *s, i64 now, const char *zone, Said *out);  // only a time: false if anything is left over

// ── State the views share: calendar.c ───────────────────────────
typedef enum { CAL_DAY, CAL_WEEK, CAL_MONTH, CAL_AGENDA } CalMode;
typedef struct {
    CalMode mode;
    Day day;                    // where the keyboard is; the period shown holds it
    int week_days;              // columns of the week view: 7, or 3 when there is little room
    // Turning the page: the old one leaves while the new one comes
    Day from_day; CalMode from_mode;
    int turn;                   // -1 or 1: the direction; 0 with `turned`: another way of looking, faded in
    double turned;              // when it began, 0: at rest
    float turn_from;            // how far the new page was away, in pages
    float pan;                  // pages follow the fingers, in pixels to the right
    bool across;                // the page moves with the fingers from side to side, a month too
    // The chosen event
    int event; i64 occurrence;
    Rect chosen_at;             // where it was drawn last
    double reveal;              // show its card as soon as it lies still; until when to wait for that, 0: no
    Rect new_at;                // the button that makes a new one
    float hour_h;               // height of an hour
    char zone2[64];             // the second time zone column, "" for none
    int hour_to; bool hour_wanted; // grid_scroll_to
    bool strip_open;            // all of the all-day events, not only the first few
    bool ready;
    // The column beside the mail is a planner of its own: calendar_beside.c lends it to `cal` while it is drawn
    bool beside;
    bool pick;                  // the name of the day was pressed: which day shall it be
    const CalEvent *asked;      // the invitation that is being read: it stands out
    bool asked_only;            // the calendar does not have it like that, and it is shown among what is there
    Id chosen_id, day_id;       // of the chosen event and of the day, for screen readers
} CalView;
extern CalView cal;

typedef struct { CalEvent *e; i64 start, end; Span span; Color ink; int says; } Item; // one occurrence, ready to draw
int items_between(Day first, Day last, Item **out);   // all of them, by the time here, whole days first
int items_drawn(Day first, Day last, Item **out);     // as many as can be drawn: of a day with thousands the first ones
int items_left(Day d);                                // how many of this day items_drawn left out // by day, whole days first, then by start; frame arena. with cal.asked, where the calendar does not have it
int items_left_met(Day d);                            // those of them that were not declined
void cal_setup(void);
void cal_go(Day d, CalMode mode);               // turns the page when the period changes
void cal_period(Day d, CalMode mode, Day *first, Day *last);
Day cal_next_period(Day d, CalMode mode, int n);
typedef struct { Day day; float shift; } Page;  // shift in pages: 0 in place, 1 the next one over
int cal_pages(float size, Page out[2]);         // what is in sight while a page turns; the first one is live
bool cal_in_strip(const Item *it);              // above the hours: all-day events and those of a day and more

// Colours: every calendar writes with its own pen
Color cal_pen(const CalEvent *e, float strength); // for words on its wash of this strength, 0: on paper; at least 4.5 to 1
Color cal_wash(const CalEvent *e, float strength); // its blot under them, opaque
extern const u32 cal_inks[8];
Color cal_tint(u32 color);                      // the plain ink, for ticks and boxes
Color ink_tint(u32 color, bool dark);           // calendar_ink.c: the same without a window
Color ink_wash(u32 color, Color sheet, bool dark, float strength);
Color ink_on(u32 color, Color ground, Color text, bool dark);
typedef enum { LOOK_NORMAL, LOOK_WAITING, LOOK_MAYBE, LOOK_DECLINED } EventLook;
EventLook event_look(const Item *it); // e, start and says: this one of a series may have another answer than the others
const char *event_title(const CalEvent *e);
const char *event_place(const CalEvent *e);     // in short, NULL without one; a web address is "Online"
TextStyle medium(UI *ui, Type t);               // the same size, a little stronger
void heading_text(UI *ui, Rect r, const char *s);  // the title of a dialog, for eyes and for screen readers
void label_struck(UI *ui, TextStyle st, Rect r, Color c, const char *s, bool struck);

bool cal_can_edit(const CalEvent *e);
void cal_choose(const Item *it);
bool cal_is_chosen(const Item *it);
void items_left_say(UI *ui, Id id, Rect r, Day d, int align); // "4401 more", if there are so many that they are not all drawn
void cal_drawn(const Item *it, Rect r);         // remembers the place of the chosen one
void cal_open_card(const Item *it, Rect anchor);
Rect cal_aside(UI *ui, Rect r, float w, float h); // calendar_card.c: where something so large hangs from, for r not to lie under it
void cal_menu(const Item *it);                  // at the pointer
void cal_quick_open(Rect anchor, const Span *s); // the small "what and when" sheet; s: drawn by hand, or NULL
bool cal_quick_span(Span *s);                   // what it is about to make, to show it in place
const char *cal_quick_title(void);              // and what it is called so far, "" at first
void cal_quick_view(void);                      // calendar_quick.c
Span said_span(const Said *w, const Span *base); // fills in what was not said
void said_rule(const Said *w, Span s, char *out, int n); // its rule for an event at s
CalEvent *event_from_said(const Said *w, const Span *base, int calendar);

// Changing: calendar_change.c. A repeating event asks which ones
void cal_move(const CalEvent *e, i64 occurrence, Span to);
void cal_delete_event(const CalEvent *e, i64 occurrence);
void cal_save_event(CalEvent *e, i64 occurrence, bool invite); // takes over e. invite: its guests are to hear of it, from us
void cal_duplicate(const CalEvent *e, i64 occurrence);
void cal_change_dialogs(void);
void cal_answer_ask(const CalEvent *e, i64 day, int status, const char *note); // an answer to one of a series: only that one, or all?
bool cal_answer_anew(const CalEvent *e, i64 day, bool other, const char *note); // is this day no longer what was on the screen? Then its card is opened. other: it is known already
void cal_answer(const CalEvent *e, i64 day, int status, const char *note); // day 0: all of it. And says what became of it
bool cal_asking(void);                          // the question about a series is open
bool cal_answered(void);                        // false: the last one was closed without an answer, and nothing was done
Hears cal_change_hears(const CalEvent *e, i64 occurrence); // who gets a letter when this is saved, whichever ones of a series are meant
const char *cal_nowhere(void);                 // why there is none
int cal_default(void);                          // the calendar new events go to, 0: none

// For popups and menus: they are opened inside the scope of a page and drawn outside of it
static inline Id fixed_id(const char *name) { return hash_str(name) >> 2 | 1; }

// Something held by the pointer
typedef enum { HOLD_NONE, HOLD_NEW, HOLD_MOVE, HOLD_START, HOLD_END } HoldKind;
typedef struct {
    HoldKind kind;
    int event; i64 occurrence;
    Span was, now;
    Day grab_day; int grab_minute;
    bool moved;
    bool parked;                // let go, waiting at its new place for an answer
} Hold;
extern Hold hold;
void hold_begin(HoldKind kind, const Item *it, Span s, Day day, int minute);
void cal_set_text(Buf *b, const char *s);
void hold_end(Rect anchor);                     // let go: carries it out
void hold_cancel(void);                         // Esc: back where it was, and the rest of that press does nothing
bool hold_released(UI *ui);                      // the button went up in this frame
bool hold_item(const Item *it);                 // it is the one that is held
void item_hit(const Item *it, const Hit *h, Rect r); // clicks shared by all views

void cal_planner(UI *ui, Rect r, float radius); // the pages in r, turned by fingers and by cal_go
void cal_take_files(UI *ui, Rect over, Rect frame, float radius); // .ics files from another program
void cal_keys(UI *ui);                          // the arrows and the rest, for the planner that has the keyboard
void cal_event_from(const int *emails, int n, const Span *s); // calendar_beside.c: the form of a new event about this letter; s NULL: at the next half hour
const char *cal_letter_title(void);             // what the event would be called that the held letter becomes
void beside_show(Span s);                       // something was planned from the mail: the column goes there
void event_editor_uninvited(void);              // calendar_editor.c, right after it was opened: nobody has asked its guests, and Create does not do it either

void grid_view(Rect r);                         // calendar_grid.c: day and week
void grid_scroll_to(int minute);
void month_view(Rect r);                        // calendar_month.c
float month_height(Rect r);                     // of its days; in little room the chosen day's events stand below them
void agenda_view(Rect r);                       // calendar_agenda.c
bool agenda_step(int dir);                      // to the next event
void agenda_day_view(Rect r, Day d);            // one day of it

void today_ring(UI *ui, float cx, float cy, float radius, bool waves);
// A small month. shows: any day of the month in view, changed by its arrows. Returns a clicked day, or INT32_MIN
Day mini_month(UI *ui, Id id, float x, float y, Day *shows, Day picked, Day band_first, Day band_last, bool marks);
void mini_month_focus(UI *ui, Id id, Day d); // the keyboard goes to that day of it
enum { MINI_W = 212, MINI_H = 216 };

int cal_people_list(UI *ui, Id list, Rect r, const Addr *found, int n, int row); // calendar_editor.c: completion below a field
char *event_form_of(const CalEvent *e);                  // calendar_editor.c: a new event, as a form that can come back
char *cal_quick_form(void);                              // calendar_quick.c: what is written in the small one, or NULL
bool cal_quick_is_open(void);
void event_editor_typed(void);                           // calendar_editor.c, right after it was opened
bool event_invited(const CalEvent *e);                    // somebody else asked me to come
bool email_is_mine(const char *email);
float event_card_height(const CalEvent *e, bool said, float w);     // calendar_card.c
void cal_card_view(void);                                // the card of the chosen event
void calendar_show(i64 when);                            // a moment, or a Day
void calendar_show_event(int id, i64 start, bool all_day); // goes there and shows its card; id 0: only the day
int imported_first(i64 *at);                             // the event that calendar_imported would show, 0: none
void calendar_imported(void);                            // after cal_import: shows what came with the file
void events_said(int fresh, int newer, int known, char *out, int n); // "Imported 2 events, 3 were there already", from what cal_brought counted
bool calendar_command(Cmd c);

void calendar_start(void);                               // calendar_remind.c
void reminders_away(void);                               // Fosta is locked: those that still stand there say no more than that there is something
// When a guest is busy, as far as the account's server or a shared calendar tells: calendar_busy.c. Asks on the first
// call and draws the window again when the answer is here. *out is good until the next call
enum { GUEST_UNKNOWN = -1, GUEST_ASKED = -2 };
int guest_busy(int account, const char *email, i64 from, i64 to, const Busy **out);
