#include "common.glsl"
const vec2 P[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
layout(location=0) out vec2 vUV;
void main(){ vUV = RT_UV(P[VERTEX_ID] * 0.5 + 0.5); gl_Position = vec4(P[VERTEX_ID], 0.0, 1.0); FIX_CLIP(); }
