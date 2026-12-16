/*
 * relish - Relish Loader: a small libretro core loader for GallaOS.
 *
 *   relish <core_libretro.so> <content file>
 *
 * Loads the core, runs it with SDL2 video/audio and evdev input (the button map is ROMS:/galla/inputmap, the same
 * file Mustard and RetroArch use), and gives it its saves (SRAM) and options (ROMS:/galla/core-options/<core>.cfg).
 * Menu + Select quits. No menus, no overlays, no shaders: that is the point.
 *
 * Exit status: 0 = ended normally, 1 = error, 3 = this core/content cannot run here (hardware-rendered core, zipped
 * content for a core that wants a file, ...). galla-session starts RetroArch instead when it sees 3.
 *
 * Environment (all optional): RELISH_SYSTEM_DIR, RELISH_SAVE_DIR, RELISH_OPTIONS_DIR, RELISH_VOLUME_FILE,
 * RELISH_INPUTMAP, RELISH_WINDOW=1 (a window instead of fullscreen), RELISH_FRAMES=<n> (quit after n frames),
 * RELISH_VERBOSE=1 (log the core's INFO/DEBUG lines too).
 */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>
#include "libretro.h"

#define RC_FAIL 1
#define RC_CANT 3

static const char *sysdir = "/mnt/ROMS/bios", *savedir = "/mnt/ROMS/galla/saves", *optdir = "/mnt/ROMS/galla/core-options";
static const char *volfile = "/mnt/ROMS/galla/volume", *mapfile = "/mnt/ROMS/galla/inputmap";
static char coreid[96], rombase[256], srampath[512];
static volatile sig_atomic_t quit;
static int verbose, avenable = 3;                    /* avenable: bit0 video, bit1 audio (cleared video bit = frameskip) */

/* ------------------------------------------------------------------ the core */
static void *core;
#define FN(n) static __typeof__(retro_##n) *c_##n
FN(init); FN(deinit); FN(run); FN(api_version); FN(get_system_info); FN(get_system_av_info); FN(set_environment);
FN(set_video_refresh); FN(set_audio_sample); FN(set_audio_sample_batch); FN(set_input_poll); FN(set_input_state);
FN(load_game); FN(unload_game); FN(get_memory_data); FN(get_memory_size);

static int load_core(const char *path)
{
	if (!(core = dlopen(path, RTLD_NOW | RTLD_LOCAL))) { fprintf(stderr, "relish: %s\n", dlerror()); return 0; }
#define L(n) if (!(c_##n = dlsym(core, "retro_" #n))) { fprintf(stderr, "relish: core has no retro_" #n "\n"); return 0; }
	L(init) L(deinit) L(run) L(api_version) L(get_system_info) L(get_system_av_info) L(set_environment)
	L(set_video_refresh) L(set_audio_sample) L(set_audio_sample_batch) L(set_input_poll) L(set_input_state)
	L(load_game) L(unload_game) L(get_memory_data) L(get_memory_size)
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
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static int tex_w, tex_h;
static Uint32 tex_fmt;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static struct retro_game_geometry geom;
static unsigned fw, fh;

static Uint32 sdl_fmt(void)
{
	return pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? SDL_PIXELFORMAT_RGB888 :
	       pixfmt == RETRO_PIXEL_FORMAT_RGB565 ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_RGB555;
}

static SDL_Rect dst;                                  /* cached letterbox; recomputed only when something changed */
static int layout_dirty = 1, clears;
static unsigned lay_w, lay_h;
static float lay_a;

static void present(void)
{
	SDL_Rect src = { 0, 0, (int)fw, (int)fh };
	if (!tex || !fw || !fh) return;
	if (layout_dirty || lay_w != fw || lay_h != fh || lay_a != geom.aspect_ratio) {
		int ow, oh, dw, dh;
		float a = geom.aspect_ratio > 0 ? geom.aspect_ratio : (float)fw / fh;
		SDL_GetRendererOutputSize(ren, &ow, &oh);
		dh = oh; dw = (int)(dh * a + 0.5f);
		if (dw > ow) { dw = ow; dh = (int)(dw / a + 0.5f); }
		dst = (SDL_Rect){ (ow - dw) / 2, (oh - dh) / 2, dw, dh };
		lay_w = fw; lay_h = fh; lay_a = geom.aspect_ratio; layout_dirty = 0;
		clears = 4;                                   /* every swap-chain buffer needs the new black bars */
	}
	if (clears > 0) { SDL_RenderClear(ren); clears--; }
	SDL_RenderCopy(ren, tex, &src, &dst);
	SDL_RenderPresent(ren);
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (data && w && h) {
		if (!tex || tex_w < (int)w || tex_h < (int)h || tex_fmt != sdl_fmt()) {
			if (tex) SDL_DestroyTexture(tex);
			tex_w = w > 0 ? (int)(w > geom.max_width ? w : geom.max_width) : 1;
			tex_h = (int)(h > geom.max_height ? h : geom.max_height);
			tex_fmt = sdl_fmt(); layout_dirty = 1;
			tex = SDL_CreateTexture(ren, tex_fmt, SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
			if (!tex) { fprintf(stderr, "relish: texture: %s\n", SDL_GetError()); quit = 1; return; }
		}
		SDL_Rect r = { 0, 0, (int)w, (int)h };
		SDL_UpdateTexture(tex, &r, data, (int)pitch);
		fw = w; fh = h;
	}
	present();                                        /* data == NULL: the core repeats the last frame */
}

/* ------------------------------------------------------------------ audio */
static SDL_AudioDeviceID adev;
static int arate = 44100, vol = 100, avol = 256;      /* avol: volume in 1/256ths */
#define ABUF 4096
static int16_t abuf[ABUF * 2];
static size_t an;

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
			nev = 0; evfd[nev++] = fd;
			break;
		}
		for (int c = BTN_JOYSTICK; c <= KEY_MAX; c++) pad += bit(keys, c);
		for (int c = KEY_UP; c <= KEY_DOWN; c++) arrows += bit(keys, c);
		if (pad >= 4 || (arrows && bit(keys, KEY_LEFT) && bit(keys, KEY_RIGHT) && bit(keys, KEY_ENTER))) {
			struct input_absinfo ai;
			for (int a = 0; a < 2; a++) {
				amin[nev][a] = 0; amax[nev][a] = 0;
				if (ioctl(fd, EVIOCGABS(ABS_X + a), &ai) == 0) { amin[nev][a] = ai.minimum; amax[nev][a] = ai.maximum; }
			}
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
		else if (ev.type == SDL_WINDOWEVENT) layout_dirty = 1;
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
	if (kmap[B_MNU] >= 0 && kmap[B_MNU] < (int)sizeof(held) && held[kmap[B_MNU]] && (m & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT))) quit = 1;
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
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: geom = ((const struct retro_system_av_info *)data)->geometry; return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER: return false;   /* no GL context here: such cores fall back to RetroArch */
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

	if (argc < 3) { fprintf(stderr, "usage: relish <core_libretro.so> <content>\n"); return RC_FAIL; }
	cpath = argv[1]; rpath = argv[2];
	env_dir(&sysdir, "RELISH_SYSTEM_DIR"); env_dir(&savedir, "RELISH_SAVE_DIR"); env_dir(&optdir, "RELISH_OPTIONS_DIR");
	env_dir(&volfile, "RELISH_VOLUME_FILE"); env_dir(&mapfile, "RELISH_INPUTMAP");
	verbose = getenv("RELISH_VERBOSE") != NULL;
	if ((fr = getenv("RELISH_FRAMES"))) maxframes = atol(fr);

	base = strrchr(cpath, '/'); base = base ? base + 1 : cpath;
	snprintf(coreid, sizeof(coreid), "%s", base);
	if ((dot = strstr(coreid, ".so"))) coreid[dot - coreid] = 0;
	base = strrchr(rpath, '/'); base = base ? base + 1 : rpath;
	snprintf(rombase, sizeof(rombase), "%s", base);
	if ((dot = strrchr(rombase, '.'))) rombase[dot - rombase] = 0;      /* RetroArch names saves after the content, no extension */
	snprintf(srampath, sizeof(srampath), "%s/%s.srm", savedir, rombase);

	signal(SIGTERM, on_signal); signal(SIGINT, on_signal);
	if (!load_core(cpath)) return RC_CANT;
	if (c_api_version() != RETRO_API_VERSION) { fprintf(stderr, "relish: core API version %u\n", c_api_version()); return RC_CANT; }
	load_user_options(); load_inputmap(); read_volume();

	c_set_environment(env_cb);
	c_init();
	c_set_video_refresh(video_cb); c_set_audio_sample(audio_sample); c_set_audio_sample_batch(audio_batch);
	c_set_input_poll(input_poll_cb); c_set_input_state(input_state_cb);

	memset(&si, 0, sizeof(si)); c_get_system_info(&si);
	memset(&gi, 0, sizeof(gi)); gi.path = rpath;
	if (!si.need_fullpath) {                          /* the core wants the bytes: read the file (zips are RetroArch's job) */
		FILE *f;
		long sz;
		if ((dot = strrchr(rpath, '.')) && !strcasecmp(dot, ".zip")) { fprintf(stderr, "relish: zipped content, handing over\n"); rc = RC_CANT; goto out; }
		if (!(f = fopen(rpath, "rb"))) { perror("relish: content"); rc = RC_FAIL; goto out; }
		fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
		if (sz <= 0 || !(rom = malloc(sz)) || fread(rom, 1, sz, f) != (size_t)sz) { fclose(f); fprintf(stderr, "relish: cannot read content\n"); rc = RC_FAIL; goto out; }
		fclose(f);
		gi.data = rom; gi.size = sz;
	}
	if (!c_load_game(&gi)) { fprintf(stderr, "relish: %s did not load the content\n", coreid); rc = RC_CANT; goto out; }
	memset(&av, 0, sizeof(av)); c_get_system_av_info(&av);
	geom = av.geometry;
	if (av.timing.fps < 10 || av.timing.fps > 240) av.timing.fps = 60;
	arate = (int)(av.timing.sample_rate > 8000 ? av.timing.sample_rate : 44100);

	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) < 0) { fprintf(stderr, "relish: SDL_Init: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload; }
	if (getenv("RELISH_WINDOW")) win = SDL_CreateWindow("Relish", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 480, SDL_WINDOW_RESIZABLE);
	else if (!(win = SDL_CreateWindow("Relish", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_OPENGL)))
		win = SDL_CreateWindow("Relish", 0, 0, 0, 0, SDL_WINDOW_FULLSCREEN_DESKTOP);   /* no GL (software or dummy video) */
	if (!win) { fprintf(stderr, "relish: window: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload; }
	SDL_ShowCursor(SDL_DISABLE);
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
	if (!(ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED)) && !(ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE))) {
		fprintf(stderr, "relish: renderer: %s\n", SDL_GetError()); rc = RC_FAIL; goto unload;
	}
	if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
		SDL_AudioSpec want, have;
		SDL_zero(want); want.freq = arate; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 512;
		if ((adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE))) { arate = have.freq; SDL_PauseAudioDevice(adev, 0); }
		else fprintf(stderr, "relish: audio: %s (running silent)\n", SDL_GetError());
	}
	open_pads();
	sram_load();
	fprintf(stderr, "relish: %s, %ux%u @ %.2f fps, %d Hz, %d pad(s)\n", coreid, geom.base_width, geom.base_height, av.timing.fps, arate, nev);

	setpriority(PRIO_PROCESS, 0, -8);                 /* best effort (needs root); the core is the only thing that matters */
	freq = SDL_GetPerformanceFrequency();
	while (!quit) {
		int behind = 0;
		c_run();
		audio_flush();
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
		if (behind && skips < 2) { avenable = 2; skips++; }   /* let the core skip rendering; never more than 2 in a row */
		else { avenable = 3; skips = 0; }
	}
	sram_save(1);
	fprintf(stderr, "relish: %ld frames\n", frame);
unload:
	c_unload_game();
out:
	c_deinit();
	if (adev) SDL_CloseAudioDevice(adev);
	if (tex) SDL_DestroyTexture(tex);
	if (ren) SDL_DestroyRenderer(ren);
	if (win) SDL_DestroyWindow(win);
	SDL_Quit();
	for (int i = 0; i < nev; i++) close(evfd[i]);
	free(rom); free(sram_copy); free(wbuf);
	return rc;
}
