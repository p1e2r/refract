#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { vec4 uColor; ivec4 uFlags; };   // uFlags.x = unlit
layout(location=0) in vec2 vUV; layout(location=1) in vec3 vL; layout(location=2) in vec3 vW;
TEX(0) uniform sampler2D tBase;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec4 b = texture(tBase, vUV);
  vec3 c = pow(b.rgb, vec3(2.2)) * uColor.rgb * (uFlags.x != 0 ? vec3(1.0) : vL) * uEye.w;
  frag = vec4(c, b.a);
}
