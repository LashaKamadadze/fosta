{
  description = "Fosta: a mail client for Wayland that speaks JMAP";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs =
    { nixpkgs, ... }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
      # It speaks Wayland and the like directly, so the program itself is for Linux only
      forLinux =
        f:
        nixpkgs.lib.genAttrs (builtins.filter (nixpkgs.lib.hasSuffix "linux") systems) (
          system: f nixpkgs.legacyPackages.${system}
        );
      # Only what the build reads, so that notes and build directories do not cause a new one
      source =
        let
          fs = nixpkgs.lib.fileset;
        in
        fs.toSource {
          root = ./.;
          fileset = fs.unions [
            ./LICENSE
            ./Makefile
            ./NOTICE
            ./packaging
            ./src
            ./tests
          ];
        };
      fosta =
        pkgs:
        pkgs.stdenv.mkDerivation {
          pname = "fosta";
          version = "0.1";
          src = source;
          enableParallelBuilding = true;
          makeFlags = [ "PREFIX=${placeholder "out"}" ];
          buildFlags = [ "release" ]; # what `make install` takes, so that nothing is compiled twice
          # It links libc alone. Fonts, certificates and the keymap are found on the system it runs on
          doInstallCheck = true;
          installCheckPhase = ''
            if ldd $out/bin/fosta | grep -vE 'linux-vdso|ld-linux|lib(c|m|pthread)\.so'; then
              echo "fosta links something other than libc"; exit 1
            fi
            $out/bin/fosta --version
          '';
          meta = {
            description = "Mail client for Wayland that speaks JMAP";
            license = pkgs.lib.licenses.mit;
            mainProgram = "fosta";
            platforms = pkgs.lib.platforms.linux;
          };
        };
    in
    {
      packages = forLinux (pkgs: {
        default = fosta pkgs;
      });
      apps = forLinux (pkgs: {
        default = {
          type = "app";
          program = "${fosta pkgs}/bin/fosta";
          meta.description = "Mail client for Wayland that speaks JMAP";
        };
      });
      checks = forLinux (pkgs: {
        default = (fosta pkgs).overrideAttrs (old: {
          pname = "fosta-tests";
          # What the tests compare with or talk to; none of it goes into the program
          nativeBuildInputs = [
            pkgs.dbus
            pkgs.procps
          ];
          env = {
            FONTCONFIG_FILE = pkgs.makeFontsConf {
              fontDirectories = with pkgs; [
                inter
                noto-fonts
                noto-fonts-cjk-sans
                noto-fonts-color-emoji
                liberation_ttf # the widths of Helvetica and Times, for PDFs that do not bring their fonts
              ];
            };
            TZDIR = "${pkgs.tzdata}/share/zoneinfo";
            TZ = "Asia/Tbilisi";
            SSL_CERT_FILE = "${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt";
            SYS_PYTHON = "${
              pkgs.python3.withPackages (p: [
                p.dbus-next
                p.pygobject3
              ])
            }/bin/python3";
            SYS_KEYRING = "${pkgs.gnome-keyring}/bin/gnome-keyring-daemon";
            SYS_SECRET_TOOL = "${pkgs.libsecret}/bin/secret-tool";
            SYS_SWTPM = "${pkgs.swtpm}/bin/swtpm";
            SYS_ATSPI = "${pkgs.at-spi2-core}";
            GI_TYPELIB_PATH = pkgs.lib.makeSearchPath "lib/girepository-1.0" [
              pkgs.at-spi2-core
              pkgs.glib.out
              pkgs.gobject-introspection-unwrapped
            ];
          };
          buildPhase = ''
            export HOME=$TMPDIR/home XDG_RUNTIME_DIR=$TMPDIR/run
            mkdir -p -m 700 $HOME $XDG_RUNTIME_DIR
            make test JOBS=$NIX_BUILD_CORES
          '';
          installPhase = "touch $out";
          doInstallCheck = false;
        });
      });

      # Loaded by direnv (.envrc), or by hand with `nix develop`
      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell {
          packages =
            with pkgs;
            [
              # Tools
              gcc # the C compiler (also gives you `cc`)
              clang-tools # clangd (LSP), clang-format, clang-tidy
              pkg-config # finds the compiler flags for the libraries below
              man-pages # `man 3 printf`, `man 2 open`, ...
              man-pages-posix # `man 3p ...` POSIX reference pages
              jq # read JMAP responses in the terminal
            ]
            ++ lib.optionals stdenv.hostPlatform.isLinux [
              gdb # debugger
              valgrind # memory checker
            ];

          # Tells `man` where the pages are; the final `:` keeps the system ones
          MANPATH = "${pkgs.man-pages}/share/man:${pkgs.man-pages-posix}/share/man:";
        };
      });
    };
}
