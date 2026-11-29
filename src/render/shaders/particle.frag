#include "common.glsl"
#include "pass.glsl"
// SpriteCard-style particle shading into the linear HDR scene target.
// uParams: x = $overbrightfactor, y = $addself, z = material $alpha. uFlags: x = additive, y = blend sheet frames.
UBO(1) uniform Draw { vec4 uParams; ivec4 uFlags; };
layout(location=0) in vec2 vUV0; layout(location=1) in vec2 vUV1; layout(location=2) in vec4 vColor;
layout(location=3) in float vBlend; layout(location=4) in vec3 vW;
TEX(0) uniform sampler2D tBase;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec4 t = texture(tBase, vUV0);
  if (uFlags.y != 0) t = mix(t, texture(tBase, vUV1), vBlend);
  vec3 tex = pow(max(t.rgb, vec3(0.0)), vec3(2.2));
  vec3 c = tex * vColor.rgb * uParams.x;
  float a = clamp(t.a * vColor.a * uParams.z, 0.0, 1.0);
  if (uFlags.x == 0 && uParams.y > 0.0) {
    // additive self-illumination on top of the blended sprite: src*a + K == (src + K/a)*a
    c += tex * uParams.y * vColor.a / max(a, 1.0 / 64.0);
  }
  if (a < 1.0 / 512.0) discard;
  frag = vec4(c * uEye.w, a);
}
