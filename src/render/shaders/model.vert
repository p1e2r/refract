#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { mat4 uM; vec4 uAmbient; vec4 uTint; ivec4 uFlags; };   // uTint.a = alpha
layout(location=0) in vec3 aPos; layout(location=1) in vec3 aN; layout(location=2) in vec2 aUV;
layout(location=0) out vec3 vN; layout(location=1) out vec2 vUV; layout(location=2) out vec3 vW;
void main(){
  vec4 w = uM * vec4(aPos, 1.0);
  vW = w.xyz; vN = normalize(mat3(uM) * aN); vUV = aUV;
  gl_Position = uVP * w; FIX_CLIP();
}
