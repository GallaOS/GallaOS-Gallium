// galla-name: LCD grid
// LCD grid: GBA-style pixel-cell LCD. Every source pixel gets a soft vertical R/G/B subpixel stripe (each channel peaks in
// its own third of the cell and falls to ~60% on the far side, so colours fringe at edges) and a gentle darkening of the
// row gaps. The mask profile was measured from a real GBA-style LCD screenshot, so the defaults reproduce it.
// Single pass, GLSL ES 1.00 compatible (RetroArch's gl driver on GLES/KMS). Works at any source resolution: when a source
// pixel is under 3 output pixels wide the pattern sits on a fixed 3x3 output-pixel cell instead.
#pragma parameter LCD_STRENGTH "Subpixel stripe strength" 1.0 0.0 1.5 0.05
#pragma parameter ROW_STRENGTH "Row gap darkness" 1.0 0.0 2.0 0.05
#pragma parameter BRIGHTNESS "Brightness make-up" 1.00 1.0 1.6 0.05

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
uniform float LCD_STRENGTH;
uniform float ROW_STRENGTH;
uniform float BRIGHTNESS;
#else
#define LCD_STRENGTH 1.0
#define ROW_STRENGTH 1.0
#define BRIGHTNESS 1.00
#endif

#define TAU 6.28318530718

// Measured profile: a channel is 1.0 at the centre of its stripe and MASK_MIN on the opposite side of the cell.
#define MASK_MIN 0.60
#define MASK_SHAPE 1.00
// Row gaps: brightness lost at the top/bottom edge of a source row (centre of the row is 1.0).
#define ROW_DIP 0.13
#define ROW_SHAPE 1.50

void main()
{
	// Source pixels covered by one output pixel. While a source pixel is 3 or more output pixels wide the pattern is laid on
	// the source pixels. Beyond that (N64, Dreamcast, PSX hi-res modes ... on this 720x720 panel) a per-source-pixel pattern
	// cannot be resolved, and it used to fade away completely, so there the same pattern is laid on a fixed 3x3
	// output-pixel cell instead, which looks the same at any source resolution.
	vec2 foot = InputSize / OutputSize;
	vec2 px = vTex * TextureSize;                 // position in source texels
	vec2 cell = floor(px);
	vec2 f = px - cell;                           // 0..1 inside the source pixel
	vec3 col;
	if (foot.x > 0.3334 || foot.y > 0.3334) {
		f = fract(gl_FragCoord.xy / 3.0);         // 0..1 inside a 3x3 output-pixel cell
		col = texture2D(Texture, vTex).rgb;
	} else {
		col = texture2D(Texture, (cell + 0.5) / TextureSize).rgb;
	}

	// Subpixel stripes: R, G, B centred at 1/6, 1/2, 5/6 of the cell (left to right).
	vec3 d = vec3(f.x) - vec3(1.0 / 6.0, 0.5, 5.0 / 6.0);
	vec3 shape = pow(0.5 + 0.5 * cos(TAU * d), vec3(MASK_SHAPE));
	vec3 mask = MASK_MIN + (1.0 - MASK_MIN) * shape;
	mask = mix(vec3(1.0), mask, clamp(LCD_STRENGTH, 0.0, 1.5));

	// Row gaps: dip at the cell's top/bottom edge.
	float rowd = abs(2.0 * f.y - 1.0);
	float row = 1.0 - ROW_DIP * pow(rowd, ROW_SHAPE);
	row = mix(1.0, row, ROW_STRENGTH);

	col *= mask * row * BRIGHTNESS;
	gl_FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}

#endif
