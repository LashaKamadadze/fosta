# Fosta

A mail client for Wayland that speaks [JMAP](https://jmap.io), written in C. It links libc and nothing else: Wayland, TLS 1.3,
fonts, HTML, pictures, PDF, OpenPGP and S/MIME are its own code. *Fosta* (ფოსტა) is Georgian for "post".

- Mail, calendar and contacts, with several accounts; letters move between them
- Invitations as Outlook, Google and others send them, and the letters and winmail.dat files of Outlook
- Mailboxes and calendars shared with others, where the server offers it
- Works without a connection: what you do happens at once, is sent afterwards, and can be undone; only sharing with others needs the server
  at that moment
- Encrypted and signed letters (OpenPGP with Autocrypt, S/MIME)
- Letters, pictures and documents are read in separate, locked-down processes; pictures from outside are not loaded without permission.
  For a signed S/MIME letter the issuer's list of withdrawn certificates is fetched; that can be switched off
- Keyboard for everything, a screen reader interface, English and Georgian

![The list and an open letter, in the demo](docs/fosta.webp)

## State

Young. It is made for and tested against Stalwart 0.15 and 1.3. It has also been tried with Cyrus IMAP, Apache James and TMail, on one
computer, with one fresh server of each; [what does not work there](#other-servers) is written down below.
**There has been no independent security audit**;
[SECURITY.md](SECURITY.md) says how to report a weakness. Keep another mail client beside it, and do not trust it with secrets that would
harm somebody.

It needs Linux and a Wayland compositor. x86-64 is what it is developed on. On aarch64 the workflows here build it and run the unit tests;
nobody has used it there with a screen yet.

### Other servers

- **Cyrus IMAP 3.12**: mail, drafts, files, rules and the automatic reply work. Contacts and calendars work where Cyrus was built with them;
  the packages of some systems leave them out. Cyrus keeps no name and no signature for the sender, so Fosta keeps them on each computer.
  Nothing can be shared with others from Fosta; what others share with you appears.
- **Apache James 3.9**, and **TMail 1.0**, which is built on it: mail, drafts, files and the automatic reply work. They have no contacts, no
  calendars and no rules over JMAP, and Fosta does not offer them there. Whom you block Fosta sorts out itself, while it runs. Mailboxes stand
  in the order that the server gives them. James sometimes does not answer a request; Fosta then goes on with the rest after a minute or two.
- At all three, letters that are to go later are held by Fosta and go only while it runs. When the line breaks just as a letter is sent, Fosta
  cannot ask them whether it went: it says so, and you decide whether to send it again.

## Build

GCC 15 or newer (C23 with `#embed`) and GNU make:

    make                 # build/fosta
    build/fosta --demo   # a made-up mailbox: no account, no network
    make release && sudo make install

## Nix

    nix run github:LashaKamadadze/fosta -- --demo

In a flake, with your own nixpkgs (it needs GCC 15 or newer, so nixos-26.05 or later):

    inputs.fosta.url = "github:LashaKamadadze/fosta";
    inputs.fosta.inputs.nixpkgs.follows = "nixpkgs";

NixOS, in a module that gets `inputs`:

    environment.systemPackages = [ inputs.fosta.packages.${pkgs.stdenv.hostPlatform.system}.default ];
    xdg.mime.defaultApplications."x-scheme-handler/mailto" = "ge.fosta.Mail.desktop";

or `nixpkgs.overlays = [ inputs.fosta.overlays.default ];`, then `pkgs.fosta`. `nix develop` gives the compiler and tools, `nix flake check`
runs every unit test. There is no binary cache; it compiles in a minute or two.

## Test

    make test                        # unit tests; some need fonts and programs that `nix flake check` brings
    tests/gate/run.sh quick          # build, unit tests, scripts, pictures
    tests/gate/run.sh full           # also sanitizers, clang, static analysis, fuzzing, the simulator, live tests against Stalwart

- **Live tests** start a real server in a network of its own and use the program as a person would. Nothing leaves the computer.
- **The simulator** (`tests/sim`) runs the whole program with a simulated clock, disk, network and server. One number, the seed, gives
  a run with crashes, power cuts, full disks and broken connections, and repeats it to the byte. It checks that no letter is lost,
  sent twice, sent to the wrong person or sent in clear.

The numbers in comments and names of tests, such as (519), are those of the defects they were written for.

## Where things are

- [docs/architecture.md](docs/architecture.md): modules, threads, who owns what
- [docs/sandbox.md](docs/sandbox.md): what is read where, and how it is locked in
- [docs/headless.md](docs/headless.md): driving the program with a script, without a screen
- [docs/keyboard.md](docs/keyboard.md): everything by keyboard

## Licence

MIT, see [LICENSE](LICENSE). Data published by others is listed in [NOTICE](NOTICE).
