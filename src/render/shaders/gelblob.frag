// Gel blob sprite (Refract, MIT): a lit sphere impostor. Vertex stage: beam.vert (pos, uv 0..1 across the quad, colour).
#include "common.glsl"
#include "pass.glsl"
layout(location=0) in vec2 vUV; layout(location=1) in vec4 vColor; layout(location=2) in vec3 vW;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec2 p = vUV * 2.0 - 1.0;
  float r2 = dot(p, p);
  if (r2 > 1.0) discard;
  vec3 n = vec3(p, sqrt(1.0 - r2));
  vec3 base = pow(vColor.rgb, vec3(2.2));
  float diff = 0.35 + 0.65 * max(dot(n, normalize(vec3(-0.4, 0.55, 0.7))), 0.0);
  float spec = pow(max(dot(reflect(vec3(0.0, 0.0, -1.0), n), normalize(vec3(-0.4, 0.55, 0.7))), 0.0), 40.0);
  float rim = pow(1.0 - n.z, 3.0);
  vec3 c = base * diff * 1.1 + vec3(1.0) * spec * 0.9 + base * rim * 0.5;
  frag = vec4(c * uEye.w, smoothstep(1.0, 0.82, sqrt(r2)));
}
