# Gallium Loader

Gallium is a small libretro core loader for [GallaOS](https://github.com/GallaOS/GallaOS): the alternative to
RetroArch under **Configuration > Emulators > Core loader** in Xenon. One C file (`src/gallium.c`), SDL2 for video and
audio, evdev for input.

    gallium <core_libretro.so> <content file>

| | |
|---|---|
| Video | SDL2 renderer, aspect-correct, nearest-neighbour; XRGB8888, RGB565 and 0RGB1555 cores |
| Audio | SDL2 queue on the ALSA card galla-session picks; paced by the sound card; volume from `ROMS:/galla/volume` |
| Input | evdev pad (`galla-serialpad` first), buttons from `ROMS:/galla/inputmap`, hat d-pads, left stick; keyboard on a PC |
| Saves | `<saves>/<content name>.srm`, read at start, written every ~10 s when changed and on exit (same file names as RetroArch) |
| Core options | `ROMS:/galla/core-options/<core>.cfg` (`key = "value"`), the file Xenon's Emulators settings write |
| Quit | **Menu + Select**, SIGTERM, or the core's shutdown request |

Not in Gallium: menus, shaders, overlays, save states, cheats, netplay, rewind. Cores that need a hardware (GL) context,
and zipped content for cores that want a plain file, make it exit with status **3**; `galla-session` then starts the same
game in RetroArch, so leaving Gallium selected is safe.

## Build / test on a PC

    make          # needs SDL2 dev files
    make test     # headless: dummy core, SRAM, core options, hardware-core hand-over

`GALLIUM_WINDOW=1` runs in a window (arrows, X/Z = A/B, S/A = X/Y, Q/W = L/R, Enter, Right Shift, Esc).
Other variables: `GALLIUM_SYSTEM_DIR`, `GALLIUM_SAVE_DIR`, `GALLIUM_OPTIONS_DIR`, `GALLIUM_VOLUME_FILE`, `GALLIUM_INPUTMAP`,
`GALLIUM_FRAMES=<n>`, `GALLIUM_VERBOSE=1`.

`include/libretro.h` is from [libretro-common](https://github.com/libretro/libretro-common) (MIT).
