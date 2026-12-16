#!/bin/sh
# Builds a dummy libretro core and runs Gallium against it headless (SDL dummy video/audio):
# frames run, SRAM saved and reloaded, core options applied, hardware-render cores handed back with status 3.
# usage: test/run.sh [outdir]      (needs gcc and the SDL2 dev files)
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}; mkdir -p "$out"; out=$(cd "$out" && pwd)
[ -x "$here/../build/gallium" ] || make -C "$here/.." >/dev/null
gallium="$here/../build/gallium"
gcc -std=gnu11 -O1 -Wall -Wextra -shared -fPIC -I"$here/../include" -o "$out/dummy_libretro.so" "$here/dummycore.c"
rm -rf "$out/saves" "$out/opts"; mkdir -p "$out/saves" "$out/opts" "$out/bios"
printf 'GAME-DATA' >"$out/Game.bin"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy GALLIUM_SAVE_DIR="$out/saves" GALLIUM_OPTIONS_DIR="$out/opts" \
	GALLIUM_SYSTEM_DIR="$out/bios" GALLIUM_VOLUME_FILE="$out/none" GALLIUM_INPUTMAP="$out/none" GALLIUM_FRAMES=90
fail() { echo "FAIL: $1"; exit 1; }
byte() { od -An -tu1 -j"$2" -N1 "$1" | tr -d ' '; }

"$gallium" "$out/dummy_libretro.so" "$out/Game.bin" 2>"$out/run1.log" || fail "run 1 exited $?"
grep -q "90 frames" "$out/run1.log" || fail "did not run 90 frames"
[ "$(byte "$out/saves/Game.srm" 0)" = 90 ] || fail "SRAM not saved (frame counter)"
[ "$(byte "$out/saves/Game.srm" 1)" = 0 ] || fail "default option should be red (0)"
echo "ok: runs, saves SRAM"

printf 'dummy_color = "blue"\n' >"$out/opts/dummy_libretro.cfg"
GALLIUM_FRAMES=30 "$gallium" "$out/dummy_libretro.so" "$out/Game.bin" 2>"$out/run2.log" || fail "run 2 exited $?"
[ "$(byte "$out/saves/Game.srm" 1)" = 2 ] || fail "core option 'blue' not applied"
echo "ok: core options"

DUMMY_HW=1 "$gallium" "$out/dummy_libretro.so" "$out/Game.bin" 2>"$out/run3.log" && fail "hardware core should not run" || rc=$?
[ "$rc" = 3 ] || fail "hardware core: expected status 3, got $rc"
echo "ok: hardware-render core handed back (status 3)"

"$gallium" "$out/dummy_libretro.so" "$out/missing.bin" 2>/dev/null && fail "missing content should fail" || rc=$?
[ "$rc" != 0 ] || fail "missing content accepted"
echo "ok: bad content refused"
echo "all checks passed"
