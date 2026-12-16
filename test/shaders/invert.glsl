// galla-name: Invert (test)
// Test shader: inverts the picture. Also uses #version, FrameCount and a hex-free precision-less fragment stage.
#version 100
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
varying vec2 vTex;
uniform sampler2D Texture;
uniform int FrameCount;
void main()
{
	gl_FragColor = vec4(vec3(1.0) - texture2D(Texture, vTex).rgb + vec3(0.0 * float(FrameCount)), 1.0);
}
#endif
