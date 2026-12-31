# How Fosta is built

A map for whoever opens the source for the first time. One process, one interface
thread, no library but libc. How each
module is used stands in its header.

## Modules, from the ground up

| Directory | What it is | Leans on |
|---|---|---|
| `base` | memory, growable arrays, arenas, UTF-8, files, JSON, the event loop | libc |
| `crypto` | hashes, ChaCha20-Poly1305, AES, curves, RSA, X.509 | base |
| `net` | DNS, sockets, TLS 1.3, HTTP/1.1. Blocks: never on the interface thread | crypto |
| `draw` | a list of drawing commands, the rasteriser, picture formats, icons, stamps | base |
| `font` | which fonts there are, outlines, shaping, layout, the glyph cache | draw |
| `wl` | Wayland by hand: windows, buffers, keyboard, clipboard, drags; and a back end without a screen for tests | draw |
| `sys` | D-Bus by hand: portals, tray, notifications, keyring, screen reader; one instance; network and sleep | base, crypto |
| `ui` | an immediate-mode toolkit and the text editor | draw, font, wl |
| `html` | a letter from HTML or text to drawing commands. Never loads anything itself | draw, font |
| `pim` | formats: MIME, iCalendar, vCard, Sieve, OpenPGP, S/MIME, PDF, spelling, time zones | base, crypto |
| `mail` | the model (what the interface sees) and the engine (JMAP, sync, the store on disk) | net, pim |
| `app` | every view, the commands, settings, the composer | all of them |

`main.c` reads the options, `app.c` holds the running program together, `shell.c`
lays out the window, `commands.c` is the one table behind menus, keys and palette.

## Threads

| Thread | What it does | What it may touch |
|---|---|---|
| interface | the loop in `base/loop.c`: Wayland, D-Bus, timers, every view, the whole model | everything but the network and slow disks |
| worker, one per account | session, sync, sending what was done, writing the store | what stands under "worker" in `struct Acc` (`mail/jmap.h`) |
| push, one per account | listens to the server's EventSource | `Acc.pushed`, under `Acc.mu` |
| pool, up to 3 per account | bodies, attachments, uploads | the queue of jobs, under `Acc.mu` |
| web, up to 3 | pictures in letters, unsubscribing, setting up an account | its own queue |
| painters | paint tiles of one frame; the interface thread waits for them | the command list, only reading |
| reader's workers, up to 3 | decode pictures and PDF pages, check signatures | the job they were given |
| short-lived ones | keyring calls, name lookups, spelling dictionaries, sealing letters | their own argument |

Three rules keep this simple:

1. Another thread speaks to the interface only through `loop_post`. What it hands
   over belongs to the receiver from then on.
2. A message never carries a pointer to an account or a letter window. It carries a
   number (`Acc.gen`, `Letter.serial`, `Composer.num`), looked up on arrival: the thing
   may be gone by then.
3. No lock that the interface thread takes is held while somebody waits for the network
   or the keyring. (The store's lock is held while it writes into the kernel's memory, not while the disk makes it
   certain: that is the pen's, which the interface never takes; `secret.c` holds its own
   while the keyring asks for a password, so its calls belong on another thread.)

## Who owns what

- **The model** (`mail/model.c`, `calmodel.c`, `people.c`) owns accounts, mailboxes,
  letters, events and contacts. The interface refers to them by small numbers that are
  never used again. A pointer from `email_get` and its like is good for this turn of the
  loop. Saving a contact, event, calendar, label or rule **replaces the object**: every
  pointer to the old one is dead after the call.
- **Undo** (`mail/act.c`) keeps each change as before and after. Whatever a person does
  goes through `act_begin … change … act_end`, which also makes the operations for the server.
- **The engine** holds a second, small copy: which ids it knows, the operations not yet
  carried out. It never reads the model from its threads.
- **The store** (`mail/store.c`) is a log of sealed frames per account (`mail-N.log`), one
  for everything local (`local.log`), and single sealed files for bodies and attachments.
  The key lies in the keyring; without it everything lives in memory until it can be had.
- **The frame arena** (`ui->frame`) is emptied when the next frame begins. Nothing in it
  may be kept.
- **Documents and pictures** of an open letter belong to its `Letter` (`app/reader_data.c`),
  texts being written to their `Composer`.
- `app.ui` and `app.win` are **NULL while the program sits in the tray**. Whatever comes
  back later than the frame that asked for it has to look.
- The calendar's state (`cal`) is lent to the column beside the mail while that is drawn (`lend`, `give_back` in calendar_beside.c):
  nothing may keep a pointer into it.
- The demo has folders of its own, which go when it ends (`dirs_apart`, app/demo_home.c). A thread that may outlive it says `dirs_stay` first of all.
- Photos: compose_photos.c takes out where they were taken before anything goes up; the engine reads the files of a draft only by
  `draft_path` and `draft_photo_get`.
- A letter that goes into another account is one order in the queue of the new one (`OP_BRING`, jmap_bring.c). It is shown there at once
  under a name of our own. Within one session the server copies it; else the worker of the old account fetches the bytes and that of the
  new one uploads and imports them. When the server has said twice that it is there and it lies in our own store, one record ends this
  order and puts the deletion of the old one into the queue of the old account. Whatever breaks off, it lies in the old place or in both.

## Life of a letter, from the socket to the pixel

1. The push thread reads a StateChange and notes the new state; the worker wakes.
2. `jmap_sync.c` asks for the changes (`Email/changes`, then `Email/get`) through
   `net/http.c` and `net/tls.c`. `jmap_map.c` turns JSON into `Mail`.
3. The worker writes it to the store and posts it to the interface.
4. `jmap_run_mails` lays the operations that still wait over what the server says, so
   that nothing you just did jumps back, and hands the letter to the model.
5. The model files it: conversation, counts, the lists (`lists.c`), the search index
   (`search.c`). `mail_on_change` asks for a frame; `mail_on_new` for a notification.
6. You open it. `mail_want_body` puts a job into the pool: from the cache, else the server.
7. `reader_data.c` makes a `Doc` of it. `html/parse.c` builds the tree, `css.c` and
   `select.c` the styles, `box.c` the boxes, `layout.c` their places. Pictures are asked
   for through a callback, which is where remote ones are blocked.
8. `paint.c` writes drawing commands for what is visible. From there it is a frame like any other.

The way back: `act_archive` changes the model at once and makes an operation.
`engine_push` writes that to disk and wakes the worker, `jmap_ops.c` carries it out, in
order, again and again until the server has answered. A deletion waits 12 seconds, a sent
letter as long as the settings say, so that undo needs nobody's help.

## Life of a frame

1. Something asks for one: `ui_repaint`, an event, an animation. Only a flag is set.
2. Before the loop sleeps, `wl/wayland.c` looks: is the display ready for another
   picture, and is there a free buffer? Then it sends `EV_FRAME`.
3. `frame_draw` calls `ui_begin`, which takes one step of input (a press, a release or a key).
4. `view_shell` and the views run from top to bottom. They draw with `dl_*`, ask
   `ui_hit` whether the pointer is on them, and act right there.
5. `ui_end` puts menus and dialogs on top, moves the focus, tells the screen reader. If
   something still moves or input is left over, it asks for the next frame.
6. `win_present` hands the command list to `dl_render`. The window is a grid of cells of
   64 pixels; each cell has a hash of what is drawn over it, and only cells whose hash changed
   are painted, large areas on several threads.
7. The buffer goes to the compositor with the list of what changed. When nothing changes
   nothing runs: the program sleeps in `poll`.

## Certificates: what is checked, and what is not

`crypto/x509.c` checks the whole chain up to a root of this computer: signatures, dates, names,
usages, name constraints. A certificate can also be withdrawn before its end, because its key was
stolen. Of that we learn in one way: the connection asks for a stapled answer (OCSP, RFC 6960), and
the server brings along what its authority has signed about it.

- A signed "revoked" refuses the connection, however old it is.
- A certificate that asks for such an answer (must-staple, RFC 7633) is refused without a good one.
- A good answer limits how long the connection may be taken up again without a new look.
- An answer that is damaged, out of date or signed by a stranger is passed over like none.

Certificates of people, in signed letters (S/MIME), have no server that could bring an answer. For them the whole list of what their
issuer has withdrawn is fetched (`pim/smime_crl.c`), never a question about one: so it learns that somebody looks, not at whom. Only
for a certificate that leads to a root of this computer, only until the next list is due, and not at all when Settings, Privacy says no.
A signature that is older than the withdrawal counts only where the reason leaves the key in the right hands, for its date is the
signer's own word. A list that cannot be had is no news, neither good nor bad.

Not covered:

- A server that sends no answer, with a certificate that does not ask for one. That is most of
  them. Whoever has a stolen key would leave the answer out as well. We do not ask the
  authority ourselves (OCSP, lists of revoked certificates): it would learn from every computer
  which servers its owner visits and when, over an open line, and whoever holds the line can
  swallow the question anyway. Some authorities have stopped answering altogether. What helps
  there is that certificates live for a short time only.
- The lists that browsers bring along (CRLSets, CRLite). They come from the maker of the browser
  every day; we have no such service, and ask nobody but the mail server.
- The authorities between the server and the root: their answers are not looked at.
- Certificates trusted by name on this very computer: nobody else has a say in them.

## Where to look first

- A new action: `mail/act.c`, then a row in the table of `app/commands.c`.
- A new setting: `app/settings.c` keeps it, `app/prefs*.c` shows it.
- Something looks wrong: `docs/headless.md`, a script and a picture take a minute.
- Something is slow or races: a build with `SAN=1`, or `CFLAGS="-std=gnu23 -O1 -g -fsanitize=thread -Isrc" LDFLAGS=-fsanitize=thread`.
