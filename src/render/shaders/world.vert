#include "common.glsl"
#include "pass.glsl"
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec2 aLM;
layout(location=3) in vec3 aN; layout(location=4) in float aAlpha; layout(location=5) in float aCube;
layout(location=0) out vec2 vUV; layout(location=1) out vec2 vLM; layout(location=2) out vec3 vN;
layout(location=3) out float vA; layout(location=4) out vec3 vW; layout(location=5) flat out float vCube;
void main(){ vUV=aUV; vLM=aLM; vN=aN; vA=aAlpha; vW=aPos; vCube=aCube; gl_Position=uVP*vec4(aPos,1.0); FIX_CLIP(); }
