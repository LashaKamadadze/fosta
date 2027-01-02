{
  lib,
  stdenv,
  versionCheckHook,
}:

stdenv.mkDerivation {
  pname = "fosta";
  # The program says the same (src/base/base.h); versionCheckHook compares the two
  version = "0.2.1";

  # Only what the build reads, so that a new line in the README compiles nothing
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../LICENSE
      ../Makefile
      ../NOTICE
      ../packaging
      ../src
    ];
  };

  __structuredAttrs = true;
  strictDeps = true;
  enableParallelBuilding = true;

  # The flags against overflows and the like stand in the Makefile, for every build
  makeFlags = [
    "CC=${stdenv.cc.targetPrefix}cc"
    "PREFIX=${placeholder "out"}"
    "NOSTRIP=1" # that is done here, by what follows
  ];
  buildFlags = [ "release" ]; # what `make install` takes, so nothing is compiled twice

  # The debug information goes to an output of its own, which nobody downloads who does not ask for it
  separateDebugInfo = true;
  stripAllList = [ "bin" ];

  doInstallCheck = true;
  nativeInstallCheckInputs = [ versionCheckHook ];

  # It links libc alone. Fonts, certificates and the keymap are found on the system it runs on
  outputChecks.out = {
    allowedReferences = [
      "out"
      stdenv.cc.libc
    ];
  };

  meta = {
    description = "Mail client for Wayland that speaks JMAP, with calendar and contacts";
    homepage = "https://github.com/LashaKamadadze/fosta";
    # MIT, with data that others publish: see NOTICE
    license =
      with lib.licenses;
      AND [
        mit
        bsd3
        unicode-30
      ];
    mainProgram = "fosta";
    platforms = [
      "x86_64-linux"
      "aarch64-linux"
    ];
    # `make install` draws the icons with a program that it has just built
    broken = !stdenv.buildPlatform.canExecute stdenv.hostPlatform;
  };
}
