// galla-name: Broken (test)
#if defined(VERTEX)
attribute vec4 VertexCoord;
void main() { gl_Position = VertexCoord; }
#elif defined(FRAGMENT)
void main() { gl_FragColor = this_is_not_glsl; }
#endif
