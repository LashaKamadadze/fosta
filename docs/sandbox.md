# The box: where foreign bytes are read

Every byte that somebody else wrote is read in a process that has nothing to steal and nothing to do harm with.
The program itself (keys, sign-in, store, network, window) never runs a parser of pictures, SVG, PDF, fonts out of files,
HTML, CSS, MIME, calendar or contact files on such bytes.

## What does what
| Part | Files |
|---|---|
| The box itself: start, lock-down, talk, death, pool | src/sys/box.[ch], box_i.h, box_lock.c |
| Pictures and SVG through it | src/sys/box_image.c (draw/image_box.h) |
| PDF through it | src/pim/box_pdf.c |
| MIME, calendar and contact files, the same way | src/pim/box_text.c |
| What Outlook writes for itself (winmail.dat, .msg): it becomes an ordinary letter there, and is then read like any other | src/pim/outlook*.c |
| Address books as tables (.csv, .ldif) | src/app/contacts_table.c |
| Lists of withdrawn certificates | src/pim/smime_crl.c |
| Letters: html.h is answered from outside, the engine runs in the box; what comes back is checked | src/html/doc_box.c, doc_serve.c, doc_wire.c, show.c |
| What is pasted, and HTML that comes back into the editor | src/ui/edit_wire.c |
| The callers, and what is shown when a box dies | src/app/reader*, preview, compose_files, prefs |
| The lock-down of the program itself | src/sys/self.c, called from main.c |

## Rules
1. A box is our own program started again (`/proc/self/exe` with a private first argument, posix_spawn; only one socket and
   the shared memory are passed on; environment empty but for what is needed). Never a fork of the running program: that would hold copies of the keys.
2. Before the first foreign byte: no_new_privs, not dumpable, no core, limits (memory, files, processes, CPU per request), Landlock
   without any right, own user, network, ipc and mount namespaces where the kernel gives them, and seccomp as a list of what is ALLOWED
   (read, write, recvmsg, sendmsg on what is open, mmap without PROT_EXEC, munmap, futex, exit, clock ...); anything else kills it.
   Fonts are opened and mapped before that. Written for x86_64 and aarch64.
3. One conversation, one box; pictures and PDF have boxes of their own. (The box of a letter also gets the first bytes of the letter's own pictures, 256 KB at most, only to tell their size; the pictures themselves are made in theirs.) When the conversation is left the box is thrown away.
   One box waits ready, so that opening a letter is not slower (measure: open a letter, scroll, select; at most 1 ms more a frame).
4. What comes back is hostile. The program checks every length, count, index, number (NaN, infinity), string (UTF-8, NUL) and enum before it uses it,
   copies out of the shared memory before it checks, and gives back an empty letter if anything is wrong. The checking code is short and has fuzzers
   (tests/letter/fuzz.c): `wire` for single messages about a letter, `talk` for a whole conversation in which the box lies, is late, dies or speaks
   unasked, `answers` for pictures, MIME, calendars and contacts with those who go on working with them.
   A box never names a file, a font by pointer, or an address to fetch that the letter's own policy did not allow: the program asks its policy itself,
   and only for an address that stands in the letter sign for sign, or a box that was taken over could write words into it.
   What stays open to it: which of the letter's own pictures it asks for, and when.
5. The box dies or hangs (more than some seconds): the letter says so in one sentence, with "Show as plain text" (made without the parser that died) and "Try again".
   Everything else goes on. The interface waits a tenth of a second for a letter, a quarter for each step of an answer (up to a second for very large ones), then it goes on without.
6. If the kernel cannot do a part of the lock-down the box still runs with the rest, and Settings, Privacy says in plain words what holds here (`box_holds`).
   There is no switch that turns the box off, in no build.
7. Tests: a box that tries to open a file, a socket, to exec, fork, ptrace, map executable memory, signal its parent: each is refused (tests/test_box.c, on the real
   lock-down); a box whose answers are garbage (fuzzers); killed at any moment; all golden pictures the same to the pixel; and the live tests.

## The second layer: the program itself (src/sys/self.c)
- no_new_privs, and a seccomp list of what is FORBIDDEN: starting programs, memory that is written and run, ptrace, process_vm_*, bpf, kexec, modules, mount,
  namespaces, io_uring, perf, userfaultfd, keyctl and others. Refused, not killed.
- Landlock (from Linux 5.19): it writes only below its own folders (settings, data, cache, the files it hands to other programs), to /dev/null and to the TPM.
  Reading stays free: a person attaches files from anywhere.
- Two threads begin before the lock and are not locked: one works for the window alone, the other for everybody else, so that the window never stands behind a
  disk or a stick that hangs. They start other programs (`sys_outside`, `sys_spawn`), so that a browser has all its rights, and open, name and delete files in
  places that a person chose. What is written there, and the wait until the disk has it, is done by whoever asked, on the open file (`write_beside` in base.c);
  in our own folders nobody goes outside. **A file that goes where the person said is written with `write_chosen`, `open_chosen` or `make_dirs_chosen`
  (base.h); `write_file` works only in our own folders.** Never give them a name that somebody else chose without `file_safe_name`.
- It is a fence, not a wall. It stops a file name that leads elsewhere and holes in rarely used parts of the kernel. Whoever already runs code in the
  program shares the memory of those threads and can talk to the session bus. The wall is the box.
- Builds with the sanitizer have no fence (its leak check could not look at the threads outside); all else is the same there.
- If one of our folders cannot be made at the start there is no fence. If somebody deletes one while the program runs, the new one of that name is not
  ours to write: drafts say "Not saved", and after a new start all is well.

## What the program still reads itself
Small and with fuzzers of their own, because it cannot be otherwise or is no parser of a format: the envelopes of encrypted and signed letters (OpenPGP, S/MIME: the
keys are here), certificates and JSON of the server, one header line at a time (`mime_header`), characters into UTF-8 (`charset_to_utf8`),
the words of an HTML text without its structure (`html_words`), where the quotation and the signature lie in HTML that the box has cleaned (`html_parts`), addresses (`links.c`), and the rules of repeating events from what the box has checked.
Before an answer goes out without Encrypt, the files of the letter are looked into for encrypted mail only where neither their kind nor their name says what they are, or where
that says mail, an Outlook file or something encrypted: whoever calls an encrypted letter photo.png on purpose is taken at his word.
In the demo, where there is no account and no key to steal, letters and invitations given to it as files are parsed in the program as well.
