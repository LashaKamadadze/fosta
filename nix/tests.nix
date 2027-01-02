# Every unit test, with what they compare with or talk to; none of it goes into the program
{
  lib,
  fosta,
  at-spi2-core,
  cacert,
  dbus,
  glib,
  gnome-keyring,
  gobject-introspection-unwrapped,
  inter,
  liberation_ttf,
  libsecret,
  makeFontsConf,
  noto-fonts,
  noto-fonts-cjk-sans,
  noto-fonts-color-emoji,
  procps,
  python3,
  swtpm,
  tzdata,
  valgrind,
}:

fosta.overrideAttrs {
  pname = "fosta-tests";

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../LICENSE
      ../Makefile
      ../NOTICE
      ../packaging
      ../src
      ../tests
    ];
  };

  nativeBuildInputs = [
    dbus
    procps
    valgrind # no branch and no address may depend on a key (crypto_ct)
  ];

  env = {
    FONTCONFIG_FILE = makeFontsConf {
      fontDirectories = [
        inter
        noto-fonts
        noto-fonts-cjk-sans
        noto-fonts-color-emoji
        liberation_ttf # the widths of Helvetica and Times, for PDFs that do not bring their fonts
      ];
    };
    TZDIR = "${tzdata}/share/zoneinfo";
    SSL_CERT_FILE = "${cacert}/etc/ssl/certs/ca-bundle.crt";
    SYS_PYTHON = "${
      python3.withPackages (p: [
        p.dbus-next
        p.pygobject3
      ])
    }/bin/python3";
    SYS_KEYRING = "${gnome-keyring}/bin/gnome-keyring-daemon";
    SYS_SECRET_TOOL = "${libsecret}/bin/secret-tool";
    SYS_SWTPM = "${swtpm}/bin/swtpm";
    SYS_ATSPI = "${at-spi2-core}";
    GI_TYPELIB_PATH = lib.makeSearchPath "lib/girepository-1.0" [
      at-spi2-core
      glib.out
      gobject-introspection-unwrapped
    ];
  };

  buildPhase = ''
    runHook preBuild
    export HOME=$TMPDIR/home XDG_RUNTIME_DIR=$TMPDIR/run
    mkdir -p -m 700 "$HOME" "$XDG_RUNTIME_DIR"
    make test JOBS="$NIX_BUILD_CORES"
    runHook postBuild
  '';
  installPhase = "touch $out";

  separateDebugInfo = false;
  doInstallCheck = false;
  outputChecks = { };
}
