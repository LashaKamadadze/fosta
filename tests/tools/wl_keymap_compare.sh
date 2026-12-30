#!/usr/bin/env bash
# Builds the comparison with libxkbcommon and runs it on the keymaps of many layouts.
set -e
cd "$(dirname "$0")/../.."
B=${B:-build/wl}
out=$(nix build --no-link --print-out-paths nixpkgs#libxkbcommon.out)
dev=$(nix build --no-link --print-out-paths nixpkgs#libxkbcommon.dev)
x11=$(nix build --no-link --print-out-paths nixpkgs#libx11.out)
mkdir -p "$B/keymaps"
make_map() { [ -s "$B/keymaps/$1" ] || "$out/bin/xkbcli" compile-keymap "${@:2}" >"$B/keymaps/$1"; }
make_map us_ge --layout us,ge --options grp:win_space_toggle
make_map ge --layout ge
for l in de ru fr es il gr pt br pl cz sk tr bg ua am ara ir th in jp kr cn se no dk fi is hu ro rs hr si lt lv ee ie gb ca ch be nl it by kz mn vn lk np; do make_map $l --layout $l; done
make_map us_dvorak --layout us --variant dvorak
make_map us_colemak --layout us --variant colemak
make_map us_intl --layout us --variant intl
make_map us_altgr-intl --layout us --variant altgr-intl
make_map de_neo --layout de --variant neo
make_map fr_bepo --layout fr --variant bepo
make_map gr_polytonic --layout gr --variant polytonic
make_map ge_ergonomic --layout ge --variant ergonomic
make_map de_fr_ru_il --layout de,fr,ru,il
make_map es_dvorak_gr --layout es,us,gr --variant ,dvorak,
make_map four --layout us,ru,de,ge --options grp:alt_shift_toggle,ctrl:nocaps,compose:ralt,lv3:lwin_switch
gcc -std=gnu23 -O1 -g -Wall -Wextra -fsanitize=address,undefined -Isrc -I"$dev/include" -o "$B/keymap_compare" \
  tests/tools/wl_keymap_compare.c src/wl/keymap.c src/wl/keysym.c src/wl/compose.c src/base/base.c -L"$out/lib" -Wl,-rpath,"$out/lib" -lxkbcommon
ASAN_OPTIONS=detect_leaks=0 "$B/keymap_compare" "$dev/include/xkbcommon/xkbcommon-keysyms.h" "$x11/share/X11/locale/"{en_US,pt_BR,el_GR,fi_FI,cs_CZ,am_ET}.UTF-8/Compose ${@:-"$B"/keymaps/*}
