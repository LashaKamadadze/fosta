#!/usr/bin/env bash
# The gate that nothing broken passes:
#   tests/gate/run.sh quick          about ten minutes: build, unit tests, scripts, pictures (dark, scale 1)
#   tests/gate/run.sh full           everything: first what computes, steps side by side (ROOM commands at once), then the live
#                                    tests, which mostly wait (DESK at once; the longest in parts, tests/gate/split.txt)
#                                    the live tests against Stalwart 0.15 and, where build/gate/stalwart1 or STALWART1 is one, 1.x
#   tests/gate/run.sh NAME ...       only these steps, or checks: build, unit, unit:tls, app, app:keyboard ...
#   ... --go-on                      goes on where the last run broke off, on the same copy; what was green stays
#   tests/gate/run.sh in COMMAND ... a command in the copy, with the surroundings the gate gives its checks
#   tests/gate/run.sh flaky [20]     every test so many times (flaky.py)
#   tests/gate/run.sh mutants        do the tests notice when the program is broken? (mutate.py)
#   tests/gate/run.sh list           the steps
#   tests/gate/run.sh same [PROGRAM] is this program (build/fosta), and is this tree, what the last run has tested?
# It works on a copy of the tree (build/gate/tree), so that nobody's half-saved file gets in, builds
# there and only there, and says what is red, since when and whose it is (build/gate/page.md, by --record).
# The exit code is 0 only when all is green. Logs: build/gate/last/
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/gate
if ! cat tests/gate/tools.nix tests/sys_env.sh | cmp -s - build/gate/tools.for || grep -oE "/nix/store/[^/:]+" build/gate/sys.env | sort -u | xargs ls -d 2>&1 >/dev/null | grep -q .; then
    nix build --impure -f tests/gate/tools.nix -o build/gate/tools
    tests/sys_env.sh env | grep -E '^(SYS_|GI_)' >build/gate/sys.env
    echo "SYS_DBUS=$(tests/sys_env.sh sh -c 'command -v dbus-daemon')" >>build/gate/sys.env
    echo "STALWART=$(nix build --print-out-paths -o build/gate/stalwart nixpkgs#stalwart | head -1)/bin/stalwart" >>build/gate/sys.env
    cat tests/gate/tools.nix tests/sys_env.sh >build/gate/tools.for
fi
# The compiler's surroundings lie in a small directory of their own, so that nix does not copy the whole tree into its store each time
if ! cmp -s flake.nix ~/.cache/fosta-dev/flake.nix || ! cmp -s flake.lock ~/.cache/fosta-dev/flake.lock; then mkdir -p ~/.cache/fosta-dev; cp flake.nix flake.lock ~/.cache/fosta-dev/; fi
exec nix develop ~/.cache/fosta-dev -c build/gate/tools/python/bin/python3 -B tests/gate/gate.py "$@"
