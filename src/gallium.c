/*
 * gallium - Gallium Loader: a small libretro core loader for GallaOS.
 *
 *   gallium <core_libretro.so> <content file>
 *
 * Loads the core, runs it with SDL2 video/audio and evdev input (the button map is ROMS:/galla/inputmap, the same
 * file Xenon and RetroArch use), and gives it its saves (SRAM) and options (ROMS:/galla/core-options/<core>.cfg).
 * Menu + Select quits. The in-game side menu is galla-gamemenu's: it pauses and drives Gallium through commands on stdin
 * (PAUSE_TOGGLE, RESET, QUIT, OVERLAY_GOTO <n>, SHADER_NEXT) and Gallium draws its overlay PNGs on top of the game.
 * No save states: that is the point.
 *
 * Shaders: single-pass RetroArch-style GLSL (.glsl with VERTEX/FRAGMENT stages, as in GallaOS' shaders folders) run through
 * an OpenGL ES 2 video path. The shader named in ROMS:/galla/shader is used at start and the side menu's Shader item cycles through all
 * of them. Without a GL ES context (or without any shader file) the plain SDL renderer path is used, as before.
 *
 * Exit status: 0 = ended normally, 1 = error, 3 = this core/content cannot run here (a core needing desktop GL, Vulkan or GLES > 3.1,
 * no GL ES context for a hardware core, zipped content for a core that wants a file, ...). galla-session starts RetroArch instead when it sees 3.
 *
 * Environment (all optional): GALLIUM_SYSTEM_DIR, GALLIUM_SAVE_DIR, GALLIUM_OPTIONS_DIR, GALLIUM_VOLUME_FILE,
 * GALLIUM_INPUTMAP, GALLIUM_WINDOW=1 (a window instead of fullscreen), GALLIUM_FRAMES=<n> (quit after n frames),
 * GALLIUM_VERBOSE=1 (log the core's INFO/DEBUG lines too), GALLIUM_SHADER_FILE (the file holding the shader name),
 * GALLIUM_SHADER_DIRS (colon-separated shader folders, later ones win a name clash), GALLIUM_SHADER (a shader name, or the
 * path of a .glsl file, instead of the file), GALLIUM_GL=0 (never use the GL ES path), GALLIUM_DUMP=<file.ppm> (write the
 * last frame of a GALLIUM_FRAMES run, GL path only).
 */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1          /* SDL's own GL ES 2 declarations: no GLES2/gl2.h needed to build */
#include <SDL2/SDL_opengles2.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <math.h>
#include <zlib.h>                                  /* the side-menu overlay's PNGs */

#include <unistd.h>
#include "libretro.h"

/* the launcher's 5x9 pixel font (from GallaOS xenon-ui), embedded so Gallium stays one C file; ASCII 32..126 only */
#define PXF_W 5
#define PXF_H 9
#define PXF_ADV 6
#define PXF_NGLYPH 101
/* glyphs with 1px gaps between stems: bold smear would fill them in */
#define PXF_NOSMEAR(g) ((g) == 'm' - 32 || (g) == 'w' - 32)

/* 9 rows per glyph, bit 4 = leftmost pixel. Glyph 0 is ' ' (ASCII 32). */
static const unsigned char px_font[PXF_NGLYPH][PXF_H] = {
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /*   */
	{ 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04, 0x00, 0x00 }, /* ! */
	{ 0x0a, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* " */
	{ 0x0a, 0x1f, 0x0a, 0x0a, 0x0a, 0x1f, 0x0a, 0x00, 0x00 }, /* # */
	{ 0x04, 0x0f, 0x14, 0x0e, 0x05, 0x1e, 0x04, 0x00, 0x00 }, /* $ */
	{ 0x19, 0x19, 0x02, 0x04, 0x08, 0x13, 0x13, 0x00, 0x00 }, /* % */
	{ 0x0c, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0d, 0x00, 0x00 }, /* & */
	{ 0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ' */
	{ 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02, 0x00, 0x00 }, /* ( */
	{ 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08, 0x00, 0x00 }, /* ) */
	{ 0x00, 0x15, 0x0e, 0x1f, 0x0e, 0x15, 0x00, 0x00, 0x00 }, /* * */
	{ 0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00, 0x00, 0x00 }, /* + */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06, 0x04, 0x08 }, /* , */
	{ 0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* - */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06, 0x00, 0x00 }, /* . */
	{ 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10, 0x00, 0x00 }, /* / */
	{ 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e, 0x00, 0x00 }, /* 0 */
	{ 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00, 0x00 }, /* 1 */
	{ 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f, 0x00, 0x00 }, /* 2 */
	{ 0x0e, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0e, 0x00, 0x00 }, /* 3 */
	{ 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02, 0x00, 0x00 }, /* 4 */
	{ 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e, 0x00, 0x00 }, /* 5 */
	{ 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e, 0x00, 0x00 }, /* 6 */
	{ 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08, 0x00, 0x00 }, /* 7 */
	{ 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e, 0x00, 0x00 }, /* 8 */
	{ 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c, 0x00, 0x00 }, /* 9 */
	{ 0x00, 0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00, 0x00 }, /* : */
	{ 0x00, 0x00, 0x06, 0x06, 0x00, 0x06, 0x04, 0x08, 0x00 }, /* ; */
	{ 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02, 0x00, 0x00 }, /* < */
	{ 0x00, 0x00, 0x1f, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x00 }, /* = */
	{ 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08, 0x00, 0x00 }, /* > */
	{ 0x0e, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04, 0x00, 0x00 }, /* ? */
	{ 0x0e, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0e, 0x00, 0x00 }, /* @ */
	{ 0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* A */
	{ 0x1e, 0x11, 0x11, 0x1e, 0x11, 0x11, 0x1e, 0x00, 0x00 }, /* B */
	{ 0x0e, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0e, 0x00, 0x00 }, /* C */
	{ 0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e, 0x00, 0x00 }, /* D */
	{ 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f, 0x00, 0x00 }, /* E */
	{ 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10, 0x00, 0x00 }, /* F */
	{ 0x0e, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0f, 0x00, 0x00 }, /* G */
	{ 0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* H */
	{ 0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00, 0x00 }, /* I */
	{ 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c, 0x00, 0x00 }, /* J */
	{ 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11, 0x00, 0x00 }, /* K */
	{ 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f, 0x00, 0x00 }, /* L */
	{ 0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* M */
	{ 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* N */
	{ 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e, 0x00, 0x00 }, /* O */
	{ 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10, 0x00, 0x00 }, /* P */
	{ 0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d, 0x00, 0x00 }, /* Q */
	{ 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11, 0x00, 0x00 }, /* R */
	{ 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e, 0x00, 0x00 }, /* S */
	{ 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x00 }, /* T */
	{ 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e, 0x00, 0x00 }, /* U */
	{ 0x11, 0x11, 0x11, 0x11, 0x11, 0x0a, 0x04, 0x00, 0x00 }, /* V */
	{ 0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11, 0x00, 0x00 }, /* W */
	{ 0x11, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x11, 0x00, 0x00 }, /* X */
	{ 0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04, 0x00, 0x00 }, /* Y */
	{ 0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f, 0x00, 0x00 }, /* Z */
	{ 0x0e, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0e, 0x00, 0x00 }, /* [ */
	{ 0x10, 0x08, 0x08, 0x04, 0x02, 0x02, 0x01, 0x00, 0x00 }, /* backslash */
	{ 0x0e, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0e, 0x00, 0x00 }, /* ] */
	{ 0x04, 0x0a, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ^ */
	{ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x00 }, /* _ */
	{ 0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ` */
	{ 0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f, 0x00, 0x00 }, /* a */
	{ 0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x1e, 0x00, 0x00 }, /* b */
	{ 0x00, 0x00, 0x0e, 0x11, 0x10, 0x11, 0x0e, 0x00, 0x00 }, /* c */
	{ 0x01, 0x01, 0x0f, 0x11, 0x11, 0x11, 0x0f, 0x00, 0x00 }, /* d */
	{ 0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0e, 0x00, 0x00 }, /* e */
	{ 0x06, 0x08, 0x1e, 0x08, 0x08, 0x08, 0x08, 0x00, 0x00 }, /* f */
	{ 0x00, 0x00, 0x0f, 0x11, 0x11, 0x11, 0x0f, 0x01, 0x0e }, /* g */
	{ 0x10, 0x10, 0x1e, 0x11, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* h */
	{ 0x04, 0x00, 0x0c, 0x04, 0x04, 0x04, 0x0e, 0x00, 0x00 }, /* i */
	{ 0x02, 0x00, 0x06, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0c }, /* j */
	{ 0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12, 0x00, 0x00 }, /* k */
	{ 0x0c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00, 0x00 }, /* l */
	{ 0x00, 0x00, 0x1a, 0x15, 0x15, 0x11, 0x11, 0x00, 0x00 }, /* m */
	{ 0x00, 0x00, 0x1e, 0x11, 0x11, 0x11, 0x11, 0x00, 0x00 }, /* n */
	{ 0x00, 0x00, 0x0e, 0x11, 0x11, 0x11, 0x0e, 0x00, 0x00 }, /* o */
	{ 0x00, 0x00, 0x1e, 0x11, 0x11, 0x11, 0x1e, 0x10, 0x10 }, /* p */
	{ 0x00, 0x00, 0x0f, 0x11, 0x11, 0x11, 0x0f, 0x01, 0x01 }, /* q */
	{ 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10, 0x00, 0x00 }, /* r */
	{ 0x00, 0x00, 0x0f, 0x10, 0x0e, 0x01, 0x1e, 0x00, 0x00 }, /* s */
	{ 0x00, 0x08, 0x1e, 0x08, 0x08, 0x08, 0x06, 0x00, 0x00 }, /* t */
	{ 0x00, 0x00, 0x11, 0x11, 0x11, 0x11, 0x0f, 0x00, 0x00 }, /* u */
	{ 0x00, 0x00, 0x11, 0x11, 0x11, 0x0a, 0x04, 0x00, 0x00 }, /* v */
	{ 0x00, 0x00, 0x11, 0x11, 0x11, 0x15, 0x0a, 0x00, 0x00 }, /* w */
	{ 0x00, 0x00, 0x11, 0x0a, 0x04, 0x0a, 0x11, 0x00, 0x00 }, /* x */
	{ 0x00, 0x00, 0x11, 0x11, 0x11, 0x0f, 0x01, 0x11, 0x0e }, /* y */
	{ 0x00, 0x00, 0x1f, 0x02, 0x04, 0x08, 0x1f, 0x00, 0x00 }, /* z */
	{ 0x06, 0x08, 0x08, 0x10, 0x08, 0x08, 0x06, 0x00, 0x00 }, /* { */
	{ 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* | */
	{ 0x0c, 0x02, 0x02, 0x01, 0x02, 0x02, 0x0c, 0x00, 0x00 }, /* } */
	{ 0x00, 0x00, 0x0d, 0x16, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ~ */
	{ 0x04, 0x04, 0x1f, 0x0e, 0x0e, 0x1b, 0x11, 0x00, 0x00 }, /* star */
	{ 0x00, 0x00, 0x04, 0x0e, 0x1f, 0x00, 0x00, 0x00, 0x00 }, /* up */
	{ 0x00, 0x00, 0x1f, 0x0e, 0x04, 0x00, 0x00, 0x00, 0x00 }, /* down */
	{ 0x02, 0x06, 0x0e, 0x1e, 0x0e, 0x06, 0x02, 0x00, 0x00 }, /* left */
	{ 0x08, 0x0c, 0x0e, 0x0f, 0x0e, 0x0c, 0x08, 0x00, 0x00 }, /* right */
	{ 0x00, 0x00, 0x0e, 0x0e, 0x0e, 0x00, 0x00, 0x00, 0x00 }, /* dot */
};

#define RC_FAIL 1
#define RC_CANT 3

static const char *sysdir = "/mnt/ROMS/bios", *savedir = "/mnt/ROMS/galla/saves", *optdir = "/mnt/ROMS/galla/core-options";
static const char *volfile = "/mnt/ROMS/galla/volume", *mapfile = "/mnt/ROMS/galla/inputmap", *themefile = "/mnt/ROMS/galla/colorscheme";
static const char *shaderfile = "/mnt/ROMS/galla/shader", *shaderdirs = "/usr/share/galla/shaders:/mnt/ROMS/galla/shaders";
static char coreid[96], rombase[256], srampath[512];
static volatile sig_atomic_t quit;
static int hw_requested;                          /* core asked for a GL context we cannot give (desktop GL, GLES > 3.1): RetroArch's job */
static struct retro_hw_render_callback hw;        /* a GL ES 2/3 context request we accepted */
static int hw_ok, hw_live, hw_flip;               /* accepted / context_reset called / FBO is bottom-left origin */
static unsigned hw_major = 2, hw_minor;
static GLuint hw_fbo, hw_rb;
static int paused, redraw, resumed, grace;         /* paused by the side menu (PAUSE_TOGGLE); redraw: frames still to show while paused */
static int verbose, avenable = 3;                    /* avenable: bit0 video, bit1 audio (cleared video bit = frameskip) */

/* ------------------------------------------------------------------ the core */
static void *core;
#define FN(n) static __typeof__(retro_##n) *c_##n
FN(init); FN(deinit); FN(run); FN(api_version); FN(get_system_info); FN(get_system_av_info); FN(set_environment);
FN(set_video_refresh); FN(set_audio_sample); FN(set_audio_sample_batch); FN(set_input_poll); FN(set_input_state);
FN(load_game); FN(unload_game); FN(reset); FN(get_memory_data); FN(get_memory_size);

static int load_core(const char *path)
{
	if (!(core = dlopen(path, RTLD_NOW | RTLD_LOCAL))) { fprintf(stderr, "gallium: %s\n", dlerror()); return 0; }
#define L(n) if (!(c_##n = dlsym(core, "retro_" #n))) { fprintf(stderr, "gallium: core has no retro_" #n "\n"); return 0; }
	L(init) L(deinit) L(run) L(api_version) L(get_system_info) L(get_system_av_info) L(set_environment)
	L(set_video_refresh) L(set_audio_sample) L(set_audio_sample_batch) L(set_input_poll) L(set_input_state)
	L(load_game) L(unload_game) L(reset) L(get_memory_data) L(get_memory_size)
	return 1;
}

/* ------------------------------------------------------------------ core options */
typedef struct { char key[96], val[96]; } KV;
typedef struct { KV e[512]; short head[1024], next[512]; int n; } KVT;      /* head/next hold index+1, 0 = none */
static KVT defs, user;

static unsigned kv_hash(const char *s)
{
	unsigned h = 2166136261u;
	while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
	return (h ^ (h >> 15)) & 1023;
}

static KV *kv_find(KVT *t, const char *k)
{
	for (int i = t->head[kv_hash(k)]; i; i = t->next[i - 1]) if (!strcmp(t->e[i - 1].key, k)) return &t->e[i - 1];
	return NULL;
}

static void kv_set(KVT *t, const char *k, const char *v)
{
	KV *e = kv_find(t, k);
	if (!e) {
		unsigned h = kv_hash(k);
		int i;
		if (t->n >= 512) return;
		i = t->n++; e = &t->e[i];
		snprintf(e->key, sizeof(e->key), "%s", k);
		t->next[i] = t->head[h]; t->head[h] = (short)(i + 1);
	}
	snprintf(e->val, sizeof(e->val), "%s", v);
}

static const char *kv_get(KVT *t, const char *k) { KV *e = kv_find(t, k); return e ? e->val : NULL; }

static void load_user_options(void)     /* key = "value" lines, as galla-ui's core settings write them */
{
	char path[512], line[256];
	FILE *f;
	snprintf(path, sizeof(path), "%s/%s.cfg", optdir, coreid);
	if (!(f = fopen(path, "r"))) return;
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '='), *k = line, *v, *e;
		if (!eq || line[0] == '#') continue;
		*eq = 0; v = eq + 1;
		while (*k == ' ' || *k == '\t') k++;
		for (e = eq; e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
		while (*v == ' ' || *v == '\t' || *v == '"') v++;
		v[strcspn(v, "\r\n")] = 0;
		for (e = v + strlen(v); e > v && (e[-1] == '"' || e[-1] == ' '); ) *--e = 0;
		if (*k) kv_set(&user, k, v);
	}
	fclose(f);
}

/* ------------------------------------------------------------------ video */
/* Two paths. With shader files available and a GL ES 2 context the frame is drawn by our own GL code (use_gl): the game
 * texture goes through the chosen shader, and the HUD's rectangles are drawn by a flat-colour program. Otherwise
 * (no shader files, no GL: software or dummy video) it is the SDL renderer, nearest-neighbour or smooth or scanlines. */
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static int tex_w, tex_h;
static Uint32 tex_fmt;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static struct retro_game_geometry geom;
static unsigned fw, fh;
static int use_gl;

static Uint32 sdl_fmt(void)
{
	return pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? SDL_PIXELFORMAT_RGB888 :
	       pixfmt == RETRO_PIXEL_FORMAT_RGB565 ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_RGB555;
}

/* ---- the shader list: entry 0 None, 1 Smooth, 2 Scanlines (built in), then one entry per .glsl file found */
#define SH_BUILTIN 3
#define MAXSH 64
typedef struct {
	GLuint prog;
	GLint u_mvp, u_tex, u_texsize, u_insize, u_outsize, u_frame, u_dir;
	int frame_int, dir_int;                           /* FrameCount / FrameDirection declared as int (else float) */
} GLProg;
typedef struct { char name[64], disp[48], path[512]; int state; GLProg gp; } Shader;   /* state: 0 not built yet, 1 built, -1 failed */
static Shader sh[MAXSH] = { { "none", "None", "", 0, {0} }, { "smooth", "Smooth", "", 0, {0} }, { "scanlines", "Scanlines", "", 0, {0} } };
static int nsh = SH_BUILTIN;
static int shader;                                    /* in-game menu "Shader": index into sh[] */

static int sh_goodname(const char *n)                 /* the same rule galla-session applies to ROMS:/galla/shader */
{
	if (!*n || *n == '.') return 0;
	for (; *n; n++) if (!isalnum((unsigned char)*n) && *n != '.' && *n != '_' && *n != '-') return 0;
	return 1;
}

static void sh_title(Shader *s)                       /* "// galla-name: X" in the first lines, else the file name made readable */
{
	char line[160], nm[sizeof(s->name)];
	FILE *f;
	memcpy(nm, s->name, sizeof(nm));
	snprintf(s->disp, sizeof(s->disp), "%.47s", nm);
	for (char *p = s->disp; *p; p++) if (*p == '-' || *p == '_') *p = ' ';
	s->disp[0] = (char)toupper((unsigned char)s->disp[0]);
	if (!(f = fopen(s->path, "r"))) return;
	for (int i = 0; i < 10 && fgets(line, sizeof(line), f); i++) {
		char *k = strstr(line, "galla-name:"), *e;
		if (line[0] != '/' || line[1] != '/' || !k) continue;
		for (k += 11; *k == ' ' || *k == '\t'; ) k++;
		k[strcspn(k, "\r\n")] = 0;
		for (e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
		if (*k) snprintf(s->disp, sizeof(s->disp), "%.47s", k);
		break;
	}
	fclose(f);
}

static int sh_add(const char *name, const char *path)  /* a later folder wins a name clash; returns the entry index or 0 */
{
	int i;
	for (i = SH_BUILTIN; i < nsh; i++) if (!strcmp(sh[i].name, name)) break;
	if (i == nsh) { if (nsh >= MAXSH) return 0; nsh++; }
	memset(&sh[i], 0, sizeof(sh[i]));
	snprintf(sh[i].name, sizeof(sh[i].name), "%s", name);
	snprintf(sh[i].path, sizeof(sh[i].path), "%s", path);
	sh_title(&sh[i]);
	return i;
}

static int sh_cmp(const void *a, const void *b) { return strcasecmp(((const Shader *)a)->disp, ((const Shader *)b)->disp); }

static void sh_scan(void)                             /* every <name>.glsl in the shader folders, sorted by menu name */
{
	char dirs[1024], *save = NULL, *d;
	snprintf(dirs, sizeof(dirs), "%s", shaderdirs);
	for (d = strtok_r(dirs, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
		DIR *dir = opendir(d);
		struct dirent *e;
		if (!dir) continue;
		while ((e = readdir(dir))) {
			char name[64], path[512];
			size_t n = strlen(e->d_name);
			if (n < 6 || n - 5 >= sizeof(name) || strcmp(e->d_name + n - 5, ".glsl")) continue;
			memcpy(name, e->d_name, n - 5); name[n - 5] = 0;
			if (!sh_goodname(name) || !strcmp(name, "none")) continue;   /* none.glsl is the pass-through "Off" entry: built in already */
			snprintf(path, sizeof(path), "%s/%s", d, e->d_name);
			sh_add(name, path);
		}
		closedir(dir);
	}
	qsort(sh + SH_BUILTIN, nsh - SH_BUILTIN, sizeof(Shader), sh_cmp);
}

static int sh_find(const char *name) { for (int i = SH_BUILTIN; i < nsh; i++) if (!strcmp(sh[i].name, name)) return i; return 0; }

static void sh_init(void)                             /* scan, then pick the shader named in ROMS:/galla/shader (or GALLIUM_SHADER) */
{
	char want[512] = "";
	const char *e = getenv("GALLIUM_SHADER");
	sh_scan();
	if (e && *e) snprintf(want, sizeof(want), "%s", e);
	else {
		FILE *f = fopen(shaderfile, "r");
		if (f) { if (fgets(want, sizeof(want), f)) want[strcspn(want, "\r\n")] = 0; fclose(f); }
	}
	if (strchr(want, '/')) {                          /* a path: use that very file */
		const char *b = strrchr(want, '/') + 1;
		char name[64];
		size_t n = strlen(b);
		if (n > 5 && n - 5 < sizeof(name) && !strcmp(b + n - 5, ".glsl")) {
			memcpy(name, b, n - 5); name[n - 5] = 0;
			shader = sh_goodname(name) ? sh_add(name, want) : 0;
		}
	} else if (sh_goodname(want)) shader = sh_find(want);
	if (!shader && *want && strcmp(want, "none")) fprintf(stderr, "gallium: shader '%s' not found\n", want);
}

/* ---- GL ES 2 entry points, looked up through SDL so nothing extra is linked */
#define GLFN(n) static __typeof__(gl##n) *g##n
GLFN(CreateShader); GLFN(ShaderSource); GLFN(CompileShader); GLFN(GetShaderiv); GLFN(GetShaderInfoLog); GLFN(DeleteShader);
GLFN(CreateProgram); GLFN(AttachShader); GLFN(BindAttribLocation); GLFN(LinkProgram); GLFN(GetProgramiv);
GLFN(GetProgramInfoLog); GLFN(DeleteProgram); GLFN(UseProgram); GLFN(GetUniformLocation); GLFN(GetActiveUniform);
GLFN(Uniform1i); GLFN(Uniform1f); GLFN(Uniform2f); GLFN(Uniform4f); GLFN(UniformMatrix4fv);
GLFN(GenTextures); GLFN(DeleteTextures); GLFN(BindTexture); GLFN(TexImage2D); GLFN(TexSubImage2D); GLFN(TexParameteri);
GLFN(ActiveTexture); GLFN(PixelStorei); GLFN(Viewport); GLFN(Clear); GLFN(ClearColor); GLFN(Enable); GLFN(Disable);
GLFN(BlendFunc); GLFN(EnableVertexAttribArray); GLFN(DisableVertexAttribArray); GLFN(VertexAttribPointer);
GLFN(VertexAttrib4f); GLFN(DrawArrays); GLFN(GetString); GLFN(ReadPixels);
GLFN(GenFramebuffers); GLFN(BindFramebuffer); GLFN(FramebufferTexture2D); GLFN(CheckFramebufferStatus); GLFN(DeleteFramebuffers);
GLFN(GenRenderbuffers); GLFN(BindRenderbuffer); GLFN(RenderbufferStorage); GLFN(FramebufferRenderbuffer); GLFN(DeleteRenderbuffers);
GLFN(BindBuffer); GLFN(ColorMask);
static void (*gBindVertexArray)(GLuint);              /* ES 3.0+ only: optional */

static int gl_load(void)
{
#define GLL(n) if (!(g##n = (__typeof__(g##n))SDL_GL_GetProcAddress("gl" #n))) { fprintf(stderr, "gallium: no gl" #n "\n"); return 0; }
	GLL(CreateShader) GLL(ShaderSource) GLL(CompileShader) GLL(GetShaderiv) GLL(GetShaderInfoLog) GLL(DeleteShader)
	GLL(CreateProgram) GLL(AttachShader) GLL(BindAttribLocation) GLL(LinkProgram) GLL(GetProgramiv) GLL(GetProgramInfoLog)
	GLL(DeleteProgram) GLL(UseProgram) GLL(GetUniformLocation) GLL(GetActiveUniform) GLL(Uniform1i) GLL(Uniform1f)
	GLL(Uniform2f) GLL(Uniform4f) GLL(UniformMatrix4fv) GLL(GenTextures) GLL(DeleteTextures) GLL(BindTexture) GLL(TexImage2D)
	GLL(TexSubImage2D) GLL(TexParameteri) GLL(ActiveTexture) GLL(PixelStorei) GLL(Viewport) GLL(Clear) GLL(ClearColor)
	GLL(Enable) GLL(Disable) GLL(BlendFunc) GLL(EnableVertexAttribArray) GLL(DisableVertexAttribArray)
	GLL(VertexAttribPointer) GLL(VertexAttrib4f) GLL(DrawArrays) GLL(GetString) GLL(ReadPixels)
	GLL(GenFramebuffers) GLL(BindFramebuffer) GLL(FramebufferTexture2D) GLL(CheckFramebufferStatus) GLL(DeleteFramebuffers)
	GLL(GenRenderbuffers) GLL(BindRenderbuffer) GLL(RenderbufferStorage) GLL(FramebufferRenderbuffer) GLL(DeleteRenderbuffers)
	GLL(BindBuffer) GLL(ColorMask)
	gBindVertexArray = hw_major >= 3 ? (void (*)(GLuint))SDL_GL_GetProcAddress("glBindVertexArray") : NULL;
	return 1;
}

/* Built-in shaders, in the same one-file form as the .glsl files: VERTEX and FRAGMENT stages picked by a #define. */
#define SH_VERT "attribute vec4 VertexCoord;\nattribute vec4 TexCoord;\nvarying vec2 vTex;\nuniform mat4 MVPMatrix;\n" \
	"void main() { gl_Position = MVPMatrix * VertexCoord; vTex = TexCoord.xy; }\n"
static const char SRC_PASS[] = "#if defined(VERTEX)\n" SH_VERT "#elif defined(FRAGMENT)\n"
	"varying vec2 vTex;\nuniform sampler2D Texture;\n"
	"void main() { gl_FragColor = vec4(texture2D(Texture, vTex).rgb, 1.0); }\n#endif\n";
static const char SRC_SCAN[] = "#if defined(VERTEX)\n" SH_VERT "#elif defined(FRAGMENT)\n"   /* dark band on the lower third of each source row */
	"varying vec2 vTex;\nuniform sampler2D Texture;\nuniform vec2 TextureSize;\nuniform vec2 InputSize;\nuniform vec2 OutputSize;\n"
	"void main() {\n\tvec3 c = texture2D(Texture, vTex).rgb;\n"
	"\tif (OutputSize.y >= InputSize.y * 2.0 && fract(vTex.y * TextureSize.y) > 0.6667) c *= 0.57;\n"
	"\tgl_FragColor = vec4(c, 1.0);\n}\n#endif\n";
static const char SRC_FLAT_V[] = "attribute vec2 P;\nattribute vec4 C;\nuniform vec2 Win;\nvarying vec4 vC;\n"   /* menu rectangles */
	"void main() { gl_Position = vec4(P.x / Win.x * 2.0 - 1.0, 1.0 - P.y / Win.y * 2.0, 0.0, 1.0); vC = C; }\n";
static const char SRC_FLAT_F[] = "precision mediump float;\nvarying vec4 vC;\nvoid main() { gl_FragColor = vC; }\n";

static const char SRC_OV_V[] = "attribute vec2 P;\nattribute vec2 T;\nvarying vec2 vT;\nvoid main() { gl_Position = vec4(P, 0.0, 1.0); vT = T; }\n";
static const char SRC_OV_F[] = "precision mediump float;\nvarying vec2 vT;\nuniform sampler2D Tex;\nvoid main() { gl_FragColor = texture2D(Tex, vT); }\n";
static SDL_GLContext glctx;
static GLuint gltex, flat_prog, tex_prog, ov_gltex;   /* tex_prog / ov_gltex: the side-menu overlay's textured quad */
static GLuint gltex2[2];                              /* soft-core frames alternate between two textures: no stall on a texture the GPU is still reading */
static int texi, unpack_rl;                           /* texi: which of gltex2 is live; unpack_rl: GL_EXT_unpack_subimage (upload padded rows without a CPU copy) */
#define GL_UNPACK_ROW_LENGTH_X 0x0CF2
static GLint flat_win;
static int bgra_ext, gl_ow, gl_oh;
static unsigned char *stage;
static size_t stage_n;
static unsigned gl_frames;

static int sets_precision(const char *t)              /* does the shader declare "precision <lowp|mediump|highp> ..." itself (comments do not count)? */
{
	while (*t) {
		size_t n = strcspn(t, "\n"), c = 0;
		const char *p;
		while (c + 1 < n && !(t[c] == '/' && t[c + 1] == '/')) c++;      /* the part of the line before any // comment */
		if (c + 1 >= n) c = n;
		for (p = t; p + 9 <= t + c; p++) {
			if (strncmp(p, "precision", 9) || (p > t && (isalnum((unsigned char)p[-1]) || p[-1] == '_'))) continue;
			for (p += 9; p < t + c && (*p == ' ' || *p == '\t'); ) p++;
			if (!strncmp(p, "lowp", 4) || !strncmp(p, "mediump", 7) || !strncmp(p, "highp", 5)) return 1;
			break;
		}
		t += n + (t[n] == '\n');
	}
	return 0;
}

static GLuint gl_stage(GLenum type, const char *text, const char *name)
{
	static const char fprec[] = "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n";
	const char *def = type == GL_VERTEX_SHADER ? "#define VERTEX 1\n" : "#define FRAGMENT 1\n", *src[5];
	char *body = strdup(text), ver[72] = "";
	GLuint s;
	GLint ok = 0;
	if (!body) return 0;
	for (char *p = body; p; p = (p = strchr(p, '\n')) ? p + 1 : NULL) {       /* "#version" has to come first: lift it out of the file */
		char *q = p;
		while (*q == ' ' || *q == '\t') q++;
		if (!strncmp(q, "#version", 8)) {
			size_t n = strcspn(q, "\r\n");
			if (n > 64) n = 64;
			memcpy(ver, q, n); ver[n] = '\n'; ver[n + 1] = 0;
			q[0] = q[1] = '/';                    /* the rest of that line becomes a comment */
			break;
		}
	}
	src[0] = ver; src[1] = def;
	src[2] = type == GL_FRAGMENT_SHADER && !sets_precision(body) ? fprec : "";   /* GLES fragment shaders have no default float precision */
	src[3] = "#line 1\n"; src[4] = body;
	s = gCreateShader(type);
	gShaderSource(s, 5, src, NULL);
	gCompileShader(s);
	gGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	free(body);
	if (!ok) {
		char log[512] = "";
		gGetShaderInfoLog(s, sizeof(log) - 1, NULL, log);
		fprintf(stderr, "gallium: shader %s (%s): %s", name, type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		if (!*log || log[strlen(log) - 1] != '\n') fputc('\n', stderr);
		gDeleteShader(s);
		return 0;
	}
	return s;
}

static GLuint gl_link(GLuint vs, GLuint fs, const char *const *attr, const char *name)
{
	GLuint p = gCreateProgram();
	GLint ok = 0;
	gAttachShader(p, vs); gAttachShader(p, fs);
	for (int i = 0; attr[i]; i++) gBindAttribLocation(p, (GLuint)(attr[i][0] == '*' ? 2 : i), attr[i] + (attr[i][0] == '*'));
	gLinkProgram(p);
	gDeleteShader(vs); gDeleteShader(fs);
	gGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[512] = "";
		gGetProgramInfoLog(p, sizeof(log) - 1, NULL, log);
		fprintf(stderr, "gallium: shader %s (link): %s", name, log);
		if (!*log || log[strlen(log) - 1] != '\n') fputc('\n', stderr);
		gDeleteProgram(p);
		return 0;
	}
	return p;
}

static char *slurp(const char *path)
{
	FILE *f = fopen(path, "rb");
	char *b = NULL;
	long n;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
	if (n > 0 && n <= 262144 && (b = malloc(n + 1)) && fread(b, 1, n, f) == (size_t)n) b[n] = 0;
	else { free(b); b = NULL; }
	fclose(f);
	return b;
}

static int gl_build(int i)                            /* compile and link entry i once; 0 when it cannot be used */
{
	static const char *const attrs[] = { "VertexCoord", "TexCoord", "*COLOR", "*Color", NULL };   /* locations 0, 1, 2, 2 */
	Shader *s = &sh[i];
	GLProg *g = &s->gp;
	char *file = NULL;
	const char *text;
	GLuint vs, fs;
	GLint nu;
	if (s->state) return s->state > 0;
	if (i == 1) {                                     /* Smooth is the pass-through program with linear filtering */
		if (!gl_build(0)) { s->state = -1; return 0; }
		*g = sh[0].gp; s->state = 1; return 1;
	}
	text = i == 0 ? SRC_PASS : i == 2 ? SRC_SCAN : (file = slurp(s->path));
	s->state = -1;
	if (!text) { fprintf(stderr, "gallium: cannot read shader %s\n", s->path); return 0; }
	vs = gl_stage(GL_VERTEX_SHADER, text, s->name);
	fs = vs ? gl_stage(GL_FRAGMENT_SHADER, text, s->name) : 0;
	free(file);
	if (!vs || !fs) { if (vs) gDeleteShader(vs); return 0; }
	if (!(g->prog = gl_link(vs, fs, attrs, s->name))) return 0;
	g->u_mvp = gGetUniformLocation(g->prog, "MVPMatrix");       g->u_tex = gGetUniformLocation(g->prog, "Texture");
	g->u_texsize = gGetUniformLocation(g->prog, "TextureSize"); g->u_insize = gGetUniformLocation(g->prog, "InputSize");
	g->u_outsize = gGetUniformLocation(g->prog, "OutputSize");  g->u_frame = gGetUniformLocation(g->prog, "FrameCount");
	g->u_dir = gGetUniformLocation(g->prog, "FrameDirection");
	gGetProgramiv(g->prog, GL_ACTIVE_UNIFORMS, &nu);
	for (GLint k = 0; k < nu; k++) {                  /* RetroArch declares these as int; accept float too */
		char nm[64];
		GLint sz;
		GLenum ty;
		gGetActiveUniform(g->prog, (GLuint)k, sizeof(nm), NULL, &sz, &ty, nm);
		if (!strcmp(nm, "FrameCount")) g->frame_int = ty == GL_INT;
		if (!strcmp(nm, "FrameDirection")) g->dir_int = ty == GL_INT;
	}
	s->state = 1;
	return 1;
}

static void gl_filter_one(GLuint t, GLint f)
{
	if (!t) return;
	gBindTexture(GL_TEXTURE_2D, t);
	gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
	gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
}

static void gl_filter(void)                           /* "Smooth" = linear sampling of the same texture, every shader file gets nearest */
{
	GLint f = shader == 1 ? GL_LINEAR : GL_NEAREST;
	if (!gltex) return;
	gl_filter_one(gltex, f);
	for (int i = 0; i < 2; i++) if (gltex2[i] != gltex) gl_filter_one(gltex2[i], f);
}

static int gl_open(int windowed)                      /* a window with a GL ES 2 context and the built-in programs; 0 = use SDL's renderer */
{
	static const char *const fa[] = { "P", "C", NULL };
	GLuint vs, fs;
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, (int)hw_major);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, (int)hw_minor);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
	win = windowed ? SDL_CreateWindow("Gallium", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 480, SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL)
	               : SDL_CreateWindow("Gallium", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_OPENGL);
	if (!win) goto fail;
	if (!(glctx = SDL_GL_CreateContext(win))) goto fail;
	SDL_GL_SetSwapInterval(0);                        /* paced by the sound card, as on the SDL path */
	if (!gl_load()) goto fail;
	if (!gl_build(0)) goto fail;
	vs = gl_stage(GL_VERTEX_SHADER, SRC_FLAT_V, "menu");
	fs = vs ? gl_stage(GL_FRAGMENT_SHADER, SRC_FLAT_F, "menu") : 0;
	if (!vs || !fs) { if (vs) gDeleteShader(vs); goto fail; }
	if (!(flat_prog = gl_link(vs, fs, fa, "menu"))) goto fail;
	flat_win = gGetUniformLocation(flat_prog, "Win");
	{
		static const char *const oa[] = { "P", "T", NULL };
		GLuint ov = gl_stage(GL_VERTEX_SHADER, SRC_OV_V, "overlay"), of = ov ? gl_stage(GL_FRAGMENT_SHADER, SRC_OV_F, "overlay") : 0;
		if (!ov || !of) { if (ov) gDeleteShader(ov); goto fail; }
		if (!(tex_prog = gl_link(ov, of, oa, "overlay"))) goto fail;
	}
	{
		const char *ext = (const char *)gGetString(GL_EXTENSIONS);
		bgra_ext = ext && strstr(ext, "GL_EXT_texture_format_BGRA8888") && !getenv("GALLIUM_GL_NOBGRA");
		unpack_rl = ext && strstr(ext, "GL_EXT_unpack_subimage") != NULL;
	}
	gPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	return 1;
fail:
	fprintf(stderr, "gallium: no GL ES 2 here (%s), using the plain SDL renderer\n", SDL_GetError());
	if (glctx) { SDL_GL_DeleteContext(glctx); glctx = NULL; }
	if (win) { SDL_DestroyWindow(win); win = NULL; }
	SDL_GL_ResetAttributes();
	return 0;
}

static void gl_close(void)
{
	if (!glctx) return;
	for (int i = 0; i < nsh; i++) if (i != 1 && sh[i].state > 0) gDeleteProgram(sh[i].gp.prog);
	if (flat_prog) gDeleteProgram(flat_prog);
	if (tex_prog) gDeleteProgram(tex_prog);
	if (ov_gltex) gDeleteTextures(1, &ov_gltex);
	if (gltex2[0]) gDeleteTextures(2, gltex2); else if (gltex) gDeleteTextures(1, &gltex);
	gltex = 0; gltex2[0] = gltex2[1] = 0;
	SDL_GL_DeleteContext(glctx); glctx = NULL;
}

#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8 0x88F0
#endif
static uintptr_t hw_get_fb(void) { return hw_fbo; }
static retro_proc_address_t hw_get_proc(const char *sym) { return (retro_proc_address_t)SDL_GL_GetProcAddress(sym); }

/* The core renders into an FBO whose colour texture is gltex, so the normal draw path (shaders, menu, HUD) shows it. */
static int hw_setup(const struct retro_game_geometry *g)
{
	GLenum st;
	tex_w = (int)(g->max_width ? g->max_width : g->base_width); tex_h = (int)(g->max_height ? g->max_height : g->base_height);
	if (tex_w < 16 || tex_h < 16 || tex_w > 8192 || tex_h > 8192) return 0;
	gGenTextures(1, &gltex); gBindTexture(GL_TEXTURE_2D, gltex);
	gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	gTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tex_w, tex_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	gl_filter();
	gGenFramebuffers(1, &hw_fbo); gBindFramebuffer(GL_FRAMEBUFFER, hw_fbo);
	gFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gltex, 0);
	if (hw.depth || hw.stencil) {
		gGenRenderbuffers(1, &hw_rb); gBindRenderbuffer(GL_RENDERBUFFER, hw_rb);
		gRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, tex_w, tex_h);
		gFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, hw_rb);
		gFramebufferRenderbuffer(GL_FRAMEBUFFER, 0x8D20 /* GL_STENCIL_ATTACHMENT */, GL_RENDERBUFFER, hw_rb);
	}
	st = gCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (st != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "gallium: hardware FBO incomplete (0x%x)\n", st); return 0; }
	gClearColor(0.f, 0.f, 0.f, 1.f); gClear(GL_COLOR_BUFFER_BIT);
	hw_flip = hw.bottom_left_origin;
	if (hw.context_reset) hw.context_reset();
	hw_live = 1;
	return 1;
}

static void hw_sanitize(void)                         /* the core left its own GL state behind: put back what our draw needs */
{
	gBindFramebuffer(GL_FRAMEBUFFER, 0);
	gBindBuffer(GL_ARRAY_BUFFER, 0); gBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	if (gBindVertexArray) gBindVertexArray(0);
	for (GLuint i = 0; i < 16; i++) gDisableVertexAttribArray(i);
	gDisable(GL_SCISSOR_TEST); gDisable(GL_DEPTH_TEST); gDisable(GL_STENCIL_TEST); gDisable(GL_CULL_FACE);
	gColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	gPixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

static void out_size(int *w, int *h) { if (use_gl) SDL_GL_GetDrawableSize(win, w, h); else SDL_GetRendererOutputSize(ren, w, h); }

static SDL_Rect dst;                                  /* cached letterbox; recomputed only when something changed */
static int layout_dirty = 1, clears;
static unsigned lay_w, lay_h;
static float lay_a;

static void layout(void)
{
	if (layout_dirty || lay_w != fw || lay_h != fh || lay_a != geom.aspect_ratio) {
		int ow, oh, dw, dh;
		float a = geom.aspect_ratio > 0 ? geom.aspect_ratio : (float)fw / fh;
		out_size(&ow, &oh);
		dh = oh; dw = (int)(dh * a + 0.5f);
		if (dw > ow) { dw = ow; dh = (int)(dw / a + 0.5f); }
		dst = (SDL_Rect){ (ow - dw) / 2, (oh - dh) / 2, dw, dh };
		lay_w = fw; lay_h = fh; lay_a = geom.aspect_ratio; layout_dirty = 0;
		clears = 4;                                   /* every swap-chain buffer needs the new black bars */
	}
}

/* ---- GL path */
static void gl_frame(const void *data, unsigned w, unsigned h, size_t pitch)   /* upload one core frame */
{
	const unsigned char *src = data;
	GLenum fmt, type, ifmt;
	int is8888 = pixfmt == RETRO_PIXEL_FORMAT_XRGB8888, is1555 = pixfmt == RETRO_PIXEL_FORMAT_0RGB1555;
	size_t bpp = is8888 ? 4 : 2, row = (size_t)w * bpp;
	const void *up = data;
	int swizzle = is8888 && !bgra_ext, convert = is1555 || swizzle;
	int use_rl = !convert && pitch != row && unpack_rl && pitch % bpp == 0;     /* let the GPU skip the row padding */
	if (is8888) { fmt = ifmt = bgra_ext ? GL_BGRA_EXT : GL_RGBA; type = GL_UNSIGNED_BYTE; }
	else if (is1555) { fmt = ifmt = GL_RGBA; type = GL_UNSIGNED_SHORT_5_5_5_1; }   /* 0RGB1555 is one shift and an alpha bit away from RGBA5551 */
	else { fmt = ifmt = GL_RGB; type = GL_UNSIGNED_SHORT_5_6_5; }
	if (!gltex2[0] || tex_w < (int)w || tex_h < (int)h) {
		for (int i = 0; i < 2; i++) if (gltex2[i]) gDeleteTextures(1, &gltex2[i]);
		if (gltex && !gltex2[0]) gDeleteTextures(1, &gltex);
		tex_w = (int)(w > geom.max_width ? w : geom.max_width);
		tex_h = (int)(h > geom.max_height ? h : geom.max_height);
		for (int i = 0; i < 2; i++) {
			gGenTextures(1, &gltex2[i]);
			gBindTexture(GL_TEXTURE_2D, gltex2[i]);
			gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			gTexImage2D(GL_TEXTURE_2D, 0, (GLint)ifmt, tex_w, tex_h, 0, fmt, type, NULL);
		}
		gltex = gltex2[0]; texi = 0;
		gl_filter(); layout_dirty = 1;
	}
	if (convert || (pitch != row && !use_rl)) {       /* a tightly packed copy */
		size_t need = row * h;
		if (stage_n < need) { unsigned char *nb = realloc(stage, need); if (!nb) return; stage = nb; stage_n = need; }
		for (unsigned y = 0; y < h; y++, src += pitch) {
			unsigned char *o = stage + y * row;
			if (is1555) {                             /* two pixels per 32-bit op */
				unsigned x = 0;
				for (; x + 2 <= w; x += 2) {
					uint32_t v; memcpy(&v, src + x * 2, 4);
					v = ((v & 0x7fff7fffu) << 1) | 0x00010001u; memcpy(o + x * 2, &v, 4);
				}
				if (x < w) { uint16_t v; memcpy(&v, src + x * 2, 2); v = (uint16_t)(((v & 0x7fffu) << 1) | 1u); memcpy(o + x * 2, &v, 2); }
			} else if (swizzle) {                     /* B G R X in memory -> R G B A, one 32-bit op per pixel (the compiler vectorizes it) */
				for (unsigned x = 0; x < w; x++) {
					uint32_t v; memcpy(&v, src + (size_t)x * 4, 4);
					v = 0xff000000u | ((v & 0xffu) << 16) | (v & 0xff00u) | ((v >> 16) & 0xffu);
					memcpy(o + (size_t)x * 4, &v, 4);
				}
			} else memcpy(o, src, row);
		}
		up = stage;
	}
	texi ^= 1; gltex = gltex2[texi];                  /* write to the texture the GPU is not reading */
	gBindTexture(GL_TEXTURE_2D, gltex);
	if (use_rl) gPixelStorei(GL_UNPACK_ROW_LENGTH_X, (GLint)(pitch / bpp));
	gTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h, fmt, type, up);
	if (use_rl) gPixelStorei(GL_UNPACK_ROW_LENGTH_X, 0);
}

typedef struct { float x, y; Uint8 r, g, b, a; } RV;  /* the menu's rectangles are batched: two triangles each */
#define MAXRECT 4096
static RV rv[MAXRECT * 6];
static int nrv;

static void gl_flush_rects(void)
{
	if (!nrv) return;
	gViewport(0, 0, gl_ow, gl_oh);
	gEnable(GL_BLEND); gBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	gUseProgram(flat_prog);
	gUniform2f(flat_win, (float)gl_ow, (float)gl_oh);
	gEnableVertexAttribArray(0); gEnableVertexAttribArray(1);
	gVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(RV), &rv[0].x);
	gVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(RV), &rv[0].r);
	gDrawArrays(GL_TRIANGLES, 0, nrv);
	gDisableVertexAttribArray(0); gDisableVertexAttribArray(1);
	gDisable(GL_BLEND);
	nrv = 0;
}

static void gl_rect(int x, int y, int w, int h, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
	float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
	RV *v;
	if (nrv + 6 > MAXRECT * 6) gl_flush_rects();
	v = &rv[nrv]; nrv += 6;
	v[0] = (RV){ x0, y0, r, g, b, a }; v[1] = (RV){ x1, y0, r, g, b, a }; v[2] = (RV){ x0, y1, r, g, b, a };
	v[3] = (RV){ x1, y0, r, g, b, a }; v[4] = (RV){ x1, y1, r, g, b, a }; v[5] = (RV){ x0, y1, r, g, b, a };
}

static int dump_now;                                  /* GALLIUM_DUMP: the frame being presented is the one to write out */
static const char *dumppath;

static void gl_dump(void)
{
	unsigned char *px = malloc((size_t)gl_ow * gl_oh * 4);
	FILE *f = px ? fopen(dumppath, "wb") : NULL;
	if (f) {
		gReadPixels(0, 0, gl_ow, gl_oh, GL_RGBA, GL_UNSIGNED_BYTE, px);
		fprintf(f, "P6\n%d %d\n255\n", gl_ow, gl_oh);
		for (int y = gl_oh - 1; y >= 0; y--)
			for (int x = 0; x < gl_ow; x++) fwrite(px + ((size_t)y * gl_ow + x) * 4, 1, 3, f);
	}
	if (f) fclose(f);
	free(px);
}

static void gl_draw_game(void)
{
	static const float mvp[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	const GLProg *g = &sh[shader].gp;
	float u1 = (float)fw / tex_w, v1 = (float)fh / tex_h;
	float vt = hw_flip ? v1 : 0.f, vb = hw_flip ? 0.f : v1;     /* a bottom-left-origin FBO holds the picture upside down for us */
	float va[16] = { -1, 1, 0, vt,   1, 1, u1, vt,   -1, -1, 0, vb,   1, -1, u1, vb };
	if (hw_ok) hw_sanitize();
	out_size(&gl_ow, &gl_oh);
	layout();
	gViewport(0, 0, gl_ow, gl_oh);
	gDisable(GL_BLEND);
	gClearColor(0.f, 0.f, 0.f, 1.f);
	gClear(GL_COLOR_BUFFER_BIT);                      /* the black bars, every frame: cheap, and no swap-chain bookkeeping */
	gViewport(dst.x, gl_oh - dst.y - dst.h, dst.w, dst.h);
	gUseProgram(g->prog);
	gActiveTexture(GL_TEXTURE0); gBindTexture(GL_TEXTURE_2D, gltex);
	gUniformMatrix4fv(g->u_mvp, 1, GL_FALSE, mvp);
	gUniform1i(g->u_tex, 0);
	gUniform2f(g->u_texsize, (float)tex_w, (float)tex_h);
	gUniform2f(g->u_insize, (float)fw, (float)fh);
	gUniform2f(g->u_outsize, (float)dst.w, (float)dst.h);
	if (g->frame_int) gUniform1i(g->u_frame, (GLint)gl_frames); else gUniform1f(g->u_frame, (float)gl_frames);
	if (g->dir_int) gUniform1i(g->u_dir, 1); else gUniform1f(g->u_dir, 1.f);
	gEnableVertexAttribArray(0); gEnableVertexAttribArray(1);
	gVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), va);
	gVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), va + 2);
	gVertexAttrib4f(2, 1.f, 1.f, 1.f, 1.f);           /* COLOR, for shaders that declare it */
	gDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	gDisableVertexAttribArray(0); gDisableVertexAttribArray(1);
}

/* ---- SDL renderer path */
static void draw_game(void)                            /* the game frame, without presenting (the menu draws over it) */
{
	SDL_Rect src = { 0, 0, (int)fw, (int)fh };
	if (!fw || !fh) return;
	if (use_gl) { if (gltex) gl_draw_game(); return; }
	if (!tex) return;
	layout();
	if (clears > 0) { SDL_RenderClear(ren); clears--; }
	SDL_RenderCopy(ren, tex, &src, &dst);
	if (shader == 2 && fh <= 1200 && dst.h >= (int)fh * 2) {      /* scanlines: a dark band on the lower part of each source row */
		static SDL_Rect sl[1200];
		for (unsigned y = 0; y < fh; y++) {
			int y0 = dst.y + (int)((long)y * dst.h / fh), y1 = dst.y + (int)((long)(y + 1) * dst.h / fh), th = (y1 - y0 + 1) / 3;
			sl[y] = (SDL_Rect){ dst.x, y1 - th, dst.w, th };
		}
		SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
		SDL_SetRenderDrawColor(ren, 0, 0, 0, 110);
		SDL_RenderFillRects(ren, sl, (int)fh);
	}
}

static void apply_scale(void)                         /* "smooth" = linear scaling of the same texture */
{
	if (use_gl) { gl_filter(); return; }
#if SDL_VERSION_ATLEAST(2, 0, 12)
	if (tex) SDL_SetTextureScaleMode(tex, shader == 1 ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
#endif
}

static void flip(void)                                 /* show what was drawn (and, on the GL path, the menu rectangles queued on top) */
{
	if (use_gl) { gl_flush_rects(); if (dump_now) { gl_dump(); dump_now = 0; } SDL_GL_SwapWindow(win); }
	else SDL_RenderPresent(ren);
}

static void draw_hud(void);
static void draw_overlay(void);

static void present(void)
{
	if (!fw || !fh || !(use_gl ? gltex != 0 : tex != NULL)) return;
	draw_game();
	draw_overlay();                                   /* the side menu, over the game */
	draw_hud();
	flip();
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (hw_ok && data == RETRO_HW_FRAME_BUFFER_VALID) {   /* hardware core: the frame is already in our FBO */
		if (w && h) { gl_frames++; fw = w; fh = h; }
		present(); return;
	}
	if (hw_ok && !data) { present(); return; }
	if (data && w && h) {
		if (use_gl) { gl_frame(data, w, h, pitch); gl_frames++; fw = w; fh = h; }
		else {
			if (!tex || tex_w < (int)w || tex_h < (int)h || tex_fmt != sdl_fmt()) {
				if (tex) SDL_DestroyTexture(tex);
				tex_w = w > 0 ? (int)(w > geom.max_width ? w : geom.max_width) : 1;
				tex_h = (int)(h > geom.max_height ? h : geom.max_height);
				tex_fmt = sdl_fmt(); layout_dirty = 1;
				tex = SDL_CreateTexture(ren, tex_fmt, SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
				if (!tex) { fprintf(stderr, "gallium: texture: %s\n", SDL_GetError()); quit = 1; return; }
				apply_scale();
			}
			/* Update streaming texture memory directly. This avoids SDL_UpdateTexture's
			 * extra staging path on some embedded drivers. Core frames may have padded
			 * rows, so copy only the visible pixel bytes. */
			{
				void *pixels = NULL;
				int locked_pitch = 0;
				const size_t row_bytes = (size_t)w * (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4u : 2u);
				int locked = SDL_LockTexture(tex, NULL, &pixels, &locked_pitch) == 0;
				if (locked && pixels && locked_pitch >= (int)row_bytes) {
					if ((size_t)locked_pitch == row_bytes && pitch == row_bytes)
						memcpy(pixels, data, row_bytes * h);
					else
						for (unsigned y = 0; y < h; y++)
							memcpy((unsigned char *)pixels + (size_t)y * locked_pitch,
							       (const unsigned char *)data + (size_t)y * pitch, row_bytes);
					SDL_UnlockTexture(tex);
				} else {
					if (locked) SDL_UnlockTexture(tex);
					SDL_Rect r = { 0, 0, (int)w, (int)h };
					SDL_UpdateTexture(tex, &r, data, (int)pitch);
				}
			}
			fw = w; fh = h;
		}
	}
	if (!data) return;                                /* data == NULL: the core repeats the last frame; skip the redraw and the swap */
	present();
}

/* ------------------------------------------------------------------ audio */
static SDL_AudioDeviceID adev;
static int arate = 44100, vol = 100, avol = 256;      /* avol: volume in 1/256ths */
#define ABUF 4096
static int16_t abuf[ABUF * 2];
static size_t an;
static struct retro_system_timing timing;             /* the latest the core reported */
static int timing_dirty;                              /* changed while running: the main loop applies it */

static void open_audio(void)                          /* (re)open the device at the core's sample rate */
{
	SDL_AudioSpec want, have;
	if (adev) { SDL_CloseAudioDevice(adev); adev = 0; }
	an = 0;
	arate = (int)(timing.sample_rate > 8000 ? timing.sample_rate : 44100);
	SDL_zero(want); want.freq = arate; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 512;
	if ((adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE))) { arate = have.freq; SDL_PauseAudioDevice(adev, 0); }
	else fprintf(stderr, "gallium: audio: %s (running silent)\n", SDL_GetError());
}

static void audio_flush(void)                         /* once per frame: a single locked SDL_QueueAudio instead of hundreds */
{
	if (an && adev && SDL_GetQueuedAudioSize(adev) <= (Uint32)arate * 4 / 3)   /* > 330 ms behind: drop, do not lag */
		SDL_QueueAudio(adev, abuf, (Uint32)(an * 4));
	an = 0;
}

static size_t audio_batch(const int16_t *d, size_t frames)
{
	size_t left = frames;
	if (!adev || vol <= 0) return frames;
	while (left) {
		size_t room = ABUF - an, n = left < room ? left : room;
		if (avol >= 256) memcpy(abuf + an * 2, d, n * 4);
		else for (size_t i = 0; i < n * 2; i++) abuf[an * 2 + i] = (int16_t)((d[i] * avol) >> 8);
		an += n; d += n * 2; left -= n;
		if (an == ABUF) audio_flush();
	}
	return frames;
}

static void audio_sample(int16_t l, int16_t r) { int16_t s[2] = { l, r }; audio_batch(s, 1); }

static void read_volume(void)                         /* percent, written by the Settings page and the side keys */
{
	FILE *f = fopen(volfile, "r");
	int v;
	if (f) { if (fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 100) vol = v; fclose(f); avol = vol * 256 / 100; }
}

/* ------------------------------------------------------------------ input */
enum { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_A, B_B, B_X, B_Y, B_L, B_R, B_L2, B_R2, B_SEL, B_STA, B_MNU, B_N };
static const char *const bname[B_N] = { "up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "l2", "r2", "select", "start", "menu" };
static const int rid[B_N] = { RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT,
	RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_X,
	RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_L2,
	RETRO_DEVICE_ID_JOYPAD_R2, RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START, -1 };
static int kmap[B_N] = { 544, 545, 546, 547, 305, 304, 307, 308, 310, 311, 312, 313, 314, 315, 316 };   /* RG OS layout */
static int evfd[16], nev, amin[16][2], amax[16][2];
static unsigned char held[768];
static int hatx, haty, stick[2];
static unsigned padmask;

static void load_inputmap(void)                       /* "name=code" lines; only a complete map counts, like the launcher */
{
	int m[B_N], found = 0;
	char line[64];
	FILE *f = fopen(mapfile, "r");
	if (!f) return;
	memset(m, -1, sizeof(m));
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		for (int i = 0; i < B_N; i++) if (!strcmp(line, bname[i]) && m[i] < 0) { m[i] = atoi(eq + 1); found++; }
	}
	fclose(f);
	if (found == B_N) memcpy(kmap, m, sizeof(kmap));
}

static int bit(const unsigned long *a, int b) { return (a[b / (8 * sizeof(long))] >> (b % (8 * sizeof(long)))) & 1; }

static void read_stick_range(int slot, int fd)       /* left stick min/max; 0/0 = that axis is absent */
{
	struct input_absinfo ai;
	for (int a = 0; a < 2; a++) {
		amin[slot][a] = 0; amax[slot][a] = 0;
		if (ioctl(fd, EVIOCGABS(ABS_X + a), &ai) == 0) { amin[slot][a] = ai.minimum; amax[slot][a] = ai.maximum; }
	}
}

static void open_pads(void)                           /* the serial-pad bridge if it exists, else every gamepad-like device */
{
	for (int i = 0; i < 32 && nev < 16; i++) {
		char path[32], name[64] = "";
		unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };
		int fd, pad = 0, arrows = 0;
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		if ((fd = open(path, O_RDONLY | O_NONBLOCK)) < 0) continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
		if (!strcmp(name, "galla-serialpad")) {
			for (int j = 0; j < nev; j++) close(evfd[j]);
			nev = 0;
			read_stick_range(nev, fd);
			evfd[nev++] = fd;
			break;
		}
		for (int c = BTN_JOYSTICK; c <= KEY_MAX; c++) pad += bit(keys, c);
		for (int c = KEY_UP; c <= KEY_DOWN; c++) arrows += bit(keys, c);
		if (pad >= 4 || (arrows && bit(keys, KEY_LEFT) && bit(keys, KEY_RIGHT) && bit(keys, KEY_ENTER))) {
			read_stick_range(nev, fd);
			evfd[nev++] = fd;
		} else close(fd);
	}
}

static void poll_pads(void)
{
	struct input_event e;
	for (int i = 0; i < nev; i++)
		while (read(evfd[i], &e, sizeof(e)) == (ssize_t)sizeof(e)) {
			if (e.type == EV_KEY && e.code < sizeof(held)) held[e.code] = e.value != 0;
			else if (e.type == EV_ABS) {
				if (e.code == ABS_HAT0X) hatx = e.value;
				else if (e.code == ABS_HAT0Y) haty = e.value;
				else if (e.code <= ABS_Y && amax[i][e.code] > amin[i][e.code]) {
					long v = ((long)(e.value - amin[i][e.code]) * 65535) / (amax[i][e.code] - amin[i][e.code]) - 32768;
					stick[e.code] = (int)(v < -32767 ? -32767 : v > 32767 ? 32767 : v);
				}
			}
		}
}

static void input_poll_cb(void)
{
	SDL_Event ev;
	unsigned m = 0;
	const Uint8 *k;
	while (SDL_PollEvent(&ev)) {
		if (ev.type == SDL_QUIT || (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE)) quit = 1;
		else if (ev.type == SDL_WINDOWEVENT) { layout_dirty = 1; redraw = 3; }
	}
	poll_pads();
	for (int b = 0; b < B_N; b++)
		if (rid[b] >= 0 && kmap[b] >= 0 && kmap[b] < (int)sizeof(held) && held[kmap[b]]) m |= 1u << rid[b];
	if (hatx < 0) m |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT; else if (hatx > 0) m |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
	if (haty < 0) m |= 1u << RETRO_DEVICE_ID_JOYPAD_UP; else if (haty > 0) m |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
	k = SDL_GetKeyboardState(NULL);                   /* a PC keyboard works too */
	if (k[SDL_SCANCODE_UP]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
	if (k[SDL_SCANCODE_DOWN]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
	if (k[SDL_SCANCODE_LEFT]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
	if (k[SDL_SCANCODE_RIGHT]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
	if (k[SDL_SCANCODE_X]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_A;
	if (k[SDL_SCANCODE_Z]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_B;
	if (k[SDL_SCANCODE_S]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_X;
	if (k[SDL_SCANCODE_A]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;
	if (k[SDL_SCANCODE_Q]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_L;
	if (k[SDL_SCANCODE_W]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_R;
	if (k[SDL_SCANCODE_RETURN]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
	if (k[SDL_SCANCODE_RSHIFT]) m |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
	padmask = m;
	{                                                 /* the side menu itself is galla-gamemenu's (it reads the pad too): Gallium only keeps Menu + Select = quit */
		int mh = (kmap[B_MNU] >= 0 && kmap[B_MNU] < (int)sizeof(held) && held[kmap[B_MNU]]) || k[SDL_SCANCODE_TAB];
		if (mh && (m & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT))) quit = 1;
	}
}

static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (port) return 0;
	device &= RETRO_DEVICE_MASK;
	if (device == RETRO_DEVICE_JOYPAD) return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)padmask : (id < 16 ? (int16_t)((padmask >> id) & 1u) : 0);
	if (device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_LEFT && id < 2) return (int16_t)stick[id];
	return 0;
}

/* ------------------------------------------------------------------ environment */
static uintptr_t hw_get_fb(void);
static retro_proc_address_t hw_get_proc(const char *sym);
static void core_log(enum retro_log_level lvl, const char *fmt, ...)
{
	va_list ap;
	if (lvl < RETRO_LOG_WARN && !verbose) return;
	va_start(ap, fmt);
	fputs("core: ", stderr); vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static void opt_def(const char *key, const char *def) { if (key) kv_set(&defs, key, def ? def : ""); }

static bool env_cb(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
		enum retro_pixel_format f = *(const enum retro_pixel_format *)data;
		if (f != RETRO_PIXEL_FORMAT_XRGB8888 && f != RETRO_PIXEL_FORMAT_RGB565 && f != RETRO_PIXEL_FORMAT_0RGB1555) return false;
		pixfmt = f; return true; }
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY: *(const char **)data = sysdir; return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char **)data = savedir; return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE: *(bool *)data = true; return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: ((struct retro_log_callback *)data)->log = core_log; return true;
	case RETRO_ENVIRONMENT_GET_LANGUAGE: *(unsigned *)data = RETRO_LANGUAGE_ENGLISH; return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: *(int *)data = avenable; return true;
	case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS: return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned *)data = 1; return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool *)data = false; return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;
		const char *s = v->key ? kv_get(&user, v->key) : NULL;
		if (!s && v->key) s = kv_get(&defs, v->key);
		v->value = s;
		return s != NULL; }
	case RETRO_ENVIRONMENT_SET_VARIABLES:
		for (const struct retro_variable *v = data; v && v->key; v++) {
			const char *p = v->value ? strstr(v->value, "; ") : NULL;
			char d[96] = "";
			if (p) { size_t n = strcspn(p += 2, "|"); if (n > 95) n = 95; memcpy(d, p, n); d[n] = 0; }
			opt_def(v->key, d);
		}
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
		const struct retro_core_option_definition *o = cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS ? data :
			((const struct retro_core_options_intl *)data)->us;
		for (; o && o->key; o++) opt_def(o->key, o->default_value ? o->default_value : o->values[0].value);
		return true; }
	case RETRO_ENVIRONMENT_SET_GEOMETRY: geom = *(const struct retro_game_geometry *)data; return true;
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
		const struct retro_system_av_info *i = data;
		geom = i->geometry; timing = i->timing; timing_dirty = 1;
		return true; }
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback *h = data;
		unsigned mj, mn = 0;
		if (hw_ok) return false;
		switch (h->context_type) {                    /* GL ES 2.0 up to 3.1 (Mali-G52 / Panfrost); a core retries lower versions on false */
		case RETRO_HW_CONTEXT_OPENGLES2: mj = 2; break;
		case RETRO_HW_CONTEXT_OPENGLES3: mj = 3; break;
		case RETRO_HW_CONTEXT_OPENGLES_VERSION: mj = h->version_major; mn = h->version_minor; break;
		default: hw_requested = 1; return false;      /* desktop GL, Vulkan, D3D */
		}
		if (mj < 2 || mj > 3 || (mj == 3 && mn > 1) || (getenv("GALLIUM_GL") && !strcmp(getenv("GALLIUM_GL"), "0"))) { hw_requested = 1; return false; }
		h->get_current_framebuffer = hw_get_fb; h->get_proc_address = hw_get_proc;
		hw = *h; hw_major = mj; hw_minor = mn; hw_ok = 1;
		return true; }
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: *(unsigned *)data = RETRO_HW_CONTEXT_OPENGLES3; return true;   /* no GL context here: such cores fall back to RetroArch */
	case RETRO_ENVIRONMENT_SHUTDOWN: quit = 1; return true;
	case RETRO_ENVIRONMENT_SET_ROTATION:
	case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
	case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
	case RETRO_ENVIRONMENT_SET_MESSAGE: return true;
	default: return false;
	}
}

/* ------------------------------------------------------------------ saves */
static unsigned char *sram_copy, *wbuf;
static size_t sram_copy_n, wn;
static SDL_Thread *wthr;
static SDL_atomic_t wbusy, wfail;

static void sram_load(void)
{
	size_t n = c_get_memory_size(RETRO_MEMORY_SAVE_RAM);
	void *p = c_get_memory_data(RETRO_MEMORY_SAVE_RAM);
	FILE *f;
	if (!n || !p || !(f = fopen(srampath, "rb"))) return;
	if (fread(p, 1, n, f)) { /* a short file leaves the rest as the core initialised it */ }
	fclose(f);
}

static int sram_write(void *unused)                   /* written via a temp file so a power cut cannot truncate the save */
{
	char tmp[520];
	FILE *f;
	int ok = 0;
	(void)unused;
	snprintf(tmp, sizeof(tmp), "%s.tmp", srampath);
	if ((f = fopen(tmp, "wb"))) {
		if (fwrite(wbuf, 1, wn, f) == wn) { fflush(f); fsync(fileno(f)); ok = 1; }
		fclose(f);
		if (!ok || rename(tmp, srampath)) { unlink(tmp); ok = 0; }
	}
	if (!ok) SDL_AtomicSet(&wfail, 1);
	SDL_AtomicSet(&wbusy, 0);
	return 0;
}

static void sram_save(int sync)                       /* only when it changed; the periodic save runs on a thread */
{
	size_t n = c_get_memory_size(RETRO_MEMORY_SAVE_RAM);
	void *p = c_get_memory_data(RETRO_MEMORY_SAVE_RAM);
	unsigned char *nb;
	if (!n || !p) return;
	if (wthr) {
		if (!sync && SDL_AtomicGet(&wbusy)) return;   /* previous write still running: try again next time */
		SDL_WaitThread(wthr, NULL); wthr = NULL;
	}
	if (SDL_AtomicGet(&wfail)) { SDL_AtomicSet(&wfail, 0); free(sram_copy); sram_copy = NULL; sram_copy_n = 0; }   /* retry */
	if (sram_copy && sram_copy_n == n && !memcmp(sram_copy, p, n)) return;
	if (!(nb = realloc(wbuf, n))) return;
	wbuf = nb; wn = n; memcpy(wbuf, p, n);
	if ((nb = realloc(sram_copy, n))) { sram_copy = nb; sram_copy_n = n; memcpy(sram_copy, p, n); }
	SDL_AtomicSet(&wbusy, 1);
	if (sync || !(wthr = SDL_CreateThread(sram_write, "sramwrite", NULL))) sram_write(NULL);
}

/* ------------------------------------------------------------------ in-game menu */
/* A tap of Menu pauses the game and slides a panel in from the left: Resume / Restart / Shader / Quit. D-pad Up/Down
 * moves, A or Start picks, B or Menu again resumes. A/Start/B act on release so the game never sees the press that
 * picked Resume. Drawn with the launcher's pixel font on a 240x240 logical canvas scaled by whole numbers, in the
 * launcher's saved colour scheme (ROMS:/galla/colorscheme). */
typedef struct { Uint8 r, g, b; } Rgb;
static const struct { const char *name; int hue; float sat; } THEMES[] = {
	{ "Crimson", 0, 1.f },   { "Orange", 28, 1.f },  { "Gold", 48, 1.f },
	{ "Green", 135, .85f },  { "Teal", 182, .9f },   { "Blue", 223, .9f },
	{ "Purple", 275, .85f }, { "Pink", 330, .85f },  { "Mono", 0, 0.f },
};
#define NTHEME ((int)(sizeof(THEMES) / sizeof(*THEMES)))
static int theme;
static Rgb K_BLACK, K_SHADE, K_WHITE, K_DIM, K_RED, K_REDL, K_REDM;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static Rgb tint(Rgb c)                                /* the same hue turn Xenon uses, keeping each colour's brightness */
{
	float r = c.r, g = c.g, b = c.b, v[3];
	float hi = fmaxf(r, fmaxf(g, b)), lo = fminf(r, fminf(g, b)), d = hi - lo;
	float h = d <= 0 ? 0 : hi == r ? 60 * (g - b) / d : hi == g ? 120 + 60 * (b - r) / d : 240 + 60 * (r - g) / d;
	float want = .299f * r + .587f * g + .114f * b, got;
	if (!theme) return c;
	h = fmodf(h + THEMES[theme].hue + 720, 360);
	d *= THEMES[theme].sat;
	for (int i = 0; i < 3; i++) {
		float k = fmodf((i == 0 ? 5 : i == 1 ? 3 : 1) + h / 60, 6);
		v[i] = hi - d * clampf(fminf(k, 4 - k), 0, 1);
	}
	got = .299f * v[0] + .587f * v[1] + .114f * v[2];
	for (int i = 0; i < 3; i++) {
		if (got > want) v[i] *= want / got;
		else if (got < 255) v[i] += (255 - v[i]) * (want - got) / (255 - got);
	}
	return (Rgb){ (Uint8)(v[0] + .5f), (Uint8)(v[1] + .5f), (Uint8)(v[2] + .5f) };
}

static void palette(void)
{
	char v[32] = "";
	FILE *f = fopen(themefile, "r");
	theme = 0;
	if (f) {
		if (fgets(v, sizeof(v), f)) {
			v[strcspn(v, "\r\n")] = 0;
			for (int i = 0; i < NTHEME; i++) if (!strcasecmp(v, THEMES[i].name)) theme = i;
		}
		fclose(f);
	}
	K_BLACK = tint((Rgb){ 8, 0, 3 });       K_SHADE = tint((Rgb){ 24, 0, 6 });
	K_WHITE = tint((Rgb){ 255, 244, 244 }); K_DIM   = tint((Rgb){ 216, 168, 172 });
	K_RED   = tint((Rgb){ 232, 40, 52 });   K_REDL  = tint((Rgb){ 255, 112, 120 });
	K_REDM  = tint((Rgb){ 150, 18, 32 });
}

static void fillr(int x, int y, int w, int h, Rgb c, int a)
{
	SDL_Rect r = { x, y, w, h };
	if (use_gl) { gl_rect(x, y, w, h, c.r, c.g, c.b, (Uint8)a); return; }
	SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, (Uint8)a);
	SDL_RenderFillRect(ren, &r);
}

static void glyph(int x, int y, int g, int S, Rgb c)
{
	for (int r = 0; r < PXF_H; r++) {
		unsigned bits = px_font[g][r];
		for (int col = 0; col < PXF_W; ) {
			int run = 1;
			if (!((bits >> (PXF_W - 1 - col)) & 1)) { col++; continue; }
			while (col + run < PXF_W && ((bits >> (PXF_W - 1 - col - run)) & 1)) run++;
			fillr(x + col * S, y + r * S, run * S, S, c, 255);
			col += run;
		}
	}
}

static void text(int x, int y, const char *str, int S, Rgb c, int bold)      /* 1px drop shadow, optional bold smear */
{
	for (int pass = 0; pass < 2; pass++)
		for (const char *p = str; *p; p++) {
			int g = (unsigned char)*p, px = x + (int)(p - str) * PXF_ADV * S;
			if (g < 32 || g > 126) g = '?';
			g -= 32;
			if (!pass) { glyph(px + S, y + S, g, S, K_BLACK); if (bold && !PXF_NOSMEAR(g)) glyph(px + 2 * S, y + S, g, S, K_BLACK); }
			else { glyph(px, y, g, S, c); if (bold && !PXF_NOSMEAR(g)) glyph(px + S, y, g, S, c); }
		}
}

/* Performance HUD, driven by the same switches galla-session gives RetroArch: Settings > Show FPS (ROMS:/galla/showfps = 1)
 * and ROMS:/galla/overlay.conf (else /etc/galla/overlay.conf): fps_show, framecount_show, statistics_show, memory_show,
 * core_status_enable, fps_update_interval. A row is only drawn when its switch is on AND there is something to show. */
static int hud_fps, hud_framecount, hud_stats, hud_mem, hud_core, hud_interval = 1;
static Uint64 hud_last_tick, hud_ticks;
static unsigned long hud_frames, hud_total_frames, hud_skipped;
static double hud_rate;
static long hud_used_kb, hud_total_kb;                /* system memory in use / installed; 0 = /proc/meminfo unreadable */

static int hud_truthy(const char *v) { return !strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on"); }

static int hud_conf(const char *key, char *out, size_t n)   /* 1 when overlay.conf sets key (the card's file wins over the image's, as in galla-session) */
{
	char line[160], *eq, *k, *v;
	FILE *f = fopen("/mnt/ROMS/galla/overlay.conf", "r");
	if (!f) f = fopen("/etc/galla/overlay.conf", "r");
	if (!f) return 0;
	while (fgets(line, sizeof(line), f)) {
		if (!(eq = strchr(line, '='))) continue;
		*eq++ = 0; k = line; v = eq;
		while (*k == ' ' || *k == '\t') k++;
		if (*k == '#') continue;
		while (*v == ' ' || *v == '\t') v++;
		k[strcspn(k, " \t\r\n")] = 0;
		v[strcspn(v, " \t\r\n")] = 0;
		if (!strcmp(k, key)) { snprintf(out, n, "%s", v); fclose(f); return 1; }
	}
	fclose(f);
	return 0;
}

static int hud_flag(const char *name)                 /* a one-line switch file in ROMS:/galla */
{
	char path[256], value[24] = "";
	FILE *f;
	snprintf(path, sizeof(path), "/mnt/ROMS/galla/%s", name);
	if (!(f = fopen(path, "r"))) return 0;
	if (fgets(value, sizeof(value), f)) value[strcspn(value, "\r\n")] = 0;
	fclose(f);
	return hud_truthy(value);
}

static int hud_config_flag(const char *key, const char *legacy)
{
	char v[24];
	if (legacy && !strcmp(legacy, "showfps") && hud_flag("showfps")) return 1;   /* Settings > Show FPS forces the counter on */
	if (hud_conf(key, v, sizeof(v))) return hud_truthy(v);
	return legacy ? hud_flag(legacy) : 0;
}

static void hud_sample_mem(void)                      /* "MEM used/total": from /proc/meminfo, absent when it cannot be read */
{
	char line[128];
	long total = 0, avail = -1;
	FILE *f = fopen("/proc/meminfo", "r");
	hud_used_kb = hud_total_kb = 0;
	if (!f) return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "MemTotal: %ld kB", &total) == 1) continue;
		if (sscanf(line, "MemAvailable: %ld kB", &avail) == 1) break;
	}
	fclose(f);
	if (total > 0 && avail >= 0 && avail <= total) { hud_total_kb = total; hud_used_kb = total - avail; }
}

static void hud_init(void)
{
	char v[24];
	hud_fps = hud_config_flag("fps_show", "showfps");
	hud_framecount = hud_config_flag("framecount_show", "showframecount");
	hud_stats = hud_config_flag("statistics_show", "showstats");
	hud_mem = hud_config_flag("memory_show", NULL);
	hud_core = hud_config_flag("core_status_enable", NULL);
	if (hud_conf("fps_update_interval", v, sizeof(v)) && atoi(v) >= 1 && atoi(v) <= 60) hud_interval = atoi(v);
	hud_last_tick = SDL_GetPerformanceCounter();
	hud_ticks = SDL_GetPerformanceFrequency();
	if (hud_mem) hud_sample_mem();
}

#define HUD_ROWS 8
static void draw_hud(void)
{
	char row[HUD_ROWS][64];
	unsigned char bold[HUD_ROWS];
	int n = 0, w = 0, y = 8, ow, oh;
	Uint64 now;
	if (!(hud_fps | hud_framecount | hud_stats | hud_mem | hud_core)) return;
	hud_frames++;
	hud_total_frames++;
	now = SDL_GetPerformanceCounter();
	if (now - hud_last_tick >= hud_ticks * (Uint64)hud_interval) {
		hud_rate = (double)hud_frames * (double)hud_ticks / (double)(now - hud_last_tick);
		hud_frames = 0;
		hud_last_tick = now;
		if (hud_mem) hud_sample_mem();
	}
#define ROW(b, ...) do { if (n < HUD_ROWS) { snprintf(row[n], sizeof(row[n]), __VA_ARGS__); bold[n] = (b); n++; } } while (0)
	if (hud_fps) ROW(1, "FPS %.1f", hud_rate);
	if (hud_framecount) ROW(0, "FRAME %lu", hud_total_frames);
	if (hud_mem && hud_total_kb) ROW(0, "MEM %ld/%ld MB", hud_used_kb / 1024, hud_total_kb / 1024);
	if (hud_stats) {
		ROW(0, "CORE %.18s", coreid);
		if (use_gl && hw_ok) ROW(0, "VIDEO GL ES %u.%u HW", hw_major, hw_minor);
		else ROW(0, "VIDEO %s", use_gl ? "GL ES 2" : "SDL");
	}
	if (hud_core) {
		if (fw && fh) ROW(0, "%ux%u @ %.1f", fw, fh, timing.fps);
		ROW(0, "AUDIO %d HZ", arate);
		ROW(0, "SKIPPED %lu", hud_skipped);
	}
#undef ROW
	if (!n) return;
	for (int i = 0; i < n; i++) { int tw = (int)strlen(row[i]) * PXF_ADV * 2; if (tw > w) w = tw; }
	out_size(&ow, &oh);
	if (w + 18 > ow) w = ow - 18;                         /* never wider than the screen */
	fillr(6, 6, w + 12, n * 22 + 6, (Rgb){ 8, 0, 3 }, 165);
	for (int i = 0; i < n; i++, y += 22)
		text(12, y, row[i], 2, i == 0 && bold[i] ? (Rgb){ 255, 244, 244 } : (Rgb){ 216, 168, 172 }, bold[i]);
}

static void shader_next(void)                         /* SHADER_NEXT: the next entry that works (None always does) */
{
	for (int i = shader, tries = 0; tries < nsh; tries++) {
		i = (i + 1) % nsh;
		if (!use_gl || gl_build(i)) { shader = i; break; }
	}
	apply_scale();
}

/* ------------------------------------------------------------------ side menu
 * The in-game side menu is galla-gamemenu's, the same one RetroArch gets: that daemon reads the pad, pauses the game and
 * shows the panel as an image overlay, all through RetroArch's stdin command FIFO (/run/galla/ra.cmd). Gallium speaks the
 * same few commands on its stdin (galla-session starts it with the FIFO as stdin) and draws the same overlay images:
 *   PAUSE_TOGGLE        stop / resume running the core (the last frame stays on screen)
 *   RESET               reset the game
 *   QUIT                leave (galla-session goes back to the launcher)
 *   OVERLAY_GOTO <n>    show overlay screen n of the cfg (0 = nothing)
 *   SHADER_NEXT         next shader
 * Any other command (MUTE, VOLUME_UP, ... from galla-volkeys) is ignored: the volume comes from ROMS:/galla/volume.
 * The overlay is the PNG set listed in gamemenu.cfg (GALLIUM_OVERLAY_CFG, default /run/galla/gamemenu/gamemenu.cfg), full
 * screen, 8-bit RGBA, alpha-blended over the game and under the HUD. No cfg = no overlay and the commands do nothing visible. */
static char ov_dir[320], ov_name[96][48];
static int ov_n, ov_screen, ov_loaded = -1, ov_w, ov_h, cmd_on;
static SDL_Texture *ov_sdltex;

static void ov_cfg(void)                              /* "overlays = N" and "overlayI_overlay = \"file.png\"" lines */
{
	const char *path = getenv("GALLIUM_OVERLAY_CFG");
	char line[256], *sl;
	FILE *f;
	if (!path || !*path) path = "/run/galla/gamemenu/gamemenu.cfg";
	if (!(f = fopen(path, "r"))) return;
	snprintf(ov_dir, sizeof(ov_dir), "%s", path);
	sl = strrchr(ov_dir, '/'); if (sl) sl[1] = 0; else ov_dir[0] = 0;
	while (fgets(line, sizeof(line), f)) {
		int n, i; char name[48];
		if (sscanf(line, "overlays = %d", &n) == 1) ov_n = n > 96 ? 96 : n;
		else if (sscanf(line, "overlay%d_overlay = \"%47[^\"]\"", &i, name) == 2 && i >= 0 && i < 96) snprintf(ov_name[i], sizeof(ov_name[i]), "%s", name);
	}
	fclose(f);
}

static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

static unsigned char *png_load(const char *path, int *pw, int *ph)   /* 8-bit RGBA, no interlace: what galla-gamemenu writes */
{
	FILE *f = fopen(path, "rb");
	unsigned char *file = NULL, *idat = NULL, *raw = NULL, *out = NULL;
	long fn = 0;
	size_t idn = 0, pos = 8, stride, rawn;
	unsigned w = 0, h = 0;
	int ok = 0;
	uLongf rl;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); fn = ftell(f); fseek(f, 0, SEEK_SET);
	if (fn < 33 || fn > (32L << 20) || !(file = malloc((size_t)fn)) || fread(file, 1, (size_t)fn, f) != (size_t)fn) { fclose(f); free(file); return NULL; }
	fclose(f);
	if (memcmp(file, "\x89PNG\r\n\x1a\n", 8) || !(idat = malloc((size_t)fn))) goto out;
	while (pos + 12 <= (size_t)fn) {
		unsigned len = be32(file + pos);
		const unsigned char *d = file + pos + 8;
		if (len > (size_t)fn - pos - 12) goto out;
		if (!memcmp(file + pos + 4, "IHDR", 4) && len >= 13) {
			w = be32(d); h = be32(d + 4);
			if (d[8] != 8 || d[9] != 6 || d[12] != 0) goto out;      /* depth 8, RGBA, not interlaced */
		} else if (!memcmp(file + pos + 4, "IDAT", 4)) { memcpy(idat + idn, d, len); idn += len; }
		else if (!memcmp(file + pos + 4, "IEND", 4)) break;
		pos += 12 + (size_t)len;
	}
	if (!w || !h || w > 4096 || h > 4096) goto out;
	stride = (size_t)w * 4; rawn = (size_t)h * (stride + 1);
	if (!(raw = malloc(rawn)) || !(out = malloc((size_t)h * stride))) goto out;
	rl = (uLongf)rawn;
	if (uncompress(raw, &rl, idat, (uLong)idn) != Z_OK || rl != rawn) goto out;
	for (unsigned y = 0; y < h; y++) {                /* undo the per-row filters */
		unsigned char *o = out + y * stride;
		const unsigned char *r = raw + y * (stride + 1) + 1, *up = y ? o - stride : NULL;
		int ft = raw[y * (stride + 1)];
		for (size_t x = 0; x < stride; x++) {
			int a = x >= 4 ? o[x - 4] : 0, b = up ? up[x] : 0, c = (up && x >= 4) ? up[x - 4] : 0, v = r[x];
			switch (ft) {
			case 0: break;
			case 1: v += a; break;
			case 2: v += b; break;
			case 3: v += (a + b) / 2; break;
			case 4: { int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c); v += (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c; break; }
			default: goto out;
			}
			o[x] = (unsigned char)v;
		}
	}
	ok = 1;
out:
	free(file); free(idat); free(raw);
	if (!ok) { free(out); return NULL; }
	*pw = (int)w; *ph = (int)h;
	return out;
}

static void ov_set(int idx)                           /* OVERLAY_GOTO */
{
	char path[400];
	unsigned char *px;
	int w, h;
	if (idx < 0 || idx >= ov_n) idx = 0;
	if (idx == ov_screen) return;
	ov_screen = idx; redraw = 3;
	if (idx == 0 || idx == ov_loaded || !ov_name[idx][0]) return;
	snprintf(path, sizeof(path), "%s%s", ov_dir, ov_name[idx]);
	if (!(px = png_load(path, &w, &h))) { ov_loaded = -1; fprintf(stderr, "gallium: overlay %s: cannot read\n", path); return; }
	if (use_gl) {
		if (!ov_gltex) gGenTextures(1, &ov_gltex);
		gBindTexture(GL_TEXTURE_2D, ov_gltex);
		gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		gTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
		ov_loaded = idx;
	} else {
		if (ov_sdltex) SDL_DestroyTexture(ov_sdltex);
		if ((ov_sdltex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h))) {
			SDL_UpdateTexture(ov_sdltex, NULL, px, w * 4);
			SDL_SetTextureBlendMode(ov_sdltex, SDL_BLENDMODE_BLEND);
			ov_loaded = idx;
		} else ov_loaded = -1;
	}
	ov_w = w; ov_h = h;
	free(px);
}

static void draw_overlay(void)
{
	if (ov_screen <= 0 || ov_loaded != ov_screen) return;
	if (use_gl) {
		static const float va[16] = { -1, 1, 0, 0,   1, 1, 1, 0,   -1, -1, 0, 1,   1, -1, 1, 1 };
		gViewport(0, 0, gl_ow, gl_oh);
		gEnable(GL_BLEND); gBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		gUseProgram(tex_prog);
		gActiveTexture(GL_TEXTURE0); gBindTexture(GL_TEXTURE_2D, ov_gltex);
		gEnableVertexAttribArray(0); gEnableVertexAttribArray(1);
		gVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), va);
		gVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), va + 2);
		gDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		gDisableVertexAttribArray(0); gDisableVertexAttribArray(1);
		gDisable(GL_BLEND);
	} else if (ov_sdltex) SDL_RenderCopy(ren, ov_sdltex, NULL, NULL);
}

static void set_pause(int want)
{
	if (want == paused) return;
	paused = want;
	if (paused) { if (adev) SDL_ClearQueuedAudio(adev); redraw = 3; }
	else { resumed = 1; redraw = 3; }
}

static void cmd_run(const char *c)
{
	if (!strcmp(c, "QUIT")) quit = 1;
	else if (!strcmp(c, "PAUSE_TOGGLE")) set_pause(!paused);
	else if (!strcmp(c, "RESET")) c_reset();
	else if (!strncmp(c, "OVERLAY_GOTO ", 13)) ov_set(atoi(c + 13));
	else if (!strcmp(c, "SHADER_NEXT")) { shader_next(); redraw = 3; }
	else if (verbose) fprintf(stderr, "gallium: ignoring command '%s'\n", c);
}

static void cmd_init(void)                            /* stdin is the command FIFO when galla-session starts us; a terminal or /dev/null just does nothing */
{
	if (isatty(0)) return;
	if (fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK) == 0) cmd_on = 1;
}

static void cmd_poll(void)                            /* once per loop: the daemon waits for the FIFO to drain before its next command */
{
	static char buf[128];
	static size_t n;
	char in[128];
	ssize_t r;
	if (!cmd_on) return;
	while ((r = read(0, in, sizeof(in))) > 0)
		for (ssize_t i = 0; i < r; i++) {
			if (in[i] == '\n' || in[i] == '\r') { buf[n] = 0; if (n) cmd_run(buf); n = 0; }
			else if (n < sizeof(buf) - 1) buf[n++] = in[i];
		}
	if (r == 0) cmd_on = 0;                           /* writer closed (a pipe in the tests) */
}

/* ------------------------------------------------------------------ main */
static void on_signal(int s) { (void)s; quit = 1; }

static void env_dir(const char **dst, const char *name) { const char *v = getenv(name); if (v && *v) *dst = v; }

int main(int argc, char **argv)
{
	struct retro_system_info si;
	struct retro_system_av_info av;
	struct retro_game_info gi;
	const char *base, *dot, *cpath, *rpath, *fr;
	void *rom = NULL;
	long maxframes = 0, frame = 0;
	int skips = 0;
	Uint64 freq, next = 0;
	int rc = 0;

	if (argc < 3) { fprintf(stderr, "usage: gallium <core_libretro.so> <content>\n"); return RC_FAIL; }
	cpath = argv[1]; rpath = argv[2];
	env_dir(&sysdir, "GALLIUM_SYSTEM_DIR"); env_dir(&savedir, "GALLIUM_SAVE_DIR"); env_dir(&optdir, "GALLIUM_OPTIONS_DIR");
	env_dir(&themefile, "GALLIUM_COLORSCHEME"); env_dir(&volfile, "GALLIUM_VOLUME_FILE"); env_dir(&mapfile, "GALLIUM_INPUTMAP");
	env_dir(&shaderfile, "GALLIUM_SHADER_FILE"); env_dir(&shaderdirs, "GALLIUM_SHADER_DIRS"); env_dir(&dumppath, "GALLIUM_DUMP");
	verbose = getenv("GALLIUM_VERBOSE") != NULL;
	if ((fr = getenv("GALLIUM_FRAMES"))) maxframes = atol(fr);

	base = strrchr(cpath, '/'); base = base ? base + 1 : cpath;
	snprintf(coreid, sizeof(coreid), "%s", base);
	if ((dot = strstr(coreid, ".so"))) coreid[dot - coreid] = 0;
	base = strrchr(rpath, '/'); base = base ? base + 1 : rpath;
	snprintf(rombase, sizeof(rombase), "%s", base);
	if ((dot = strrchr(rombase, '.'))) rombase[dot - rombase] = 0;      /* RetroArch names saves after the content, no extension */
	snprintf(srampath, sizeof(srampath), "%s/%s.srm", savedir, rombase);

	signal(SIGTERM, on_signal); signal(SIGINT, on_signal);
	if (!load_core(cpath)) return RC_CANT;
	if (c_api_version() != RETRO_API_VERSION) { fprintf(stderr, "gallium: core API version %u\n", c_api_version()); return RC_CANT; }
	load_user_options(); load_inputmap(); read_volume(); sh_init();

	c_set_environment(env_cb);
	c_init();
	c_set_video_refresh(video_cb); c_set_audio_sample(audio_sample); c_set_audio_sample_batch(audio_batch);
	c_set_input_poll(input_poll_cb); c_set_input_state(input_state_cb);

	memset(&si, 0, sizeof(si)); c_get_system_info(&si);
	memset(&gi, 0, sizeof(gi)); gi.path = rpath;
	if (!si.need_fullpath) {                          /* the core wants the bytes: read the file (zips are RetroArch's job) */
		FILE *f;
		long sz;
		if ((dot = strrchr(rpath, '.')) && !strcasecmp(dot, ".zip")) { fprintf(stderr, "gallium: zipped content, handing over\n"); rc = RC_CANT; goto out; }
		if (!(f = fopen(rpath, "rb"))) { perror("gallium: content"); rc = RC_FAIL; goto out; }
		fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
		if (sz <= 0 || !(rom = malloc(sz)) || fread(rom, 1, sz, f) != (size_t)sz) { fclose(f); fprintf(stderr, "gallium: cannot read content\n"); rc = RC_FAIL; goto out; }
		fclose(f);
		gi.data = rom; gi.size = sz;
	}
	if (!c_load_game(&gi)) { fprintf(stderr, "gallium: %s did not load the content\n", coreid); rc = RC_CANT; goto out; }
	if (hw_requested && !hw_ok) {                     /* it wants a GL we cannot give (desktop GL, GLES > 3.1): RetroArch's job */
		fprintf(stderr, "gallium: %s needs a hardware GL context, handing over to RetroArch\n", coreid);
		c_unload_game(); rc = RC_CANT; goto out;
	}
	memset(&av, 0, sizeof(av)); c_get_system_av_info(&av);
	geom = av.geometry;
	if (av.timing.fps < 10 || av.timing.fps > 240) av.timing.fps = 60;
	timing = av.timing; timing_dirty = 0;
	arate = (int)(timing.sample_rate > 8000 ? timing.sample_rate : 44100);

	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) < 0) { fprintf(stderr, "gallium: SDL_Init: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload; }
	/* Prefer the hardware GL ES path even when no external shaders are installed.
	 * The built-in pass-through shader is sufficient for normal rendering; requiring
	 * a user shader here needlessly forced many handhelds onto SDL's slow software path.
	 * GALLIUM_GL=0 remains an explicit compatibility switch, and gl_open() falls back
	 * to SDL automatically when the device has no usable GL ES 2 implementation. */
	if (!(getenv("GALLIUM_GL") && !strcmp(getenv("GALLIUM_GL"), "0")))
		use_gl = gl_open(getenv("GALLIUM_WINDOW") != NULL);
	if (hw_ok && (!use_gl || !hw_setup(&geom))) {      /* no GL ES context of the requested version here */
		fprintf(stderr, "gallium: %s needs GL ES %u.%u and it is not available, handing over\n", coreid, hw_major, hw_minor);
		rc = RC_CANT; goto unload;
	}
	if (use_gl) {
		if (shader >= SH_BUILTIN && !gl_build(shader)) shader = 0;       /* the chosen shader does not compile: run without */
		SDL_ShowCursor(SDL_DISABLE);
	} else {
		if (shader >= SH_BUILTIN) { fprintf(stderr, "gallium: shader '%s' needs OpenGL ES, running without it\n", sh[shader].name); shader = 0; }
		nsh = SH_BUILTIN;                             /* the menu offers None / Smooth / Scanlines only */
		if (getenv("GALLIUM_WINDOW")) win = SDL_CreateWindow("Gallium", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 480, SDL_WINDOW_RESIZABLE);
		else if (!(win = SDL_CreateWindow("Gallium", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_OPENGL)))
			win = SDL_CreateWindow("Gallium", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP);   /* no GL (software or dummy video) */
		if (!win) { fprintf(stderr, "gallium: window: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload; }
		SDL_ShowCursor(SDL_DISABLE);
		SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
		if (!(ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED)) && !(ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE))) {
			fprintf(stderr, "gallium: renderer: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload;
		}
	}
	if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) open_audio();
	open_pads();
	ov_cfg(); cmd_init();
	sram_load();
	fprintf(stderr, "gallium: %s, %ux%u @ %.2f fps, %d Hz, %d pad(s), video: %s, shader: %s\n", coreid, geom.base_width, geom.base_height,
		av.timing.fps, arate, nev, use_gl ? (hw_ok ? "GL ES (hardware core)" : "GL ES 2") : "SDL renderer", sh[shader].disp);

	setpriority(PRIO_PROCESS, 0, -8);                 /* best effort (needs root); the core is the only thing that matters */
	freq = SDL_GetPerformanceFrequency();
	palette();
	hud_init();
	while (!quit) {
		int behind = 0;
		cmd_poll();
		if (quit) break;
		if (paused) {                                 /* side menu up: the core does not run, the last frame stays under the overlay */
			input_poll_cb();                          /* window events, SIGTERM, Menu + Select */
			if (redraw > 0) { present(); redraw--; }
			SDL_Delay(16);
			continue;
		}
		if (resumed) { resumed = 0; next = 0; skips = 0; avenable = 3; grace = 3; }
		dump_now = use_gl && dumppath && maxframes && frame + 1 >= maxframes;
		c_run();
		audio_flush();
		if (timing_dirty) {
			int same_rate = timing.sample_rate == av.timing.sample_rate;
			av.timing = timing; timing_dirty = 0; next = 0;
			if (av.timing.fps < 10 || av.timing.fps > 240) av.timing.fps = 60;
			if (!same_rate && SDL_WasInit(SDL_INIT_AUDIO)) open_audio();
		}
		frame++;
		if (maxframes && frame >= maxframes) break;
		if (frame % 600 == 0) sram_save(0);
		if (frame % 60 == 0) read_volume();
		if (adev && vol > 0) {                        /* the sound card is the clock: keep about two frames of audio queued */
			Uint32 want = (Uint32)(arate / av.timing.fps) * 4 * 2, q = SDL_GetQueuedAudioSize(adev);
			behind = frame > 30 && q < want / 2;      /* audio about to run dry: the core is too slow */
			if (q > want) {                           /* one exact sleep instead of up to 40 x 1 ms polls */
				Uint32 ms = (Uint32)((Uint64)(q - want) * 1000 / ((Uint64)arate * 4));
				if (ms > 40) ms = 40;
				if (ms) SDL_Delay(ms);
			}
			next = 0;
		} else {                                      /* no sound device, or muted (nothing queued to wait on) */
			Uint64 now = SDL_GetPerformanceCounter(), step = (Uint64)(freq / av.timing.fps);
			if (!next) next = now;
			next += step;
			if (now > next + freq / 4) next = now;    /* far behind (or just woken from sleep): do not rush to catch up */
			else if (next > now) {
				Uint32 ms = (Uint32)((next - now) * 1000 / freq);
				if (ms) SDL_Delay(ms);
			} else behind = frame > 30 && now > next + step / 2;
		}
		if (grace) { grace--; behind = 0; }            /* the audio queue is empty after a pause: not a slow core */
		if (behind && skips < 2) { avenable = 2; skips++; hud_skipped++; }   /* let the core skip rendering; never more than 2 in a row */
		else { avenable = 3; skips = 0; }
	}
	sram_save(1);
	fprintf(stderr, "gallium: %ld frames\n", frame);
unload:
	if (hw_live && hw.context_destroy) hw.context_destroy();
	c_unload_game();
out:
	c_deinit();
	if (adev) SDL_CloseAudioDevice(adev);
	if (tex) SDL_DestroyTexture(tex);
	if (ov_sdltex) SDL_DestroyTexture(ov_sdltex);
	if (use_gl) gl_close();
	if (ren) SDL_DestroyRenderer(ren);
	if (win) SDL_DestroyWindow(win);
	SDL_Quit();
	for (int i = 0; i < nev; i++) close(evfd[i]);
	free(rom); free(sram_copy); free(wbuf); free(stage);
	return rc;
}
