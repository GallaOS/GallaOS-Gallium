// galla-name: DMG (Game Boy)
// Game Boy (DMG) LCD. Modelled the way the real screen works rather than as a colour ramp: a pale backplate with dark "ink"
// dots on top. A dot's opacity follows how dark the pixel is (even the lightest shade leaves a faint dot, so the grid shows
// on white), the gap between dots shows bare backplate, and each dot casts a translucent shadow down-right onto the
// backplate behind the glass. The ink/backplate colours and the opacity/shadow constants follow libretro's "Gameboy Classic"
// shader, which was tuned against real hardware photos. Single pass, GLSL ES 1.00 compatible.
#pragma parameter PALETTE "Screen (0 DMG, 1 pea soup, 2 Pocket)" 0.0 0.0 2.0 1.0
#pragma parameter QUANTIZE "Snap to 4 shades (0 = smooth)" 1.0 0.0 1.0 1.0
#pragma parameter CONTRAST "Ink contrast" 0.95 0.5 1.0 0.05
#pragma parameter BASELINE "Faint dot on lightest shade" 0.10 0.0 0.3 0.01
#pragma parameter GRID_WIDTH "Dot gap width (output pixels)" 1.0 0.0 3.0 0.25
#pragma parameter SHADOW "Dot shadow opacity" 0.55 0.0 1.0 0.05
#pragma parameter SHADOW_OFFSET "Shadow offset (source pixels)" 0.33 0.0 0.8 0.01
#pragma parameter BRIGHTNESS "Screen light" 1.00 0.6 1.4 0.05
#pragma parameter SATURATION "Colour strength (1 = full, 0 = grey)" 0.55 0.0 1.0 0.05

#if defined(VERTEX)

attribute vec4 VertexCoord;
attribute vec4 TexCoord;
varying vec2 vTex;
uniform mat4 MVPMatrix;

void main()
{
	gl_Position = MVPMatrix * VertexCoord;
	vTex = TexCoord.xy;
}

#elif defined(FRAGMENT)

#ifdef GL_ES
precision mediump float;
#endif

varying vec2 vTex;
uniform sampler2D Texture;
uniform vec2 TextureSize;
uniform vec2 InputSize;
uniform vec2 OutputSize;

#ifdef PARAMETER_UNIFORM
uniform float PALETTE;
uniform float QUANTIZE;
uniform float CONTRAST;
uniform float BASELINE;
uniform float GRID_WIDTH;
uniform float SHADOW;
uniform float SHADOW_OFFSET;
uniform float BRIGHTNESS;
uniform float SATURATION;
#else
#define PALETTE 0.0
#define QUANTIZE 1.0
#define CONTRAST 0.95
#define BASELINE 0.10
#define GRID_WIDTH 1.0
#define SHADOW 0.55
#define SHADOW_OFFSET 0.33
#define BRIGHTNESS 1.00
#define SATURATION 0.55
#endif

// Darkness 0..1 of a source texel (0 = lightest shade, 1 = darkest), by cell index; the cell centre avoids any filtering.
float darkAt(vec2 cell)
{
	vec3 c = texture2D(Texture, (cell + 0.5) / TextureSize).rgb;
	float lum = clamp(dot(c, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);
	float t = lum * 3.0;
	t = mix(t, floor(t + 0.5), QUANTIZE);         // 4 shades when QUANTIZE is on
	return 1.0 - t / 3.0;
}

// Ink opacity of the dot at source position p: darkness plus the faint baseline, zero in the gap between dots.
float inkAt(vec2 p, vec2 gap, vec2 soft)
{
	vec2 cell = floor(p);
	vec2 f = p - cell;
	// The gap sits on the left/top edge of every dot, anti-aliased over one output pixel.
	vec2 on = smoothstep(gap - 0.5 * soft, gap + 0.5 * soft, f);
	float dotmask = on.x * on.y;
	return clamp(darkAt(cell) + BASELINE, 0.0, 1.0) * CONTRAST * dotmask;
}

void main()
{
	// Backplate and ink colour for the chosen screen.
	vec3 bg, ink;
	if (PALETTE < 0.5) {              // DMG: yellow-green backplate, blue-green ink
		bg  = vec3(0.627, 0.667, 0.020);
		ink = vec3(0.114, 0.416, 0.420);
	} else if (PALETTE < 1.5) {       // muted "pea soup" screen
		bg  = vec3(0.769, 0.812, 0.631);
		ink = vec3(0.122, 0.122, 0.122);
	} else {                          // Game Boy Pocket greys
		bg  = vec3(0.740, 0.745, 0.700);
		ink = vec3(0.070, 0.070, 0.070);
	}

	vec2 px = vTex * TextureSize;                 // position in source texels
	vec2 foot = max(InputSize / OutputSize, vec2(0.02)); // source pixels covered by one output pixel
	// Hi-res sources (N64, Dreamcast, PSX ... on this 720x720 panel) have a source pixel about as small as an output pixel, so
	// a gap of one output pixel would swallow the whole dot and wash the picture out to the backplate colour: cap both.
	vec2 gap = min(GRID_WIDTH * foot, vec2(0.25));
	vec2 soft = min(foot, vec2(0.25));

	// Shadow first (the backplate behind the glass), then the dot on top of it.
	float sh = inkAt(px - vec2(SHADOW_OFFSET), gap, soft) * SHADOW;
	vec3 col = mix(bg, ink, sh);
	float a = inkAt(px, gap, soft);
	col = mix(col, ink, a);

	// The raw backplate/ink colours are very vivid (a photo of the panel looks neon yellow): pull them toward grey.
	float lum = dot(col, vec3(0.299, 0.587, 0.114));
	col = mix(vec3(lum), col, SATURATION);
	gl_FragColor = vec4(clamp(col * BRIGHTNESS, 0.0, 1.0), 1.0);
}

#endif
