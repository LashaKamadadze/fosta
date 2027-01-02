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

## Did it go?

When the answer to an order to send is lost, the server is asked whether it has that order
(`was_sent`). Only its own list of orders is an answer. That the letter is no draft any more and lies
in Sent is none: another program, or a person, may have put it there.

- A server that keeps no such list cannot be asked: Apache James and TMail say so, Cyrus has the
  question and forgets each order as soon as the letter is gone. There a letter whose answer was
  lost is never called sent: it is "in doubt", the letter in the outbox says that Fosta cannot tell
  whether it arrived, and the person decides whether it goes once more. With an answer it is "sent" as
  everywhere.
- Such a server holds no letters for later either, for nobody could call them off: they wait here.

## Whose the names are

A server names letters, mailboxes and events with a few characters. Behind the same address may be
another server tomorrow, or an older copy of the same one, and there they name something else. So:

- Each store has a mark (`Acc.whose_is`), and whatever holds a name for longer than a moment has
  the mark with it: the orders in the queue, the jobs of the pool, the files of a draft
  (`OutFile.store`), the links of a kept letter (`mail_name`).
- At every new connection the worker asks for the letters that are about to be changed and for the
  newest (`other_letters`). A Message-ID, a size and a time, or a uid, prove that it is the same;
  an error or a wrong answer proves nothing, and then nothing is changed.
- Where no letter is left that could prove it the server may say that they were deleted since our last state, or it still has a mailbox
  of ours whose name is given once in the world (a UUID; not the short ones of Stalwart). Where neither is to be had, nobody can tell: it
  counts as another one, all is fetched anew, and it is said of each order that it was not done.
- A server in trouble with its calendar or its contacts does not hold back the mail. Only the orders about these wait, however long it
  lasts, and that they wait is said. Where nothing else has shown that it is the same server (`Acc.blind`) every order waits that names
  something by the word of the one before, or that may have reached that one (`jmap_blind_holds`); the mailboxes are read anew first.
- A contact that moves bears a mark of its order (`prodId`), so that after a lost answer no other card is taken for it.
- The proof belongs to one connection (`struct Line`: whose, and which number the connection has).
  A question is a `Req`, what changes something is an `Order`. An `Order` can only leave through
  `jmap_order_send`, which takes the `Line`, and the other way round does not compile. An upload
  takes the `Line` too. Both go over that very connection (`HttpReq.over`) or not at all: it is
  asked again over the new one then. A thread of the pool lends its line to the worker for it, and
  waits until it has it back.
- A server that closes after every answer leaves no such connection. There the proof brings the
  states with it, and the order says `ifInState`: another store refuses it. Not every server heeds
  that, so it is tried once for each kind, with a wrong state and nothing to change (`heeds`).
  Where it is not heeded, and for files, nothing leaves: it waits, and the account says why
  (`jmap_bar_text`).
- What is kept under a blob's name has the mark in its key, on the disk as well: that of the
  connection over which the bytes came.
- Accepted: a server that takes the place of another one between two requests, and has the same
  state of the session and of each kind, the same accounts, identities and mailboxes. That is a
  copy of this very server.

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

## The way to the server: TLS, and a proxy

`net/tls.c` speaks TLS 1.3 and nothing older, as a client only: X25519, P-256 and P-384 for the key exchange, no early data, no
certificate of its own. BoringSSL's test runner has 1,028 tests about a client of TLS 1.3, and all of them are run (`tests/net/bogo.py`).
What we need not pass is excused test by test, with the reason (`tests/net/bogo-excused.txt`); where we answer otherwise, and why, stands in the script.

Not there on purpose: a key exchange that a quantum computer could not undo (X25519MLKEM768). Whoever records a connection today
could read it if such a machine is ever built. Against that stands that ML-KEM is a whole second kind of cryptography, new, and written
by us it would have been seen by nobody else; a mistake in it could weaken what holds today. The same goes for the keys of RFC 9980 in
OpenPGP: they are refused, not misread. It is to be thought over again when the standard has settled and somebody from outside reads the code.

A proxy is named by the environment (`https_proxy`, `http_proxy`, `all_proxy`, `no_proxy`), which goes first, or by the settings of
the desktop. Those are asked for through its portal (`org.freedesktop.portal.ProxyResolver`) at each new connection, on a thread of its
own, by server and not by page. What comes back is tried in its order; the next one only when a proxy is not there or of a kind we do not
know, never because it refused. A name and password in the address of a proxy go to that one alone. Behind a proxy no name server is asked.

There is no proxy when the portal says so (`direct://`, or an empty list), when no portal runs or can be started, and when it is an older
one that has no word for proxies. Once it has been there in this run, its being away is no answer. There is an answer missing when the portal is there and gives an error or something that cannot be read, dies,
or stays silent: 25 seconds are given to it, and before that 5 to the bus.

Then its last answer for this server stands, as long as the program runs: each server has its own, each question a number, and what answers an older
question changes nothing. Where an answer is known 2 seconds are waited for a new one (a quarter of a second once it was silent), and the question stays open behind that.
Who waits, and since when, is counted for each server; four questions at most are open at once, and whoever asks about a server of which one is open waits for that one.
Before a connection is opened, before a proxy hears a word, and before the request goes, it is looked whether the answer is still the newest; if not, all begins again.

Nothing of this is kept on the disk. Where nothing is known in this run and the desktop is silent nothing is connected, for it could go past a proxy. After three seconds
the bar, or the sign-in, says so and offers "Connect without one". That holds for every account, in this run only, and until the desktop answers anything: then its answer
counts, and connections that do not fit are closed. `NO_PROXY=*` in the environment does the same for good.

The setting can change while the program runs, and a real portal sends no signal for it (`tests/real_portal.sh`). So a connection keeps in mind what the
desktop said when it was opened, and before it is used again the desktop is asked once more, unless its last answer is less than 3 seconds old
(or less than twice the time that it took to answer). Both are counted from that answer, however long it took to connect. If it names another way the connection is closed. The stream by which the server tells of news is asked about
at every ping, and ended at once when another connection finds the change, or a signal tells of it. What is on its way just then comes to its end: no letter is sent twice for that.

## OpenPGP: who may be written to, and who is believed

`pgp_cert_read` (`pim/pgp_key.c`) is the only way from bytes to a key, whether they come from the ring, a file, a letter's Autocrypt field or
somebody else's letter. It writes down every withdrawal in them that the key has signed itself, also where the rest is refused, and joins to the
certificate what was ever written down of this key. Then it judges it. `pgp_key_good` and `pgp_cert_key` say from that whether a key may be believed or used, and nobody else does.

What is written down lies in `keys/withdrawn` (`pim/pgp_withdrawn.c`) and outlives the certificate. So a key that was withdrawn stays so when it is
deleted and imported again, or comes without the news in the next letter. The name of a file there is a hash of the key's id and its content is
sealed with that id: whoever finds the folder can only ask about a key that he knows. Only when there is no such file nothing was ever heard.
Where one cannot be read, whatever the reason, nobody knows: nothing is encrypted to the key, it is not believed, and that is what is said.
What could not be written is held as long as the program runs, and tried again whenever keys are used. Until then the bar over the window says so
(`pgp_withdrawn_unwritten`): with a letter nobody waits for an answer.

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
Until the list is here the letter says that the signature is being checked, and Send waits six seconds for it at most, then asks.

- Read as RFC 5280, 6.3.3 has it: complete lists and what has changed since (deltas, FreshestCRL), lists that somebody else keeps for the
  issuer (indirect), several lists for several reasons, places named in full or relative to the issuer. `tests/test_crl_public.c` asks what
  NIST's PKITS and x509-limbo ask.
- Whoever has signed a list must come from the same root, may sign lists, and was not withdrawn himself. His certificate comes with a signed
  letter; it is never fetched from an address in a list, for until he is known nobody vouches for that address.
- A list that a letter brings along is believed when it says that a certificate was withdrawn. That it was not, only where the certificate
  names no address on the web: whoever has stolen a key would send the last good list along.
- Of several certificates in a chain the worst has the word, and as long as one list is awaited the signature is being checked.
- What is known of a certificate is one record, and it only grows: withdrawn for good never goes, and for each reason the newest list that knows of it
  says whether it is on hold. Of two of one second the one with the higher number counts, and the hold where nobody can tell. Lists, deltas and letters are
  joined to it under one lock, every answer is read from it, and an answer in memory that hangs on it is asked anew when it changes. It lies beside the
  certificate in two places with a sum each, written in turn: a power cut leaves the old or the new one, and what cannot be read is "not known".
- Directly before the keys are wrapped the whole question is asked once more by the same function, with that lock held: every certificate, whoever has
  signed the lists, and every end.
- A signature that is older than the withdrawal counts only where the reason leaves the key in the right hands, for its date is the
  signer's own word.
- One function says "nothing speaks against it": `lists_mean`. It names the cases in which that is so, and everything else has to be asked: no
  way up to a root, no list, one that did not come, a delta that is named and cannot be had, or one that does not fit the list that is here.
- What an issuer has signed as withdrawn for good is that on whatever list it stands, also on one that is no use for anything else.
- Before something is encrypted for a certificate of which that is not known, it is asked, the writer's own among them: a letter is encrypted for him
  as well. "Send anyway" is said of what stood on the screen, to its end, about that letter as it was: another reason, another person, another word in
  the letter or another letter is asked anew. Only that an authority offers no way at all to check is asked once, until the chain changes. `smime_encrypt` looks once more itself, and gets with each letter what was answered.
- The same holds for a list signed with SHA-1, and for one that lies only in a directory (LDAP).
- Not asked for on purpose: OCSP for the certificates of people. The question would name the one whose letter is read, or who is written to.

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
