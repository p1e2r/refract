#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { mat4 uM; vec4 uAmbient; vec4 uTint; ivec4 uFlags; };   // uTint.a = alpha
layout(location=0) in vec3 vN; layout(location=1) in vec2 vUV; layout(location=2) in vec3 vW;
TEX(0) uniform sampler2D tBase;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  int flags = uFlags.x;
  vec4 b = texture(tBase, vUV);
  if ((flags & 4) != 0 && b.a < 0.5) discard;
  vec3 lin = pow(b.rgb, vec3(2.2)) * uTint.rgb;
  vec3 n = normalize(vN);
  // ambient-cube style: brighter from above, a little rim from the view side
  float up = n.z * 0.5 + 0.5;
  vec3 light = uAmbient.rgb * (0.55 + 0.6 * up);
  if ((flags & 1) != 0) light = vec3(1.0); else light += dynamicLight(vW, n);
  vec3 c = lin * light * uEye.w;
  frag = vec4(c, ((flags & 8) != 0 ? b.a : 1.0) * uTint.a);
}
