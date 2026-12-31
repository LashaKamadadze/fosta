# Fosta

A mail client for Wayland that speaks [JMAP](https://jmap.io), written in C. It links libc and nothing else: Wayland, TLS 1.3,
fonts, HTML, pictures, PDF, OpenPGP and S/MIME are its own code. *Fosta* (ფოსტა) is Georgian for "post".

- Mail, calendar and contacts, with several accounts
- Works without a connection: everything happens at once, is sent afterwards, and can be undone
- Encrypted and signed letters (OpenPGP with Autocrypt, S/MIME)
- Letters, pictures and documents are read in separate, locked-down processes; nothing remote is loaded without permission
- Keyboard for everything, a screen reader interface, English and Georgian

![The list and an open letter, in the demo](docs/fosta.webp)

## State

Young. It is made for and tested against Stalwart 0.15 and 1.3. **Do not use it with Cyrus or Apache James yet**: they have been tried, and
there are serious faults (with James letters leave without their words, with Cyrus a letter can leave without its sender's address).
**There has been no independent security audit**;
[SECURITY.md](SECURITY.md) says how to report a weakness. Keep another mail client beside it, and do not trust it with secrets that would
harm somebody.

It needs Linux and a Wayland compositor. x86-64 is what it is developed on. On aarch64 it is built by the workflows here and most tests
pass, but after a private key was exported or a password typed, traces of it can stay in the program's memory there; that is being repaired.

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
