// Refract test-element beams (lasers, light bridges, excursion funnels). Clean-room, MIT.
#include "common.glsl"
#include "pass.glsl"
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec4 aColor;
layout(location=0) out vec2 vUV; layout(location=1) out vec4 vColor; layout(location=2) out vec3 vW;
void main(){ vUV = aUV; vColor = aColor; vW = aPos; gl_Position = uVP * vec4(aPos, 1.0); FIX_CLIP(); }
