# Driving Fosta without a screen

    fosta --demo --headless script.txt [--size 1536x960] [--scale 2] [--theme light]

`--headless -` reads the script from standard input. The window exists only in
memory. Settings, data and cache go to a new directory in /tmp, never to your
own; to use a home you prepared, set `XDG_CONFIG_HOME` (and the data and cache
ones) and `FOSTA_HOME_OK=1`. `FOSTA_LOG=1` shows what the program logs, the time
to the first frame included. The exit code is 1 when a command fails, with
`file:line: what went wrong`.

One command a line; empty lines and lines beginning with `#` are skipped. A
place is `X Y` in logical pixels or a name in quotes, `"Archive"`, optionally
followed by its role: `"Archive" button`. Names are what a screen reader would
hear: the label of a button, the tooltip of an icon button, "Sender, Subject"
of a row in the list; a field is named by its label ("Your email address"), not by
the example in it. The exact name wins, then the first that begins with it.
After a name the next word is taken for a role: before a path that does not begin
with `/` the role has to be there (`drop "Archive" treeitem old.eml`).
A named thing may take up to a second to appear.
`FOSTA_PATIENCE=5` makes that five seconds, for every `expect`, `absent` and `check` too.

| Command | What it does |
|---|---|
| `wait MS` | lets the program run: timers, animations, the demo engine |
| `key COMBO ...` | `ctrl+k`, `shift+tab`, `enter`, `esc`, `g i` (two keys), `?` |
| `held KEY N` | a key that stays down: pressed once, then N repeats |
| `type TEXT` | the rest of the line, letter by letter |
| `click PLACE` | also `rclick`, `mclick`, `dclick` |
| `hold ctrl shift` | modifiers held during clicks from now on; `hold` alone lets go |
| `move PLACE` | the pointer only, for hover |
| `drag PLACE PLACE` | press, move in ten steps, let go |
| `dragover PLACE PLACE` | the same without letting go; `release` ends it |
| `scroll PLACE DX DY` | one step of a wheel, in pixels |
| `swipe PLACE DX DY` | the same with two fingers on a touchpad, smoothly; with `hold` at the end the fingers stay down until `lift` |
| `drop PLACE PATH` | a file dragged in from another program; `dropover` does not let go |
| `lands PLACE PATH`, then `arrives` or `fails` | a file is let go of (or `lands PLACE text/plain WORDS`), and its data comes only later, or not at all; `arrives 1`: that of the first one that landed |
| `clip MIME PATH` | puts a file on the clipboard |
| `source PATH` | writes the open letter, as it came, to a file |
| `window N` | the commands after it go to the N-th letter in a window of its own; `window 0`: to the main window |
| `size W H SCALE` | resizes the window |
| `theme dark` or `light` | |
| `cmd NAME` | runs a command: `archive`, `reply-all`, `go-calendar`, ... (first column of the table in src/app/commands.c) |
| `expect "NAME"` | fails unless it is showing within a second |
| `absent "NAME"` | fails if it is still showing after a second |
| `check WHAT VALUE` | fails unless the state becomes this within a second: `open yes`, `cursor no`, `selected 2`, `writing 1` (letters), `written beside` (in a window of its own) or `inside`, `answers Ana` (whom it goes to: the name begins so, or the address), `view calendar`, `box Inbox`, `search from:ana`, `theme dark`, `undo Archived` (what undo would take back begins so), `letter The labels` (the open conversation begins so), `at ...` (the row of the cursor), `list top` or `scrolled`, `windows 2`, `settings open`, `palette closed` |
| `shot FILE.png` | a picture of the window |
| `print TEXT` | prints TEXT and the state: open thread, cursor, selection, mailbox, search, view, letters being written, what undo would undo |
| `saved` | waits until the small files that are on their way to the disk by now lie there, however slow it is; what would be written only some moments later is not waited for |
| `cpu MS` | does nothing for so long and prints the processor time used and the frames drawn |
| `quit` | |

Animations are real: `wait 250` before a `shot` that should show the end state.

Without `--headless`, `--demo` makes folders of its own in `$XDG_RUNTIME_DIR/fosta-open` and takes a copy of the settings; the person's own stay
untouched. With `--headless` it uses the home of the run.
