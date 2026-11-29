#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { vec4 uColor; vec4 uParams; };   // uParams.x = rim, y = time
layout(location=0) in vec2 vE; layout(location=1) in vec3 vW;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  if (uParams.x == 0.0) { frag = vec4(pow(uColor.rgb, vec3(2.2)), uColor.a); return; }
  float r = length(vE);
  float ang = atan(vE.y, vE.x);
  float edge = smoothstep(0.80, 0.97, r) * (1.0 - smoothstep(0.995, 1.06, r));
  float swirl = 0.75 + 0.25 * sin(ang * 6.0 + uParams.y * 4.0 + r * 10.0);
  float glow = edge * swirl + 0.35 * smoothstep(0.6, 1.0, r) * (1.0 - smoothstep(1.0, 1.06, r));
  if (glow < 0.01) discard;
  frag = vec4(pow(uColor.rgb, vec3(2.2)) * (0.8 + glow * 2.2), clamp(glow, 0.0, 1.0) * uColor.a);
}
