{
  description = "Fosta: a mail client for Wayland that speaks JMAP";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      # It speaks Wayland and the like directly, so it is for Linux only
      forSystems =
        f:
        nixpkgs.lib.genAttrs [
          "x86_64-linux"
          "aarch64-linux"
        ] (system: f nixpkgs.legacyPackages.${system});
    in
    {
      # For a configuration, with its own nixpkgs: `nixpkgs.overlays = [ fosta.overlays.default ];`, then `pkgs.fosta`
      overlays.default = final: _prev: { fosta = final.callPackage ./nix/package.nix { }; };

      # Or without an overlay: `fosta.packages.${system}.default`
      packages = forSystems (pkgs: rec {
        fosta = pkgs.callPackage ./nix/package.nix { };
        default = fosta;
      });

      checks = forSystems (
        pkgs:
        let
          inherit (self.packages.${pkgs.stdenv.hostPlatform.system}) fosta;
        in
        {
          inherit fosta;
          tests = pkgs.callPackage ./nix/tests.nix { inherit fosta; };
          desktop = pkgs.callPackage ./nix/desktop.nix { inherit fosta; };
        }
      );

      # Loaded by direnv (.envrc), or by hand with `nix develop`
      devShells = forSystems (pkgs: {
        default = pkgs.mkShell {
          packages = with pkgs; [
            gcc # the C compiler (also gives you `cc`)
            clang-tools # clangd (LSP), clang-format, clang-tidy
            pkg-config # finds the compiler flags of what the tests compare with
            man-pages # `man 3 printf`, `man 2 open`, ...
            man-pages-posix # `man 3p ...` POSIX reference pages
            jq # read JMAP responses in the terminal
            gdb # debugger
            valgrind # memory checker
          ];

          # Tells `man` where the pages are; the final `:` keeps the system ones
          MANPATH = "${pkgs.man-pages}/share/man:${pkgs.man-pages-posix}/share/man:";
        };
      });

      formatter = forSystems (pkgs: pkgs.nixfmt-tree);
    };
}
