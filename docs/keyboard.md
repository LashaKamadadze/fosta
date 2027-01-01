# Fosta by keyboard

What works in every view, and what does not yet. The table at the end is written
by `tests/app/keyboard/run.sh`, which walks through the real program with Tab;
run it again after a change (it takes a few minutes).

## Everywhere

| Keys | What they do |
|---|---|
| Tab, Shift+Tab | to the next and the last thing that can be used; round and round |
| Enter, Space | presses what has the focus |
| arrow keys | inside of lists, menus, segmented controls, sliders, the sidebar |
| Menu, Shift+F10 | the context menu of what has the focus, also from a button inside of a row |
| Escape | closes the topmost menu, list or dialog; the focus goes back to where it was |
| Page Up, Page Down, Home, End | scroll what one is in |
| Delete, Backspace | take a focused chip away |

- The ring shows only while the keyboard is used; a click takes it away.
- A menu opens with its first entry chosen when it was opened by keyboard. Letters jump to an entry; in long menus they filter.
- In a dialog Tab stays inside. What lies behind it can be neither reached nor pressed.
- "Delete for good" and its like never have the focus at first: Enter alone does no harm.
- When the focused thing disappears, Tab goes on from its neighbour.
- Single keys and sequences ("g i") work everywhere except while typing; those with Ctrl also then.

## Letters and mailboxes

The keys as they come. `?` shows them in the program, the page Shortcuts of the settings changes them, one by one or
all at once to those of Gmail or Vim. The full list is the table in `src/app/commands.c`.

| Keys | What they do |
|---|---|
| J, K, O, Escape | next and previous conversation, open, back |
| X, Ctrl+A | select one, select all |
| R, A, F, C | reply, reply to all, forward, new letter |
| E, Shift+E | archive; move to the inbox |
| Delete, # | delete, into the trash; Shift+Delete: for good |
| V, Shift+V | move to a mailbox, also of another account; copy to a mailbox, the letter then lies in both |
| Ctrl+Shift+\ | the day beside the mail: arrows left and right the days, up and down the events, Enter opens or begins one, E edits, Delete deletes, T today, Esc back to the letter |
| B | snooze: choose a time, or type one ("tue 8am") |
| S, P, L, M | star, pin to the top, label, mute |
| U, Shift+I, Shift+U | read or unread, read, unread |
| ! | report spam |
| Shift+O | in a window of its own |
| Ctrl+Z, Z | undo; Ctrl+Shift+Z: redo |
| /, Ctrl+K, ? | search, all commands, the list of shortcuts |
| G, then I S T D E B A | to the inbox, starred, sent, drafts, archive, snoozed, all mail |
| Ctrl+1, 2, 3 | mail, calendar, contacts |

`#`, `Z`, Ctrl+N, F5, Ctrl+Shift+F and Ctrl+Delete are always there beside the key that can be changed, unless something else
was put on them.

In the sidebar, on a mailbox that has the focus: Alt+Up and Alt+Down move it among its neighbours, Left and Right fold and
unfold, F2 renames. Alt+Up and Alt+Down also change the order of the rules in the settings.

## Writing

- Tab goes to the next field. Inside a list it indents, in a table it goes to the next cell (at the last it adds a row), in code it types spaces.
- In the settings (a signature, a template, the automatic reply) one Escape leaves the text, wherever the cursor is; the next one leaves the page.
- **The way out of a list, a table or code: Escape, then Tab or Shift+Tab.** The first Escape is only for that; a second one is for the
  window, as anywhere else. Shift+Tab leaves by itself where nothing is indented and in the first cell. A screen reader says so when it comes to the text.
- Ctrl+Tab is not used by the text; it belongs to the composer.

## Column widths

The lines between the columns are stops of their own: Left and Right move them by 16 pixels, with Shift by 64, Home and End as far as they go.
With the mouse: a double click gives back the standard width, Escape while the button is held the one from before.

## Walked

Every view with Tab alone. "Stops" is how many things Tab comes to; a view that lies over others counts its own only.

<!-- walk -->
| View | Stops | What is missing |
|---|---|---|
| Mail, three columns | 13 | nothing |
| Mail, narrow window | 6 | nothing |
| Menu of a letter | 23 | nothing |
| Search | 13 | nothing |
| All commands | 1 | nothing |
| Shortcuts | 2 | nothing |
| A letter | 35 | nothing |
| A letter with a file | 45 | nothing |
| A newsletter | 36 | nothing |
| Find in the letter | 35 | nothing |
| Headers and source | 3 | nothing |
| Print | 4 | nothing |
| A picture from a letter | 3 | nothing |
| Move to | 1 | nothing |
| Snooze | 1 | nothing |
| Snooze, pick a date | 6 | nothing |
| The day beside the mail | 18 | nothing |
| The day over the letter | 5 | nothing |
| Its small month | 3 | nothing |
| Event about a letter | 23 | nothing |
| Letter in its own window | 21 | nothing |
| Composer | 31 | nothing |
| Composer, reply | 31 | nothing |
| Composer in its own window | 28 | nothing |
| Emoji | 2 | nothing |
| Before sending | 2 | nothing |
| Calendar, week | 18 | nothing |
| Calendar, month | 16 | nothing |
| Calendar, agenda | 17 | nothing |
| Event card | 11 | nothing |
| New event, quick | 3 | nothing |
| Event editor | 18 | nothing |
| Contacts | 53 | nothing |
| Contact editor | 15 | nothing |
| Photo of a contact | 3 | nothing |
| Names in an unknown character set | 3 | nothing |
| Settings, General | 16 | nothing |
| Settings, Look | 17 | nothing |
| Settings, Accounts | 7 | nothing |
| Settings, Writing | 9 | nothing |
| Settings, Reading | 9 | nothing |
| Settings, Notifications | 22 | nothing |
| Settings, Rules | 13 | nothing |
| Settings, Labels | 19 | nothing |
| Settings, Templates | 7 | nothing |
| Settings, Automatic reply | 10 | nothing |
| Settings, Shortcuts | 33 | nothing |
| Settings, Privacy | 14 | nothing |
| Settings, About | 8 | nothing |
| Adding an account | 4 | nothing |
| Lock screen | 2 | nothing |
| First welcome | 4 | nothing |
| First welcome, by hand | 9 | nothing |
<!-- end -->
