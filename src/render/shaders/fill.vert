#include "common.glsl"
UBO(1) uniform Draw { vec4 uColor; vec4 uZ; };
const vec2 P[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
void main(){ gl_Position = vec4(P[VERTEX_ID], uZ.x, 1.0); FIX_CLIP(); }
