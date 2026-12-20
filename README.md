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

Not in Gallium: save states, cheats, netplay, rewind, and RetroArch's own on-screen menu. The in-game side menu is galla-gamemenu's overlay (see Side menu below); the HUD counters below are supported. Hardware-rendered cores that use OpenGL ES 2.0-3.1 run in Gallium itself. Cores that need desktop OpenGL, Vulkan or
GLES above 3.1, or a device with no usable GL ES context, and zipped content for cores that want a plain file, make it exit with
status **3**; `galla-session` then starts the same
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
  name means no shader). The side menu's **Shader** item cycles None, Smooth, Scanlines and then
  every shader file, sorted by menu name. The pick lasts for that game.
- **Parameters:** `#pragma parameter` lines are not read, so a shader runs with its default values (what its `#define`s say
  when `PARAMETER_UNIFORM` is not set).
- **Failure is not fatal:** a shader that does not compile is logged (`ROMS:/galla/gallium-last.log`) and the game runs
  without it; the menu skips it. With no GL ES 2 context (software or dummy video), or `GALLIUM_GL=0`, Gallium uses the SDL
  renderer, where the Shader item offers None, Smooth and Scanlines only.

Hardware-rendered cores that ask for OpenGL ES 2.0 to 3.1 (e.g. Dolphin) run in Gallium: the core renders into an FBO that Gallium
shows through the same shader / menu / HUD path, on the GPU. Cores that need desktop OpenGL, Vulkan or GLES above 3.1, or a
device without a usable GL ES context, still exit with status 3 and go to RetroArch.

## Build / test on a PC

    make          # needs the SDL2 and zlib dev files (the GL ES 2 declarations come with SDL)
    make test     # headless: dummy core, SRAM, core options, hardware-core hand-over; with xvfb-run and Mesa also shaders

`GALLIUM_WINDOW=1` runs in a window (arrows, X/Z = A/B, S/A = X/Y, Q/W = L/R, Enter, Tab = Menu, Right Shift, Esc).
Other variables: `GALLIUM_SYSTEM_DIR`, `GALLIUM_SAVE_DIR`, `GALLIUM_OPTIONS_DIR`, `GALLIUM_VOLUME_FILE`, `GALLIUM_INPUTMAP`,
`GALLIUM_FRAMES=<n>`, `GALLIUM_VERBOSE=1`. For shaders: `GALLIUM_SHADER=<name or path to a .glsl>`, `GALLIUM_SHADER_FILE`,
`GALLIUM_SHADER_DIRS=<dir:dir>`, `GALLIUM_GL=0`, and `GALLIUM_DUMP=<file.ppm>` (with `GALLIUM_FRAMES`: write the last frame, used
by the tests).

    GALLIUM_WINDOW=1 GALLIUM_SHADER_DIRS=test/shaders GALLIUM_SHADER=lcd-grid build/gallium core_libretro.so game.bin

`include/libretro.h` is from [libretro-common](https://github.com/libretro/libretro-common) (MIT).


## Side menu

Gallium has no menu of its own. The in-game side menu (a tap of **Menu**: Resume / Restart / Shader / Quit) is the one GallaOS' `galla-gamemenu` daemon draws for RetroArch: it reads the pad, pauses the game and shows the panel as a full-screen image overlay. Gallium takes part the same way RetroArch does:

- **Commands on stdin.** `galla-session` starts Gallium with the command FIFO (`/run/galla/ra.cmd`) as its stdin. Gallium reads `PAUSE_TOGGLE` (stop or resume running the core; the last frame stays up), `RESET`, `QUIT`, `OVERLAY_GOTO <n>` (show overlay screen n, 0 = none) and `SHADER_NEXT`. Anything else (`MUTE`, `VOLUME_UP`, ...) is ignored: the volume comes from `ROMS:/galla/volume`. When stdin is a terminal or `/dev/null` nothing is read.
- **The overlay screens.** `gamemenu.cfg` (`GALLIUM_OVERLAY_CFG`, default `/run/galla/gamemenu/gamemenu.cfg`) lists the PNG screens (8-bit RGBA, as galla-gamemenu writes them). The screen being shown is decoded with zlib and alpha-blended over the whole picture, under the HUD, on both the GL ES 2 and the SDL renderer path. No cfg means no overlay.
- **Menu + Select** still quits straight from Gallium, paused or not.

## Performance HUD

Gallium draws the same on-screen counters RetroArch gets from galla-session, from the same switches: **Settings > Show FPS**
(`ROMS:/galla/showfps` = `1` forces the FPS row on) and `ROMS:/galla/overlay.conf` (else `/etc/galla/overlay.conf`). No overlay
image asset is needed.

| Key (`1`/`0`) | Row |
|---|---|
| `fps_show` | `FPS`, refreshed every `fps_update_interval` seconds (1-60, default 1) |
| `framecount_show` | `FRAME`: frames presented by Gallium |
| `memory_show` | `MEM used/total MB` from `/proc/meminfo` |
| `statistics_show` | `CORE` name and `VIDEO` mode (GL ES version for hardware cores, GL ES 2, or SDL) |
| `core_status_enable` | frame size and core FPS, audio rate, frames skipped to keep up |

Only rows whose switch is on **and** that have data are drawn (no `MEM` row if `/proc/meminfo` is unreadable), and the panel
sizes itself to the rows shown. Older `showframecount` / `showstats` files still work when `overlay.conf` does not set the key.
