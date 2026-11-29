#include "common.glsl"
#include "pass.glsl"
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aE;
layout(location=0) out vec2 vE; layout(location=1) out vec3 vW;
void main(){ vE=aE; vW=aPos; gl_Position=uVP*vec4(aPos,1.0); FIX_CLIP(); }
