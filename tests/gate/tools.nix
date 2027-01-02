# What the gate needs and the build does not: tests/gate/tools.sh links it to build/gate/tools
# The nixpkgs of flake.lock: the pictures stay the same when the system gets a new one
with import (builtins.fetchTree (builtins.fromJSON (builtins.readFile ../../flake.lock)).nodes.nixpkgs.locked) { };
linkFarm "fosta-gate-tools" {
  clang = clang;
  cppcheck = cppcheck;
  clang-tools = clang-tools;
  strace = strace;
  openssl = openssl;
  gnupg = gnupg; # these two open what we have encrypted: tests/app/audit/bcc_alone.py
  rsop = rsop;
  sequoia-sq = sequoia-sq; # with gnupg, rsop, openssl and these: tests/pgp/interop.sh, interop-smime.sh
  nss = nss.tools;
  java = jdk_headless;
  bcprov = fetchurl { url = "https://repo1.maven.org/maven2/org/bouncycastle/bcprov-jdk18on/1.87/bcprov-jdk18on-1.87.jar"; hash = "sha256-EtLT3YKp7BXpLsfHlD7mT2CXxtwSwH6YTxaTt3Vluao="; };
  bcpkix = fetchurl { url = "https://repo1.maven.org/maven2/org/bouncycastle/bcpkix-jdk18on/1.87/bcpkix-jdk18on-1.87.jar"; hash = "sha256-pEviZg1y7YhnM3K4zC1TolparycSL7gD7ZPwcUdTaqE="; };
  bcutil = fetchurl { url = "https://repo1.maven.org/maven2/org/bouncycastle/bcutil-jdk18on/1.87/bcutil-jdk18on-1.87.jar"; hash = "sha256-r0bdOBVT/cRmzQwY+L8hRMfby3M37uPhbKsV6WYT3fA="; };
  poppler = poppler-utils;
  curl = curl;
  jq = jq;
  python = python3.withPackages (p: [
    p.numpy
    p.pillow
    p.qrcode # tests/letters: a letter with a ticket
  ]);
  # The pictures must not depend on the fonts of whoever runs the gate; the same as in flake.nix
  "fonts.conf" = runCommand "fonts.conf" {
    whole = makeFontsConf {
      fontDirectories = [
        inter
        nerd-fonts.jetbrains-mono
        noto-fonts
        noto-fonts-cjk-sans
        noto-fonts-cjk-serif
        noto-fonts-color-emoji
        liberation_ttf
        dejavu_fonts
        freefont_ttf
        gyre-fonts
        unifont
      ];
    };
  } "grep -vE '<include|<dir[^>]*>(~|/usr|/nix/var|fonts<)' $whole >$out"; # nothing of the system's
  tzdata = tzdata;
}
