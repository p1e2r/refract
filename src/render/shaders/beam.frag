// Refract test-element beams. uMode.x: 1 laser ribbon, 2 light bridge, 3 excursion funnel.
// uMode.y = 1: use the game's material texture (tBase), else a procedural look.
// UV conventions: laser u = along (64 units), v = across 0..1; bridge u = across 0..1, v = along (64 units);
// funnel u = around 0..1, v = along (128 units). uParams.x = time (s), uParams.y = funnel scroll direction.
#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { vec4 uTint; ivec4 uMode; vec4 uParams; };
layout(location=0) in vec2 vUV; layout(location=1) in vec4 vColor; layout(location=2) in vec3 vW;
TEX(0) uniform sampler2D tBase;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  float t = uParams.x;
  vec4 c = vec4(0.0);
  if (uMode.x == 1) {
    float x = vUV.y - 0.5;
    float core = exp(-pow(x * 9.0, 2.0)), glow = exp(-pow(x * 3.4, 2.0));
    vec3 col = vColor.rgb * glow * 0.9 + mix(vColor.rgb, vec3(1.0), 0.6) * core * 1.6;
    if (uMode.y == 1) {
      vec4 b = texture(tBase, vec2(vUV.x - t * 0.5, vUV.y));
      col = pow(b.rgb, vec3(2.2)) * vColor.rgb * 2.0 * b.a + mix(vColor.rgb, vec3(1.0), 0.6) * core * 0.8;
    }
    c = vec4(col * uEye.w, 1.0);
  } else if (uMode.x == 2) {
    float edge = max(smoothstep(0.06, 0.0, vUV.x), smoothstep(0.94, 1.0, vUV.x));
    if (uMode.y == 1) {
      vec4 b = texture(tBase, vUV);
      c = vec4(pow(b.rgb, vec3(2.2)) * vColor.rgb, b.a * vColor.a);
      c.rgb += vColor.rgb * edge * 0.6; c.a = max(c.a, edge * 0.7);
    } else {
      // hexagon-ish lattice + a pulse running along the bridge
      vec2 p = vec2(vUV.x * 8.0, vUV.y * 4.0);
      vec2 g = abs(fract(p + vec2(0.5 * floor(mod(p.y, 2.0)), 0.0)) - 0.5);
      float line = smoothstep(0.44, 0.5, max(g.x, g.y));
      float pulse = 0.5 + 0.5 * sin(vUV.y * 1.5 - t * 3.0);
      vec3 col = vColor.rgb * (0.35 + 0.65 * line + 0.15 * pulse) + vec3(0.8, 0.95, 1.0) * edge;
      c = vec4(col, clamp(0.22 + 0.35 * line + 0.7 * edge, 0.0, 0.95) * vColor.a);
    }
    c.rgb *= uEye.w;
  } else {
    float dir = uParams.y;
    if (uMode.y == 1) {
      vec4 b = texture(tBase, vec2(vUV.x * 2.0, vUV.y - t * 0.6 * dir));
      c = vec4(pow(b.rgb, vec3(2.2)) * vColor.rgb * b.a * 0.8, 1.0);
    } else {
      float s1 = fract(vUV.x * 6.0 + vUV.y * 1.2 - t * 0.9 * dir);
      float s2 = fract(vUV.x * 3.0 - vUV.y * 0.7 - t * 0.5 * dir);
      float band = smoothstep(0.0, 0.25, s1) * smoothstep(0.6, 0.3, s1) + 0.5 * smoothstep(0.0, 0.4, s2) * smoothstep(0.8, 0.4, s2);
      c = vec4(vColor.rgb * (0.06 + 0.22 * band), 1.0);
    }
    c.rgb *= uEye.w;
  }
  frag = c;
}
