#include "common.glsl"
#include "pass.glsl"
// Skinned model: up to 3 bone weights per vertex (VVD), bone palette = 3x4 row-major matrices in the Draw block
// (3 vec4 per bone, up to 128 bones) that map bind-pose model space to posed model space.
UBO(1) uniform Draw { mat4 uM; vec4 uAmbient; vec4 uTint; ivec4 uFlags; vec4 uBones[384]; };   // uTint.a = alpha
layout(location=0) in vec3 aPos; layout(location=1) in vec3 aN; layout(location=2) in vec2 aUV;
layout(location=3) in vec4 aBones; layout(location=4) in vec4 aWeights;   // indices as floats; weights sum to 1
layout(location=0) out vec3 vN; layout(location=1) out vec2 vUV; layout(location=2) out vec3 vW;
void main(){
  vec4 p = vec4(aPos, 1.0);
  vec3 sp = vec3(0.0), sn = vec3(0.0);
  for (int i = 0; i < 3; i++) {
    float w = aWeights[i];
    if (w <= 0.0) continue;
    int b = int(aBones[i] + 0.5) * 3;
    vec4 r0 = uBones[b], r1 = uBones[b + 1], r2 = uBones[b + 2];
    sp += w * vec3(dot(r0, p), dot(r1, p), dot(r2, p));
    sn += w * vec3(dot(r0.xyz, aN), dot(r1.xyz, aN), dot(r2.xyz, aN));
  }
  vec4 w = uM * vec4(sp, 1.0);
  vW = w.xyz; vN = normalize(mat3(uM) * sn); vUV = aUV;
  gl_Position = uVP * w; FIX_CLIP();
}
