#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { vec4 uColor; vec4 uEnvTint; ivec4 uFlags; };   // uColor.a = alpha
layout(location=0) in vec2 vUV; layout(location=1) in vec2 vLM; layout(location=2) in vec3 vN;
layout(location=3) in float vA; layout(location=4) in vec3 vW; layout(location=5) flat in float vCube;
TEX(0) uniform sampler2D tBase; TEX(1) uniform sampler2D tBase2;
TEX(2) uniform sampler2D tLM; TEX(3) uniform sampler2D tLM1; TEX(4) uniform sampler2D tLM2; TEX(5) uniform sampler2D tLM3;
TEX(6) uniform sampler2D tBump; TEX(7) uniform samplerCubeArray tEnv;
layout(location=0) out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  int flags = uFlags.x;
  vec4 b = texture(tBase, vUV);
  if ((flags & 2) != 0) b = mix(b, texture(tBase2, vUV), clamp(vA, 0.0, 1.0));
  if ((flags & 4) != 0 && b.a < 0.5) discard;
  vec3 lin = pow(b.rgb, vec3(2.2)) * uColor.rgb;
  vec3 light;
  if ((flags & 1) != 0) light = vec3(1.0);
  else if ((flags & 8) != 0) {
    // bumped lightmaps: three lightmaps along a fixed tangent-space basis, weighted by the normal map
    vec3 n = normalize(texture(tBump, vUV).xyz * 2.0 - 1.0);
    const vec3 B0 = vec3(0.81649658, 0.0, 0.57735027);
    const vec3 B1 = vec3(-0.40824829, 0.70710678, 0.57735027);
    const vec3 B2 = vec3(-0.40824829, -0.70710678, 0.57735027);
    vec3 w = vec3(max(dot(n, B0), 0.0), max(dot(n, B1), 0.0), max(dot(n, B2), 0.0));
    w *= w;
    float ws = max(w.x + w.y + w.z, 1e-4);
    light = (texture(tLM1, vLM).rgb * w.x + texture(tLM2, vLM).rgb * w.y + texture(tLM3, vLM).rgb * w.z) / ws;
  } else light = texture(tLM, vLM).rgb;
  if ((flags & 1) == 0) light += dynamicLight(vW, normalize(vN));
  float exposure = uEye.w;
  vec3 c = lin * light * exposure;
  if ((flags & 16) != 0) c += lin * b.a * exposure;   // $selfillum (mask in base alpha)
  if ((flags & 32) != 0 && vCube >= 0.0) {
    vec3 n = normalize(vN);
    vec3 r = reflect(normalize(vW - uEye.xyz), n);
    vec3 env = texture(tEnv, vec4(r.x, r.z, -r.y, vCube)).rgb;     // Source Z-up -> cube space
    float mask = ((flags & 64) != 0) ? b.a : (((flags & 128) != 0) ? texture(tBump, vUV).a : 1.0);
    c += pow(env, vec3(2.2)) * uEnvTint.rgb * mask * exposure;
  }
  frag = vec4(c, b.a * uColor.a);
}
