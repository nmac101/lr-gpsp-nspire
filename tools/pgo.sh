#!/bin/bash
# Profile-guided build of gpsp_libretro.tns. The core plays games under
# qemu-arm (tests/arm's replay, built with -fprofile-generate), and the
# calculator's build is compiled with what it counted: about 10% fewer
# instruction cache misses in a simulated ARM926 cache, 1-2% fewer
# instructions. Plain `make` builds without it.
#
# Needs the Ndless toolchain, qemu-arm ($QEMU) and, in $GBA_GAMES (default
# ~/nspire/build/testroms/gba/games), gba_bios.bin and any of: sma2.gba
# (Super Mario Advance 2), kirby.gba (Kirby & the Amazing Mirror),
# emerald.gba (Pokemon Emerald), sma4.gba with a state sma4_1.svs. More games
# played means fewer code paths left unprofiled (those are built as usual).
set -eu
cd "$(dirname "$0")/.."
ROOT=$PWD
G=${GBA_GAMES:-$HOME/nspire/build/testroms/gba/games}
QEMU=${QEMU:-qemu-arm}
B=tests/arm/build-pgo
DATA=$ROOT/pgo-data
command -v nspire-gcc >/dev/null || . ~/nspire/build/env.sh

rm -rf "$B" "$DATA"
mkdir -p "$DATA"
make -s -C tests/arm -j"$(nproc)" BUILD=build-pgo PGO="-fprofile-generate -fprofile-update=single" build-pgo/replay

played=0
play() {   # ROM STATE|- ROMBUF_MB FRAMES KEYS
  [ -f "$G/$1" ] || { echo "skipped: $1 (not in $G)"; return 0; }
  local state=$2
  [ "$state" = - ] || { state=$G/$state; [ -f "$state" ] || { echo "skipped: $1 (no $2)"; return 0; }; }
  "$QEMU" -cpu arm926 "$B/replay" "$G/$1" "$G/gba_bios.bin" "$state" "$3" 0 0 "$4" "tests/arm/replay/$5" | tail -1
  played=$((played + 1))
}
play sma2.gba - 8 3000 pgo_sma2.keys
play kirby.gba - 32 6000 pgo_kirby.keys
play emerald.gba - 32 9000 pgo_emerald.keys
play sma4.gba sma4_1.svs 32 900 pgo_sma4.keys
[ $played -gt 0 ] || { echo "no game to play: nothing built"; exit 1; }

# GCC looks for <directory>/<the object's full path, / as #>.gcda.
prefix=$DATA/$(echo "$ROOT/" | tr / '#')
for f in "$B"/*.gcda; do
  name=$(basename "$f" .gcda)
  case $name in
    core_stubs|replay) continue ;;
    core_*) name=${name#core_} ;;
    comm_*) name=${name#comm_} ;;
    front_*) name=${name#front_} ;;
  esac
  cp "$f" "$prefix$name.gcda"
done

# -fprofile-partial-training: code no game here ran (8bpp and affine layers,
# bitmap modes) is built for speed as usual, not for size.
make clean >/dev/null
make -j"$(nproc)" PGO_FLAGS="-fprofile-use=$DATA -fprofile-partial-training -Wno-missing-profile -Wno-coverage-mismatch" >/dev/null 2>&1 \
  || { echo "build failed: make PGO_FLAGS=... to see why"; exit 1; }
ls -l gpsp_libretro.tns
