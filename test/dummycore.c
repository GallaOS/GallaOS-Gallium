/* A tiny libretro core for tests: draws a moving gradient, plays silence, keeps 8 bytes of SRAM.
 *   sram[0] = frames run (mod 256)   sram[1] = index of the "dummy_color" option (red|green|blue)
 *   sram[2] = RetroPad bits seen on the last frame (UP/DOWN/LEFT/RIGHT/A/B as bits 0-5)
 * DUMMY_HW=1 makes it ask for a hardware renderer, as a GL core would.
 * DUMMY_FMT=565 / 1555 draws the same red gradient in RGB565 / 0RGB1555 instead of XRGB8888; DUMMY_PITCH=1 pads every row. */
#include <stdlib.h>
#include <string.h>
#include "libretro.h"

static retro_environment_t env;
static retro_video_refresh_t video;
static retro_audio_sample_batch_t audio;
static retro_input_poll_t poll_in;
static retro_input_state_t state_in;
static unsigned char sram[8];
static unsigned frame;
static unsigned fb[160 * 144];
static unsigned short fb16[(160 + 16) * 144];
static int fmt16, pad16;       /* 0 = XRGB8888, 565, 1555 */

unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_set_environment(retro_environment_t e)
{
	static const struct retro_variable v[] = { { "dummy_color", "Colour; red|green|blue" }, { NULL, NULL } };
	env = e; env(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)v);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { poll_in = cb; }
void retro_set_input_state(retro_input_state_t cb) { state_in = cb; }
void retro_init(void) {}
void retro_deinit(void) {}
void retro_get_system_info(struct retro_system_info *i)
{
	memset(i, 0, sizeof(*i));
	i->library_name = "dummy"; i->library_version = "1"; i->valid_extensions = "bin"; i->need_fullpath = false;
}
void retro_get_system_av_info(struct retro_system_av_info *i)
{
	memset(i, 0, sizeof(*i));
	i->geometry.base_width = i->geometry.max_width = 160; i->geometry.base_height = i->geometry.max_height = 144;
	i->geometry.aspect_ratio = 160.0f / 144.0f; i->timing.fps = 60.0; i->timing.sample_rate = 44100.0;
}
void retro_set_controller_port_device(unsigned p, unsigned d) { (void)p; (void)d; }
void retro_reset(void) { frame = 0; }
bool retro_load_game(const struct retro_game_info *g)
{
	enum retro_pixel_format f = RETRO_PIXEL_FORMAT_XRGB8888;
	const char *fm = getenv("DUMMY_FMT");
	if (!g || !g->data || g->size < 4) return false;
	if (fm && !strcmp(fm, "565")) { fmt16 = 565; f = RETRO_PIXEL_FORMAT_RGB565; }
	if (fm && !strcmp(fm, "1555")) { fmt16 = 1555; f = RETRO_PIXEL_FORMAT_0RGB1555; }
	pad16 = getenv("DUMMY_PITCH") != NULL;
	if (getenv("DUMMY_HW")) {
		struct retro_hw_render_callback hw; memset(&hw, 0, sizeof(hw)); hw.context_type = RETRO_HW_CONTEXT_OPENGLES2;
		if (!env(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) return false;
	}
	return env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &f);
}
void retro_unload_game(void) {}
void retro_run(void)
{
	static const char *names[] = { "red", "green", "blue" };
	static const int16_t silence[735 * 2];
	struct retro_variable v = { "dummy_color", NULL };
	unsigned bits = 0, shift = 0;
	poll_in();

	{ static const unsigned ids[6] = { RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT,
		RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B };
	  for (shift = 0; shift < 6; shift++) if (state_in(0, RETRO_DEVICE_JOYPAD, 0, ids[shift])) bits |= 1u << shift; }
	sram[2] = (unsigned char)bits;
	sram[0] = (unsigned char)(++frame);
	if (env(RETRO_ENVIRONMENT_GET_VARIABLE, &v) && v.value)
		for (int i = 0; i < 3; i++) if (!strcmp(v.value, names[i])) sram[1] = (unsigned char)i;
	for (unsigned y = 0; y < 144; y++)
		for (unsigned x = 0; x < 160; x++) {
			unsigned c = (x + frame) & 255;
			if (fmt16) {      /* the same gradient in 5 bits, red channel only (the colour option is ignored here) */
				unsigned r5 = c >> 3;
				fb16[y * (160 + (pad16 ? 16 : 0)) + x] = (unsigned short)(fmt16 == 565 ? r5 << 11 : r5 << 10);
			} else fb[y * 160 + x] = sram[1] == 0 ? c << 16 : sram[1] == 1 ? c << 8 : c;
		}
	if (fmt16) video(fb16, 160, 144, (160 + (pad16 ? 16 : 0)) * 2);
	else video(fb, 160, 144, 160 * 4);
	audio(silence, 735);
}
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *d, size_t s) { (void)d; (void)s; return false; }
bool retro_unserialize(const void *d, size_t s) { (void)d; (void)s; return false; }
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
bool retro_load_game_special(unsigned t, const struct retro_game_info *g, size_t n) { (void)t; (void)g; (void)n; return false; }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? sram : NULL; }
size_t retro_get_memory_size(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? sizeof(sram) : 0; }
