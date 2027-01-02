# The simulator

The whole program runs in a world that is ours: its clock, its disk, its network, its server, its chance and the order of its
threads. Half a minute passes in no time, a fault can be put at every step, and one number, the seed, gives the run and repeats
it to the byte. After the example of TigerBeetle. C, libc only; nothing in src/ is changed.

    make -f tests/sim/sim.mk            builds build/sim/sim/sim (O=directory). In the devShell, as everything else
    sim run 1 5000 6                    seeds 1 to 5000, six at once: what was met, which rules broke, by which seed
    sim 313                             one seed, with its whole log (`   | ...` is what the program itself logs)
    sim sweep 1 6                       the run of base 1, and then one fault at every single step of it
    sim again 1 40                      each seed twice: the logs have to be the same byte for byte
    sim self                            the simulator itself is tested
    tests/sim/compare.sh STALWART       the simulated server beside a real one
    tests/sim/mutate.sh [words]         mistakes are put into the program (mutants.txt): are they found?
    sim for 180 20261230000000 6        as `run`, but for so many seconds, from this seed on, six at once (the step "sim" of tests/gate)
    sim list 6                          the seeds of seeds.txt, which are run every time
    SIM_STRICT=1                        what stands in known.txt counts as wrong too.   SIM_FIRST=1: stop at the first
    SIM_FS=ext4|btrfs|POSIX             power cuts of this file system only (see "The power cut")
    SIM_FILES=1                         every run is about files
    SIM_PHOTOS=1                        as SIM_FILES, and each file is a photo with its place in it: that never goes to the server, and all else in it arrives
    SIM_ENCRYPT=1                       every run switches Encrypt on after some words, and the server often refuses to delete
    SIM_FULL=1                          after Send the server has no time, then the disk becomes full, an answer is lost, and the program is killed
    SIM_CLOSES=1                        until the trouble is over the server closes the connection after every answer, and says so
    SIM_SLOW=1                          in every run the disk is slow for 16 to 39 s, and in three of four the program is killed or the power goes just then
    SIM_BUSY=1                          the server says to everything, for half a minute to five, that it is busy: no order may be lost by that
    SIM_MOVES=1                         every run is about letters that go from one account into another
    SIM_CARDS=1, SIM_EVENTS=1           every run is about contacts, or about events, in two accounts, and another computer writes into the same ones (see "Contacts and events")
    SIM_AT=sent, back or gone           once in every run the power goes in the very moment in which "Sent to" is said, a letter opens again after Undo, or the person deletes his file; with SIM_FULL=1 the disk has room for the letter's words and none for its file. off: the power goes as soon as the program has ended by itself. still: the window stands still for two and a half seconds just after Send
    SIM_CHOICES=1                       every run is about the settings, the lock, the learned words and the list of accounts; also with SIM_SLOW=1 or SIM_FULL=1
    SIM_ROT=1                           in every run the file with the letters (mail-N.log) cannot be read after each end of the program

## The design
**What runs.** All objects of src/ as they are, linked once more with tests/sim/*.c. The linker's `--wrap` puts our function in
the place of every one of libc that asks the world for something. The real composer, engine, store, HTTP and OpenPGP run; a person
(person.c) is played through src/app/script.c, by the names on the screen, as in docs/headless.md.

**Processes.** The simulator prepares once (a font, a disk with an account and three keys), then forks a child for each life of the
program. The world lies in shared memory at one address and outlives it: "killed" is an exit in the middle of a step, "started
again" is a new child on the same disk and the same server.

**Time** enters by clock_gettime, time, nanosleep, usleep, poll, pthread_cond_timedwait and timerfd; now_s and the timers of
loop.c stand on these. The clock moves some microseconds with every step, and when all threads wait it jumps to what is due next.
Computing costs no time of its own.

**Threads** are real ones (thread-local variables keep working), but only one holds the baton: at every lock, wait, file, socket and
sleep the seed says who is next (order.c). Races between two such steps, on memory without a lock, are not found here: that is the
work of the thread sanitizer.

**The computer** is a made-up one. Its only font is made by font.c: every character there is, in five widths, nothing to see. No file of the host is
opened once the world runs, and nothing of its environment comes in. So a seed tells the same story on every machine, if src/ and tests/sim are the same. Other sources
move a seed, by a single step more: a number belongs to the sources of its day.

**Disk** (disk.c). Of each file two contents are kept, what a process reads and what fsync has confirmed; of the names as well. Killed:
what was written stays, the write in progress may be cut anywhere. Full: a write takes what fits, then ENOSPC, until there is room again. What is deleted, or replaced by a rename, gives its room back once nobody has it open.
Slow: a write or fsync takes up to 4 s. An fsync makes certain what stood in the file when it was asked for; what others write meanwhile is not promised. In one seed of six a byte in the middle of the letters kept here changes between two lives, as by a
bad block. The power cut has a section of its own below.

**Network** (wire.c). Sockets are ours below net.c. A connection can break before a request, at any byte in it, after it (the server has it
and does it, now or up to 20 s later, or a part of it, or not) and at any byte of the answer; or no answer comes; or 429, 500, 502, 503;
or there is no network for a while, said or silently. Reads and writes may be short.

**Faults** are placed by *effects*: steps that change the disk or the wire. Between two of them it makes no difference to the world
where a program is killed, so counting them is enough to be complete (`sweep`). A seed is chance alone, or for a sweep it holds the
base, the fault, its argument and the effect in its bits.

**The server** (jmap.c, js.c) is a small JMAP server in the same world with a JSON reader of its own: session, mailboxes, letters, threads,
submissions with HOLDFOR, identities, up- and downloads, push. It writes down every letter that it hands on.

**The rules** (person.c; at every write, every send and every delivery, and once everything has come to rest):
no word that was typed after Encrypt was switched on reaches the server as it is, no word at all lies on the disk as it is, also not in base64;
in the end nothing open of an encrypted letter is left on the server; no letter arrives twice, or without Send, or in the other form than
wanted; what arrives has every word (encrypted ones are opened with the reader's key); what the program calls kept comes back after a
start, with Encrypt as it stood; a letter that was sent arrives, or the outbox says why not and gives it back whole. A letter that was taken back
does not go, and lies open with every word and its file; one that was changed goes in the version that was sent last; after "Let it be" it
lies in Sent. Twice it may arrive only after the person sent it again out of doubt. No word lands in another letter than the one it was typed
for. After a power cut a letter that stood in the outbox has to be somewhere if the model of the disk says that its order was certain (disk_sure_to), or if the program had
five seconds to make it so; and likewise if a copy of the open letter was ever certain (disk_has_copy). At the end the list shows the letters that the server has, and no other.

When a letter could not go while the person writes another one, a message says so and the letter does not come forward by itself (530); the person sees it within 8 s and presses "Open" there, and
it has to come. No word and no file may land in another letter on the way.

**The window never waits for the disk** (still_disk() in order.c, 890). Half a second of the simulated clock is the most that the thread of the interface may lose between two looks at what there is to do
(poll), by a write or an fsync of its own or by waiting for a lock whose holder is in one, over any number of others in between. Not before the keyring has answered and not once the program ends.

What it shows survives a kill all the same: what the disk has not taken after a tenth of a second lies in $XDG_RUNTIME_DIR, which here as elsewhere is memory (never full or slow, there after a kill, gone with the power).

**"Sent to" holds, and so does a letter that opens after Undo** (told_sent, at_once in person.c). Whatever ends the program from that moment on, a power cut in the next turn as well, on a slow or a full disk: the
letter is in the outbox or has gone, and one that was taken back does not go. Until the disk has it for certain the program says that the letter is not saved yet, or that it opens in a moment. Only where the disk takes nothing at all
may one that was taken back still go, and then that was said.

**What is told has to be true** (untrue() in person.c). Every text on the screen that says that something failed, was refused or is gone is held against what the
simulator knows: "the attachment is no longer there" against the disk and the server; "this file cannot be read" against the disk and our copies; "has already been sent" against what left; "cannot tell whether it arrived"
against whether the program had the whole answer; "was to be encrypted, and that did not happen" against the time it had to keep what it had made; no connection, or
a busy server, against when something was last wrong there, and for how long that is still said (a request that nobody answers counts from when the program gives
it up); "the server refused this" against whether it did, since the first word of that letter; "gone from the keyring" against a power cut that brought the old
secrets back. **A text that stands in no line of untrue() breaks the rule as well:**
whoever writes a new one says there when it is true.

**A letter that is not where it belongs is told of within three minutes** (in_the_dark(), TOLD_IN in person.c). Not where it belongs: it has not reached everybody, or there is no copy
of it in Sent on the server. Told: it stands in the outbox as failed or in doubt, or as waiting while the account says why, or it lies open. The time runs while the program runs. What can
hold a letter up in silence is one request that nobody answers (60 s, then it says that there is no connection), the 15 s in which the server may still be at a letter that
was asked about, and a slow line: 98 s was the longest in 6,700 seeds, "Let it be" left aside. All longer pauses are told.

**The person** writes one or two letters (somebody in Bcc in a quarter of them, a file in a third, which may be deleted from the disk once the letter is on its
way), presses Undo within its time or takes the letter back in Sent, decides about one that failed or is in doubt (Try again, Send again, Take back, Let
it be, nothing), and what comes back is left, sent as it is, or changed and sent as "Letter abc 2". Everything is done by the names on the screen.

**Contacts and events** (cards.h, a part of person.c; things.h, a part of jmap.c). Some lie in two accounts of two servers. The person makes, changes, moves and deletes them, presses Undo and Redo, puts events off,
changes or deletes one day of a series, answers invitations, and ends the program. Another computer writes into the same ones at the server, also in the middle of a request of ours, deletes them, takes them into the other
account, or puts one of its own there under the same uid. Each bears a name that nobody changes. The person writes the notes; the other computer the telephone number (the place) and a property that Fosta does not show:
so it is known whose word went under. The server is made as the real ones are, by the seed: it writes down what kind a card is, drops which program has made it, writes down when it was changed, refuses a second one of the
same uid, cannot look for a uid, forgets after some seconds what has changed, does not look at `ifInState` for these (0.15), and speaks one or the other edition of JSCalendar. The rules: at no moment is one in neither
account that nobody has deleted; no word of the other computer goes with what the program deletes, or is written over by it; nothing of somebody else is deleted; at rest each is where he wants it, once, with his last
words, and the program shows what the servers have; what he did is there after a start; a refusal is said, and excuses only the one that it is about; what is said is true (things_untrue); no order waits for ever; the organiser
hears each answer once, and the last one last. Left out: photos and files, groups, an account that is shared within one session, meetings that we ask others to (who hears of a change), several address books or calendars.

**Left out, and what that costs**
- TLS. The account is at http://localhost, which the program allows. Faults of tls.c and x509.c, and how they end a connection, are not
  found here; tests/test_tls.c and test_x509.c are for these.
- The boxes (docs/sandbox.md). A job for a box runs at once in the program; boxes that show letters do not start, as on a computer without
  room for another process. So nothing about reading letters is found here. A box that dies or hangs is tests/letter/fuzz.c.
- Wayland (the headless back end is used and nothing is painted), D-Bus and the keyring service (the sealed file is used, and the seed says how
  long a secret takes), the lock-down of self.c, the security chip ("not there").

## The power cut
**It is a model.** What follows is what the kernel's sources and the two file systems' documents say as far as we know them; no real cut was
made to compare it. Each seed takes one of three (`SIM_FS=ext4`, `btrfs` or `POSIX` for only that one; the message says which it was):

| | ext4 (2 seeds of 5) | btrfs (2 of 5) | POSIX (1 of 5) |
|---|---|---|---|
| fsync of a file brings | its contents, and **every name** made, moved or removed before it: there is one journal and it has an order | its contents, its birth and renaming, the folders above it, and the renaming of files that were brought themselves not long ago; **not** what was removed, nor the birth of other files | its contents and its birth, **not** a later rename |
| names come by themselves after | 5 s | 30 s | 30 s |
| contents come by themselves after | 30 s | 30 s | 30 s |
| of what was appended and not brought | a beginning, whole pages, or all, or nothing | the same | any page, old, new or torn between two sectors, also with a hole before it |
| the names not brought | the first few of them, in order | the same | the same |

**What ext4 and btrfs really do, so nobody may leave it out**
- After `write, fsync, rename` without an fsync of the folder the *old* file can be there after the cut, for 5 s on ext4 and 30 s on btrfs, unless
  something else is brought to the disk meanwhile. This is how the program keeps an open letter and accounts.json (a store, *.log, does bring its folder). It never gives half a file.
- What was only written can be gone altogether, also when a file removed *after* it is gone for good: the order between a write in one file and the
  removal of another one is not kept. This is finding 514: the op in local.log was written, the letter's copy removed.
- A file that was removed can be there again. The program has to stand that at every start.
- On btrfs an fsync of local.log does not bring the removal of a letter's copy, on ext4 it does.

**What is harsher here than any file system we know** (nothing in src/ should be made complicated for these alone)
- The harshest: under "POSIX" any page of what was not brought may be missing while a later one is there, and a page may be torn. ext4 as it is
  set up by everybody (data=ordered) and btrfs do not do that to what is appended: size and contents go together. An XFS, or an ext4 with
  data=writeback, may show zeros there. The program writes frames with a checksum, so it should stand it all the same.
- "POSIX" does not bring a rename with a later fsync of the same file; ext4 and btrfs do.
- On btrfs a file made and removed within one transaction does not come back; here it may. A cut in the middle of an fsync is taken as either
  before it or after it.

**What is milder here than the letter of POSIX, or than reality**
- POSIX does not promise a new file's *name* after fsync of the file; here it is always there. All file systems we know do so.
- The removal of a file is one step here. A disk that says it has written and has not (a cache without a battery) is not played, nor an
  error from fsync, nor the file systems of a network or a stick.

So: a finding that carries "ext4" or "btrfs" can happen to a person. One that comes under "POSIX" alone is a question first: `SIM_FS=ext4 sim run ...`
and `SIM_FS=btrfs sim run ...` over some thousand seeds say whether it is one of a real file system as well.

## How we know that it does not lie
1. Nothing gets past it. When it is linked, every function of libc that src/ uses has to stand in wraps.txt or pure.txt (names.sh), else the
   build stops. When it runs, seccomp lets only our own gate speak to the kernel; any other call ends the run and is named (guard.c). Both have
   caught something: chmod, and libc that looks into /proc when it gives memory back.
2. The same seed twice gives the same log (`sim again`), the second time started anew as if elsewhere: another folder, environment, language, time zone, size of the stack, another /etc, a libc that
   does not use what is new in the processor, memory filled with something. At the end it prints a number for all of these logs: two machines with the same sources have to show the same one.
3. `sim self`: 20,000 random steps on our disk beside the real file system, with the same answers, contents and errno; what a power cut may
   take and may not; locks, conditions, 30 seconds in no time, another order by another seed; one number for chance, threads, clock and font, which has to be the one in self.c on every machine; that the guard does stop what it should.
4. compare.py: 44 questions, 0 answered in another way than by Stalwart 0.15.5, 0 than by 1.3.2 (what it passes over is IGNORE in its head).
   **Not compared**: push, the fields of the session, and what a server does when the connection goes in the middle. There ours does all, a part or
   nothing, by the seed; that a letter can leave without a note of it was taken from the comments in jmap_send.c, not measured.
   A power cut is a model as well, see above, and nobody has compared it with a real one.
5. mutate.sh, below.

## The files
sim.h the world; world.c its memory, chance and log; order.c threads and time; disk.c; fd.c descriptors and the rest of libc; wire.c sockets,
effects, faults; guard.c; js.c, jmap.c the server; person.c who writes, and the rules; stubs.c what stands in for the parts left out; main.c the runner; serve.c the server on a real port;
self.c. known.txt, mutants.txt, wraps.txt, pure.txt say at their head what they are.

## What is played
The person writes as above (write, Encrypt, Bcc, a file, Send, Undo, the choices for a letter that failed or is in doubt, end the
program in peace or not, start it again) and the first day (sign in and quit soon). Under every fault above, up to three planned ones in a run, more right after what
the person does, and others by chance. One run in four from seed 2,000,001 on is about files (`SIM_FILES=1`: every run): a slow line up, an upload that the server forgets early,
two letters with the same file, a file that is taken out again while it goes up.

What is known and not mended stands in known.txt, each with its number and its cause: the runs that do it are counted and do not fail, and SIM_STRICT=1 takes no notice of that file.
When one is mended its lines go.
seeds.txt has a few seeds that stand for an old fault each; `sim list` runs them all. They belong to the sources of that day: when the program or the person learns a move, a seed may play another
story, and then it proves nothing about its fault any more. Fresh seeds, some ten thousand of them, do that, with the line out of known.txt.

**What the window writes itself** (`SIM_CHOICES=1`, choices_play in person.c; no other run has it). The person changes a setting, lets the pictures of a sender load, teaches a word, colours an account, sets, changes
and takes away the lock, signs in to a second account and removes it. Each kind of choice has a number that grows. After a start each has to stand where it was last; when the power went or the disk was full, at any
number from the last certain one on, and never at something in between: a lock that no passphrase opens, an account that is there while its password or its mail is gone. A setting gathers for 0.4 s before it is
written, so the last 0.6 s are not asked for. The lock counts as certain when the program says so. With the window writing by itself 301 of 400 seeds of `SIM_CHOICES=1 SIM_SLOW=1` broke the rule that it never waits for the disk (1189).

**Letters between two accounts** (`SIM_MOVES=1`, moves_play in person.c; no other run has them). Up to eight letters lie in two accounts: of two servers with a login each, or of one session, as what somebody
shares (half of the seeds each; there with Email/copy as 1.3 does it, or with "notFound" as 0.15.5 says, and uploads into the shared account refused, or not found again). Both servers give the same few characters
as ids to different letters. Some letters have no Message-ID, and some have the same one, also with the same size. The person moves one or several there and back, copies, undoes and redoes, stars, puts into the
trash, ends the program; and one of the accounts is full for a while. He acts through act_*, not by the names on the screen. The rules: whenever a server deletes a letter, one that is the same to the byte lies
in one of the two accounts; at rest each letter lies where he wants it, once, whole, and shown where it lies, unless he was told that something did not go; after a kill, and after a power cut, the program shows what he did, before there is a line and after it: each letter once, where he put it, copies that wait as well, with its star. Let pass, for each letter by itself and never for all of them:
the one he was at when the program was killed; what he did in the minute before a power cut; what he did in the half minute before a run ended, if the disk was slow and the power went in the first 5 s of the next run, or of a later one if those in between did not last 5 s either, for it had only been in memory, or on a full disk when that run ended before there was room again; and one of which he was told, by its name or as one of so many, that it could not be moved or copied, or lies there twice.
## What the rules overlook
A green run means: none of the rules broke, with these exceptions. Read from person.c, not from memory. An open
version of an encrypted letter is never excused, whatever was refused and whatever was said (`SIM_ENCRYPT=1`).

| What is let pass | Why | What it could hide |
|---|---|---|
| What is told is asked for truth in words, with three allowances: a line that was bad within 5 minutes excuses "no connection", a server that was busy within 20 "busy"; which letter "has already been sent" means is not read; "You took this letter back" needs only that some letter was taken back; why the server refused something is not read | what is shown may be a minute old, and those words name no letter | an untrue sentence of these kinds in a run with other trouble just then |
| So many letters "may not have arrived" or "could not be sent": wrong only when the number has been wrong for a second | the message is of the frame before, and one of them may have come out well this moment (587) | a wrong number that is seen for less than a second |
| "Fosta is still connecting" is let pass for 2 s after it is | it was said just before (587) | |
| "No longer there", of a file whose letter was written anew in another one's place: only the disk and the letters on the server are asked, not what else went up | a draft of the first one may still wait, and it does not know what went up for the second | that it could have known |
| The end that came too soon after Send for the finished message to be kept is the first one since the person looked | some lives are over in milliseconds (587) | |
| "Gone from the keyring" is let pass for the rest of the run once a power cut has brought the old secrets back (587, POSIX only) | the key of the last start is gone for good | that a key made later is called gone, too |
| Texts that say nothing bad are not read (of_trouble() has the words by which a message is taken for bad news); nor is what stands only in the list or above a letter | there are hundreds | "Sent", and it was not: that is found by its end, not by its words |
| After "Let it be" the copy in Sent is asked for at the end only, not within three minutes | the person knows about this letter, and the order may meet pauses of 5 minutes | that it takes long |
| Bcc did not get his copy, if the program has said something with "Bcc" in it since Send was pressed for this letter | it does say it when a copy is lost | a second copy that is lost unsaid, or the wrong letter meant: which one it means is not read |
| A letter lies open and is in the outbox as failed, after it was taken back and the program ended | neither goes by itself | that there are two of it. **From then on nothing at all is asked about this letter** |
| A letter that was taken back is not open after the start, but the server's note says that it has arrived | the program knows it by then | that the person had wanted it open |
| An order is excused when the power goes less than 5 s after it (30 s if the disk was slow at some time in the run), the model of the disk says that it was not certain, and "Sent to" was not said yet | no program can do better at once; while it is slow each write takes up to 4 s | a program that takes 4 s, and says so |
| Encrypt was switched on and the letter comes back without it, if the power went within 6 s (ext4) or 31 s (btrfs, POSIX) | the name of the new copy is not certain earlier | that nobody is told. The words typed under Encrypt are still watched for, on their way to the server |
| The person deletes his file only while the letter is on its way, or, one in four, as soon as the open letter is saved with it, but then not on a full disk; not when it has failed | he has been told; on a full disk only the words are saved | a file that is lost because it was deleted later |
| Words lost: asked for older than 9 s only without a full or slow disk, a power cut or a slow machine; else only what was called kept | then the copy may not have been written | words lost in such a run that nobody called kept |
| The draft of an empty letter that the person threw away stays, if the program was killed within the 12 s in which that can be undone (13 s; after a power cut 17 s, 42 s with a slow disk). Only that one, by its mark | the deletion waits for its Undo in memory; whoever dies meanwhile has not deleted anything, and that is the safe side (579) | a deletion that was ordered in time and lost |
| As many drafts too many as were made after whoever had asked for them was gone | jmap_send.c says so itself: at worst a draft is there twice | a draft of ours beside one of these |
| Drafts, and copies for Bcc, are not compared with the list on the screen | the program hides them while a letter is on its way | a draft that is not shown |
| After four decisions about one letter the person leaves it | else a run would not end | what comes after the fourth |
| No "Undo" beside "Sent to": only asked in the life in which it was sent, not with a slow disk, and not if another letter was sent or taken back since | the message has been replaced | |
| A server that closes idle connections after 0.4 s waits 5 s once the faults are over (533) | with round trips as long as that nothing gets through | that a letter takes very long there |
| The run waits up to 25 minutes for the last letter, and 15 for a draft that the server had refused to delete | pauses grow to 5 minutes | anything that is merely slow |
| Nothing is concluded from the disk right after a start; a copy of an open letter counts only if the store with its key is certain too, and if it was finished 5 s after the first word (30 s if the disk was slow in the run) | without the key nobody can open it, and an earlier one may not even have a subject | a letter that is lost in its first seconds although a copy was certain |
| After "Send again" an earlier try of the same version that has reached everybody is enough | the program finds it in Sent and rightly does not send it twice | "Send again" that does nothing while the first try had arrived |

**What the person does that nobody does.** He changes from one letter to the other by our own hand, not by a click on the tab, and looks first whether another one stands in front; he presses "Open" a second
time if the message moved. So 530 is proven only as far as the words go: none may land in another letter. Words come as text events, not as keys. He waits until windows stand still.

**What is known** and does not fail stands in known.txt: as long as a line stands there, the same sentence for another cause is not seen.

## Mistakes put in on purpose
mutate.sh puts one of them at a time into a copy. Seeds from 1 on, 6000 at most, 4000 with SIM_ENCRYPT=1, no sweeps. For each it was
read which rule broke: "found" by itself only says that some rule did.

| Mistake | What broke | Seeds |
|---|---|---|
| a letter is sent again when the server knows of no submission | it arrives twice | 7 |
| the connection breaks after sending, and it counts as not tried | twice | 7 |
| "tried" is noted, but not on the disk before it is on the wire | twice, after a power cut | 742 |
| nothing is brought to the disk for certain | a draft is left after a power cut | 150 |
| HTTP repeats a POST by itself | twice | 7 |
| the guard for letters to be encrypted lets all through | a word goes to the server as it is | 56 |
| an open letter is not kept on this disk | words older than 9 s are gone | 9 |
| the outbox is not written down at once | the letter is nowhere | 11 |
| half a frame at the end of the store is taken for good | nowhere, after a power cut | 40 |
| a copy for Bcc is taken for the letter itself | Bcc does not get it, and nobody says so | 45 |
| the op is forgotten before the news of it is told | it has arrived, and the outbox still waits | 16 |
| an unclear answer to sending counts as sent | it is nowhere | 73 |
| a send that the server never answered is repeated | a second draft, though the first was there to be seen | 221 |
| what was sent or taken back is written, but not brought to the disk | a copy was certain, and it is nowhere | 111 |
| Send again takes the letter out of the outbox and sends nothing | nowhere | 65 |
| after sending there is no Undo | there is no "Undo" | 7 |
| HTTP: an answer cut short counts as whole | the letter waits for ever | 91 |
| older versions of the draft stay when the letter goes | a draft is still there | 17 |
| a letter that failed before the start is not put into Sent | it stands nowhere in Sent | 7 |
| the fix of 486 taken out | the password is gone after the first day | 14 |
| Encrypt is switched on, the open version is not taken back | it is still there | 12, SIM_ENCRYPT=1 |
| the open version is looked for once, not again later | it is still there | 314, SIM_ENCRYPT=1 |
| the open version could not be deleted six times: it is given up | it is still there | 121, SIM_ENCRYPT=1; not in 1500 ordinary ones |
| nothing on this disk says that the letter is to be encrypted, until its copy is written anew | it comes back with Encrypt off | 44, SIM_ENCRYPT=1 |
| after a damaged store nothing is compared again, and the letters are not counted either | a letter is not in the list | 93 |

Alone harmless, for there is a second belt, and with both taken away it is found: only the copy does not say at once that it is to be encrypted (the order to take the open version away says it too); after a damaged store
nothing is compared again (the letters are counted as well).

**Not found**, 6000 seeds: what stands behind the end of a store is not cleaned away. An old frame would have to begin exactly where the new one ends.

**What is told is true, and told within three minutes:**

| Mistake | What broke | Seeds |
|---|---|---|
| no answer to where the files are now counts as "not there" (556 as it was) | "no longer there", and it is | 46 in 2500, SIM_FILES=1 |
| the finished message of an encrypted letter is not kept | "was to be encrypted, and that did not happen", and there had been time | 54 in 1500 |
| a letter that the server took is called doubtful all the same | "cannot tell whether it arrived", and the answer had come | 5 |
| the message says of a letter in doubt that it could not be sent | the outbox says something else | 5 |
| of a letter in several parts the wrong person is named as the one who has it | he had not got it | 5 |
| that there is a connection again is not said | still told so, and nothing had been wrong for 180 s | 6 |
| nobody is told that a letter is in doubt | it has not reached everybody, and nobody is told | 11 |
| the copy in Sent is deleted when the letter has gone | no copy of it in Sent, and nobody is told | 6 |
| Bcc has not got it, and that is not said | it has not reached everybody, and nobody is told | 1227, SIM_ENCRYPT=1; not in 4000 ordinary ones |
| an answer to sending that never came is told as a refusal | "the server refused this", and it had refused nothing | 8 |
| the message about letters that did not go counts one too many | there are fewer of them | 3 |
| after a trouble with the line the key is said to be gone | it had been there for certain | 3 |
| the account is called not ready when it is | it was | 920 |
| a file that the server has forgotten is not looked for here, only in other versions of the draft | "no longer there", and it is | 18, SIM_FILES=1 |
| a file that lies where it was cannot be read, says the letter | it can | 188, SIM_FILES=1 |
| **not found:** that the server wants a pause is not said | the first pauses are 60 and 120 s, and two in a row are rare here: the three minutes are too long for it | 4000 ordinary ones and 4000 with SIM_ENCRYPT=1 |
| **not found by its rule:** a letter that was refused for certain is said to be in doubt | only a sentence beside it ("the finished letter is no longer on this computer"), after 170 seeds: once the program has ended the simulator does not know what it may still know | |

So of 45: 40 found by a rule of their own, 2 harmless alone, 3 not found. The numbers of seeds change with the sources.

**Old faults put back**, 1500 seeds each:

| Fault | What broke | Seed |
|---|---|---|
| 522: a letter on the wire can be taken back | taken back as if it had not gone, and it has arrived | 808 |
| 530: a letter that could not go comes forward while another one is written | another letter had come in front by itself | 969 |
| 534: with no mailbox known a letter waits for ever | it still waits | 64; with SIM_ROT=1 the 2nd |
| 513, 535: what was sent or taken back is not brought to the disk | a copy was certain, and it is nowhere | 106 |
| 528: older versions of the draft stay | a draft is still there | 2 |
| **not found:** 520, 523, 527, 529, 539, 548, 551 | either they are rare, or what was put back is not the whole of the old fault; not looked into. 520, 529 and 551 with 2500 seeds, 523 and 539 with SIM_FILES=1 | |

524 cannot be put back in a line or two, and was left out.

**How fast.** 110 to 180 ms of processor time a seed; with six at once 13 to 53 a second, as busy as the machine was. 20,000 seeds in 405 to 1031 s, 41,000 hours of the simulated clock.
Beside the real tests: it replaces none of them. posting.py and sealed_doubt.py ask the real server, with its own behaviour, and look at the words on the screen.

**Not done**
- Replies and forwards (their Encrypt that goes on by itself), letters for later, two computers, tokens that run out (the other half of 486), quotas, refusals by a
  recipient (deliveryStatus). jmap.c has HOLDFOR and `refused` for the last two, nobody uses them yet.
- An open letter when the program is ended in peace: it becomes a draft; the person here closes his letters first.
- More than one file in a letter, pictures in the text, files of many MB.
- The store never grows so far that it is written anew. Built with `X="-O2 -DSTORE_SPARE=3000"` it is, some times in every run (890).
- An account that moves to another server while something waits (542), and Take back in the very turn in which the news of the sending comes (544).
- A build with the sanitizers (X=-fsanitize=...) was not tried.
- No power cut was compared with a real one, see above.

**In the gate**: the step `sim` of tests/gate/gate.py builds it, runs `sim again`, `sim self` and `sim list`, and then fresh seeds on six processors for SIM_SECONDS (180), but SIM_SEEDS (5000) at least. The
first seed is the day (20261230000000), so every day tries others; a red one is repeated by `sim SEED`.
