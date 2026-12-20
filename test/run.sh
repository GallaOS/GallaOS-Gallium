#!/bin/sh
# Builds a dummy libretro core and runs Gallium against it headless (SDL dummy video/audio):
# frames run, SRAM saved and reloaded, core options applied, hardware-render cores handed back with status 3.
# With xvfb-run (and Mesa's software GL ES) it also renders through the shader path and checks real pixels.
# usage: test/run.sh [outdir]      (needs gcc and the SDL2 dev files; GALLIUM_REQUIRE_GL=1 makes a missing GL a failure)
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}; mkdir -p "$out"; out=$(cd "$out" && pwd)
[ -x "$here/../build/gallium" ] || make -C "$here/.." >/dev/null
gallium="$here/../build/gallium"
gcc -std=gnu11 -O1 -Wall -Wextra -shared -fPIC -I"$here/../include" -o "$out/dummy_libretro.so" "$here/dummycore.c"
rm -rf "$out/saves" "$out/opts"; mkdir -p "$out/saves" "$out/opts" "$out/bios"
printf 'GAME-DATA' >"$out/Game.bin"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy GALLIUM_SAVE_DIR="$out/saves" GALLIUM_OPTIONS_DIR="$out/opts" \
	GALLIUM_SYSTEM_DIR="$out/bios" GALLIUM_VOLUME_FILE="$out/none" GALLIUM_INPUTMAP="$out/none" GALLIUM_FRAMES=90 \
	GALLIUM_SHADER_FILE="$out/none" GALLIUM_SHADER_DIRS="$out/none" 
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

# A shader is chosen but there is no GL ES context (dummy video): the game still runs, without it.
GALLIUM_SHADER=lcd-grid GALLIUM_SHADER_DIRS="$here/shaders" "$gallium" "$out/dummy_libretro.so" "$out/Game.bin" 2>"$out/run4.log" || fail "no-GL run exited $?"
grep -q "needs OpenGL ES, running without it" "$out/run4.log" || fail "no-GL fallback not reported"
grep -q "video: SDL renderer" "$out/run4.log" || fail "no-GL run should use the SDL renderer"
grep -q "90 frames" "$out/run4.log" || fail "no-GL run did not run 90 frames"
echo "ok: shader without GL ES falls back to the SDL renderer"

# ---- the side menu: galla-gamemenu drives Gallium through stdin commands and an overlay cfg (PNG screens)
if command -v python3 >/dev/null 2>&1; then
	mkdir -p "$out/ov"
	python3 - "$out/ov" <<'PY'
import sys, zlib, struct
def png(path, w, h, px):
    raw = b"".join(b"\x00" + bytes(px) * w for _ in range(h))
    def ch(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + ch(b"IDAT", zlib.compress(raw)) + ch(b"IEND", b""))
d = sys.argv[1]
png(d + "/hidden.png", 16, 16, (0, 0, 0, 0))
png(d + "/blue.png", 16, 16, (0, 0, 255, 255))
open(d + "/gamemenu.cfg", "w").write('overlays = 2\noverlay0_overlay = "hidden.png"\noverlay1_overlay = "blue.png"\n')
PY
	( printf 'OVERLAY_GOTO 1\nPAUSE_TOGGLE\n'; sleep 1; printf 'OVERLAY_GOTO 0\nRESET\nSHADER_NEXT\nVOLUME_UP\nPAUSE_TOGGLE\n'; sleep 1; printf 'QUIT\n' ) |
		env GALLIUM_FRAMES=100000 GALLIUM_OVERLAY_CFG="$out/ov/gamemenu.cfg" timeout 30 "$gallium" "$out/dummy_libretro.so" "$out/Game.bin" 2>"$out/menu.log" || fail "side-menu commands: exit $? (hang or crash)"
	grep -q "cannot read" "$out/menu.log" && fail "overlay PNG not read: $(cat "$out/menu.log")"
	grep -q " frames" "$out/menu.log" || fail "side-menu run did not end normally"
	echo "ok: side menu commands (pause, overlay, reset, shader, quit) over stdin"
else
	echo "skip: side menu (python3 not installed)"
fi

# ---- the shader path: real pixels, through a software GL ES 2 under Xvfb
if ! command -v xvfb-run >/dev/null 2>&1; then
	[ -z "$GALLIUM_REQUIRE_GL" ] || fail "xvfb-run not installed"
	echo "skip: shader rendering (xvfb-run not installed)"; echo "all checks passed"; exit 0
fi
unset SDL_VIDEODRIVER
rm -f "$out/opts/dummy_libretro.cfg"              # back to the default (red) gradient the pixel checks expect
export GALLIUM_WINDOW=1 GALLIUM_FRAMES=20 GALLIUM_SHADER_DIRS="$here/shaders" LIBGL_ALWAYS_SOFTWARE=1
# window is 640x480, the 160x144 game is letterboxed to 533x480 (bars 53 px wide); on frame 20 column x shows (x + 20) & 255
px() {     # px file x y -> "r g b" of a pixel of the PPM that GALLIUM_DUMP wrote
	w=$(sed -n 2p "$1" | cut -d' ' -f1); hl=$(head -n3 "$1" | wc -c)
	od -An -tu1 -j$((hl + ($3 * w + $2) * 3)) -N3 "$1" | tr -s ' ' | sed 's/^ //'
}
glrun() {  # glrun name [VAR=value ...]  -> $out/name.ppm and $out/name.log
	n=$1; shift
	env GALLIUM_DUMP="$out/$n.ppm" "$@" xvfb-run -a -s "-screen 0 800x600x24" "$gallium" "$out/dummy_libretro.so" "$out/Game.bin" >"$out/$n.log" 2>&1 || fail "$n exited $?"
}
glrun plain GALLIUM_SHADER=none
if grep -q "plain SDL renderer" "$out/plain.log"; then
	[ -z "$GALLIUM_REQUIRE_GL" ] || fail "no GL ES 2 here: $(cat "$out/plain.log")"
	echo "skip: shader rendering (no GL ES 2 in this environment)"; echo "all checks passed"; exit 0
fi
grep -q "video: GL ES 2, shader: None" "$out/plain.log" || fail "GL path not used"

# GL ES must also be preferred when no external shader files are installed.
glrun builtin_only GALLIUM_SHADER=none GALLIUM_SHADER_DIRS="$out/no-shaders"
grep -q "video: GL ES 2, shader: None" "$out/builtin_only.log" || fail "built-in GL path not used without external shaders"

set -- $(px "$out/plain.ppm" 320 240); r0=$1
[ "$r0" -ge 99 ] && [ "$r0" -le 101 ] && [ "$2" = 0 ] && [ "$3" = 0 ] || fail "pass-through pixel is '$(px "$out/plain.ppm" 320 240)', expected about '100 0 0'"
[ "$(px "$out/plain.ppm" 5 240)" = "0 0 0" ] || fail "letterbox bar is not black"
echo "ok: GL path draws the game, letterboxed (centre pixel red $r0)"

glrun inv GALLIUM_SHADER=invert
[ "$(px "$out/inv.ppm" 320 240)" = "$((255 - r0)) 255 255" ] || fail "invert shader: got '$(px "$out/inv.ppm" 320 240)'"
[ "$(px "$out/inv.ppm" 5 240)" = "0 0 0" ] || fail "invert shader painted the letterbox bar"
grep -q "shader: Invert (test)" "$out/inv.log" || fail "galla-name not used for the shader's name"
echo "ok: custom shader (#version line, int FrameCount, galla-name) changes the picture"

for sh in lcd-grid lcd3x dmg; do                 # the shaders GallaOS ships must compile and visibly do something
	glrun "s_$sh" GALLIUM_SHADER=$sh
	grep -q "gallium: shader $sh" "$out/s_$sh.log" && fail "shader $sh did not compile: $(cat "$out/s_$sh.log")"
	cmp -s "$out/plain.ppm" "$out/s_$sh.ppm" && fail "shader $sh left the picture unchanged"
done
echo "ok: shipped shaders (lcd-grid, lcd3x, dmg) compile and change the picture"

glrun broken GALLIUM_SHADER=broken
grep -q "shader broken (fragment)" "$out/broken.log" || fail "broken shader's compile error not logged"
grep -q "shader: None" "$out/broken.log" && cmp -s "$out/plain.ppm" "$out/broken.ppm" || fail "broken shader should fall back to plain output"
glrun missing GALLIUM_SHADER=nope
grep -q "shader 'nope' not found" "$out/missing.log" || fail "unknown shader name not reported"
echo "ok: a broken or missing shader falls back to the plain picture"

printf 'invert\n' >"$out/shader"                  # the file the launcher's Settings write (ROMS:/galla/shader)
glrun fromfile GALLIUM_SHADER_FILE="$out/shader"
[ "$(px "$out/fromfile.ppm" 320 240)" = "$((255 - r0)) 255 255" ] || fail "shader named in the shader file not applied"
echo "ok: shader chosen in the shader file"

for v in "DUMMY_PITCH=1" "GALLIUM_GL_NOBGRA=1" "DUMMY_FMT=565" "DUMMY_FMT=1555" "DUMMY_FMT=565 DUMMY_PITCH=1" "DUMMY_FMT=1555 DUMMY_PITCH=1"; do
	glrun fmt GALLIUM_SHADER=none $v
	set -- $(px "$out/fmt.ppm" 320 240)
	[ "$1" -ge 97 ] && [ "$1" -le 101 ] && [ "$2" = 0 ] && [ "$3" = 0 ] || fail "pixel upload ($v): got '$*', expected about '100 0 0'"
done
echo "ok: XRGB8888 (BGRA and swizzled), RGB565 and 0RGB1555 frames, padded rows"
if [ -f "$out/ov/gamemenu.cfg" ]; then
	printf 'OVERLAY_GOTO 1\n' | glrun overlay GALLIUM_OVERLAY_CFG="$out/ov/gamemenu.cfg" GALLIUM_SHADER=none
	[ "$(px "$out/overlay.ppm" 320 240)" = "0 0 255" ] && [ "$(px "$out/overlay.ppm" 5 240)" = "0 0 255" ] || fail "overlay not drawn full screen over the game: got '$(px "$out/overlay.ppm" 320 240)'"
	echo "ok: side-menu overlay drawn over the game"
fi
echo "all checks passed"
