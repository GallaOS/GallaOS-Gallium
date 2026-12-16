# Gallium Loader

Gallium is a small libretro core loader for [GallaOS](https://github.com/GallaOS/GallaOS): the alternative to
RetroArch under **Configuration > Emulators > Core loader** in Xenon. One C file (`src/gallium.c`), SDL2 for video and
audio, evdev for input.

    gallium <core_libretro.so> <content file>

| | |
|---|---|
| Video | aspect-correct, nearest-neighbour; XRGB8888, RGB565 and 0RGB1555 cores. Through OpenGL ES 2 by default (using a built-in pass-through shader), or the SDL2 renderer when GL ES 2 is unavailable |
| Audio | SDL2 queue on the ALSA card galla-session picks; paced by the sound card; volume from `ROMS:/galla/volume` |
| Input | evdev pad (`galla-serialpad` first), buttons from `ROMS:/galla/inputmap`, hat d-pads, left stick; keyboard on a PC |
| Saves | `<saves>/<content name>.srm`, read at start, written every ~10 s when changed and on exit (same file names as RetroArch) |
| Core options | `ROMS:/galla/core-options/<core>.cfg` (`key = "value"`), the file Xenon's Emulators settings write |
| Quit | **Menu + Select**, SIGTERM, or the core's shutdown request |

Not in Gallium: overlays, save states, cheats, netplay, rewind. Cores that need a hardware (GL) context,
and zipped content for cores that want a plain file, make it exit with status **3**; `galla-session` then starts the same
game in RetroArch, so leaving Gallium selected is safe.

## Performance

Gallium now tries the OpenGL ES 2 renderer on every launch, even when no custom shader is installed. The built-in pass-through shader handles normal rendering, so supported handheld GPUs no longer get forced onto SDL's potentially software-rendered path just because the shader folder is empty. If GL ES 2 cannot be created, Gallium automatically falls back to SDL. Set `GALLIUM_GL=0` to force the compatibility SDL path.

The SDL streaming-texture fallback locks the texture and copies only visible row bytes, including support for cores that return padded frame pitches. It falls back to `SDL_UpdateTexture` if the renderer cannot provide a usable lock.

## Shaders

Gallium runs the same single-pass `.glsl` shaders as GallaOS' RetroArch setup: one file with a `VERTEX` and a `FRAGMENT`
stage picked by `#if defined(VERTEX)` / `#elif defined(FRAGMENT)`, GLSL ES 1.00, the RetroArch names `VertexCoord`,
`TexCoord`, `MVPMatrix`, `Texture`, `TextureSize`, `InputSize`, `OutputSize`, `FrameCount` and `FrameDirection`
(int or float). A `#version` line is honoured, and a fragment stage that sets no `precision` gets one.

- **Where they come from:** every `<name>.glsl` in `/usr/share/galla/shaders` and `ROMS:/galla/shaders` (the card wins a name
  clash). `none.glsl` is skipped: "None" is built in. The menu name is `// galla-name: ...` from the first lines of the file,
  or the file name made readable (`my-shader.glsl` is "My shader").
- **Which one runs:** the name in `ROMS:/galla/shader` (what Settings > Customisation > Shader writes; `none` or a missing
  name means no shader). A tap of **Menu** opens the pause menu, whose **Shader** item cycles None, Smooth, Scanlines and then
  every shader file, sorted by menu name. The pick lasts for that game.
- **Parameters:** `#pragma parameter` lines are not read, so a shader runs with its default values (what its `#define`s say
  when `PARAMETER_UNIFORM` is not set).
- **Failure is not fatal:** a shader that does not compile is logged (`ROMS:/galla/gallium-last.log`) and the game runs
  without it; the menu skips it. With no GL ES 2 context (software or dummy video), or `GALLIUM_GL=0`, Gallium uses the SDL
  renderer, where the menu offers None, Smooth and Scanlines only.

Hardware-rendered cores that ask for OpenGL ES 2.0 to 3.1 (e.g. Dolphin) run in Gallium: the core renders into an FBO that Gallium
shows through the same shader / menu / HUD path, on the GPU. Cores that need desktop OpenGL, Vulkan or GLES above 3.1, or a
device without a usable GL ES context, still exit with status 3 and go to RetroArch.

## Build / test on a PC

    make          # needs SDL2 dev files (nothing else: the GL ES 2 declarations come with SDL)
    make test     # headless: dummy core, SRAM, core options, hardware-core hand-over; with xvfb-run and Mesa also shaders

`GALLIUM_WINDOW=1` runs in a window (arrows, X/Z = A/B, S/A = X/Y, Q/W = L/R, Enter, Tab = Menu, Right Shift, Esc).
Other variables: `GALLIUM_SYSTEM_DIR`, `GALLIUM_SAVE_DIR`, `GALLIUM_OPTIONS_DIR`, `GALLIUM_VOLUME_FILE`, `GALLIUM_INPUTMAP`,
`GALLIUM_FRAMES=<n>`, `GALLIUM_VERBOSE=1`. For shaders: `GALLIUM_SHADER=<name or path to a .glsl>`, `GALLIUM_SHADER_FILE`,
`GALLIUM_SHADER_DIRS=<dir:dir>`, `GALLIUM_GL=0`, and `GALLIUM_DUMP=<file.ppm>` (with `GALLIUM_FRAMES`: write the last frame, used
by the tests).

    GALLIUM_WINDOW=1 GALLIUM_SHADER_DIRS=test/shaders GALLIUM_SHADER=lcd-grid build/gallium core_libretro.so game.bin

`include/libretro.h` is from [libretro-common](https://github.com/libretro/libretro-common) (MIT).


## Performance HUD

Gallium can draw a small in-game HUD without an external overlay asset. It reads
`/mnt/ROMS/galla/overlay.conf` and supports `fps_show`, `framecount_show`, and
`statistics_show` (`1` to enable, `0` to disable). The FPS value is refreshed once
per second; the frame counter is the number of frames presented by Gallium; the
statistics line identifies the active core. For backwards compatibility,
`/mnt/ROMS/galla/showfps` containing `1` enables the FPS counter when
`fps_show` is not set in `overlay.conf`.

RetroArch additionally supports `memory_show` and `core_status_enable` through
the same `overlay.conf` file. These OSD counters are separate from GallaOS'
pause-menu image overlay.
