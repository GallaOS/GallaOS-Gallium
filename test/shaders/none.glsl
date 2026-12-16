// galla-name: Off
// Pass-through: draws the game unchanged. Used as the "Off" entry so the in-game menu can cycle shaders.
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
void main()
{
	gl_FragColor = vec4(texture2D(Texture, vTex).rgb, 1.0);
}
#endif
