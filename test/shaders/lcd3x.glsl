// galla-name: LCD 3x
// Each source pixel gets R/G/B vertical stripes and a soft dark line between rows.
// Single pass, GLSL ES 1.00. Best at 3x scale or higher.
#pragma parameter STRIPE "Stripe strength" 0.30 0.0 0.8 0.05
#pragma parameter LINES "Scanline strength" 0.16 0.0 0.6 0.02
#pragma parameter BOOST "Brightness" 1.15 1.0 1.6 0.05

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
uniform float STRIPE;
uniform float LINES;
uniform float BOOST;
#else
#define STRIPE 0.30
#define LINES 0.16
#define BOOST 1.15
#endif

#define TAU 6.28318530718

void main()
{
	vec2 f = fract(vTex * TextureSize);
	// under 3 output pixels per source pixel, use a fixed 3x3 grid to avoid moire
	if (InputSize.x / OutputSize.x > 0.3334 || InputSize.y / OutputSize.y > 0.3334)
		f = fract(gl_FragCoord.xy / 3.0);

	vec3 wave = 0.5 + 0.5 * cos(TAU * (vec3(f.x) - vec3(1.0, 3.0, 5.0) / 6.0));
	vec3 mask = 1.0 - STRIPE * (1.0 - wave);
	float line = 1.0 - LINES * (0.5 + 0.5 * cos(TAU * (f.y - 1.0 / 6.0)));

	vec3 col = texture2D(Texture, vTex).rgb;
	gl_FragColor = vec4(clamp(col * mask * line * BOOST, 0.0, 1.0), 1.0);
}
#endif
