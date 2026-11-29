#include "common.glsl"
#include "pass.glsl"
// Particle quads streamed from the CPU (world-space corners). uv0/uv1: the two sheet frames blended by aBlend.
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV0; layout(location=2) in vec2 aUV1;
layout(location=3) in vec4 aColor; layout(location=4) in float aBlend;
layout(location=0) out vec2 vUV0; layout(location=1) out vec2 vUV1; layout(location=2) out vec4 vColor;
layout(location=3) out float vBlend; layout(location=4) out vec3 vW;
void main(){
  vUV0 = aUV0; vUV1 = aUV1; vColor = aColor; vBlend = aBlend; vW = aPos;
  gl_Position = uVP * vec4(aPos, 1.0); FIX_CLIP();
}
