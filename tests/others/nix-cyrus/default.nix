# Cyrus with a libical that has libicalvcard, for its contacts over JMAP (nixpkgs' libical 3 has none; 3.12.5 does not compile with libical 4).
# rev: a commit of github.com/cyrusimap/libical, as cyruslibs named it at that time
#   nix build --impure -f default.nix -o cyrus --cores 2      then CYRUS=$PWD/cyrus servers/go.sh cyrus ...
{ rev ? "6645e05753554108e72f5a761ab7c8c34a1dde34" }:
let
  pkgs = import (builtins.getFlake "nixpkgs").outPath { };
  libical = pkgs.libical.overrideAttrs {
    version = "cyrus";
    src = builtins.fetchTarball "https://github.com/cyrusimap/libical/archive/${rev}.tar.gz";
    patches = [ ];
    env.NIX_CFLAGS_COMPILE = "-Wno-error=discarded-qualifiers"; # a newer gcc than theirs
    cmakeFlags = [ "-DICAL_GLIB=False" "-DICAL_BUILD_DOCS=False" "-DICAL_GLIB_VAPI=False" "-DGOBJECT_INTROSPECTION=False" "-DLIBICAL_JAVA_BINDINGS=False" "-DLIBICAL_BUILD_EXAMPLES=False" "-DLIBICAL_BUILD_TESTING=False" "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
    doCheck = false;
    doInstallCheck = false;
  };
in
(pkgs.cyrus-imapd.override { inherit libical; enableUnitTests = false; }).overrideAttrs { doCheck = false; }
