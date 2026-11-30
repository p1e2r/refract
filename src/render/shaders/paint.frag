// Gel layer over painted world faces (Refract, MIT). Vertex stage: world.vert. The paint atlas parallels the world
// lightmap atlas, so the lightmap UV addresses it directly. Channels: r repulsion, g propulsion, b conversion.
#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { vec4 uInfo; };   // x = time (s), y = 1 if tNoise is a game texture, z = 1 if cubemaps are loaded
layout(location=0) in vec2 vUV; layout(location=1) in vec2 vLM; layout(location=2) in vec3 vN;
layout(location=3) in float vA; layout(location=4) in vec3 vW; layout(location=5) flat in float vCube;
TEX(0) uniform sampler2D tPaint; TEX(1) uniform sampler2D tLM; TEX(2) uniform sampler2D tNoise; TEX(3) uniform samplerCubeArray tEnv;
layout(location=0) out vec4 frag;

float hash31(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float vnoise(vec3 x) {
  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(hash31(i), hash31(i + vec3(1, 0, 0)), f.x), mix(hash31(i + vec3(0, 1, 0)), hash31(i + vec3(1, 1, 0)), f.x), f.y),
             mix(mix(hash31(i + vec3(0, 0, 1)), hash31(i + vec3(1, 0, 1)), f.x), mix(hash31(i + vec3(0, 1, 1)), hash31(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
// gel surface height (0..1): game noise texture projected along the dominant axis, else procedural fbm
float gelHeight(vec3 p, vec3 n) {
  if (uInfo.y > 0.5) {
    vec3 a = abs(n);
    vec2 uv = a.z > 0.7 ? p.xy : (a.x > 0.7 ? p.yz : p.xz);
    return texture(tNoise, uv / 96.0).r;
  }
  return vnoise(p * 0.16) * 0.55 + vnoise(p * 0.45) * 0.3 + vnoise(p * 1.4) * 0.15;
}
vec3 procEnv(vec3 r) {   // soft studio-ish sky/ground used when the face has no baked cubemap
  float s = smoothstep(-0.25, 0.7, r.z);
  vec3 c = mix(vec3(0.05, 0.055, 0.06), vec3(0.45, 0.5, 0.55), s);
  c += vec3(1.0, 0.97, 0.9) * pow(max(r.z, 0.0), 24.0) * 1.2;   // overhead panel light
  return c;
}
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec3 pc = texture(tPaint, vLM).rgb;
  if (max(pc.r, max(pc.g, pc.b)) < 0.08) discard;
  vec3 N0 = normalize(vN);
  float h = gelHeight(vW, N0);
  // sharpen the (coarse, bilinear) coverage into a ragged blob outline
  vec3 w = smoothstep(vec3(0.40), vec3(0.60), pc + (h - 0.5) * 0.22);
  float a = max(w.r, max(w.g, w.b));
  if (a < 0.02) discard;
  const vec3 cBounce = vec3(0.0, 0.16, 1.0), cSpeed = vec3(1.0, 0.30, 0.0), cPortal = vec3(0.90, 0.92, 0.96);   // linear
  vec3 albedo = (cBounce * w.r + cSpeed * w.g + cPortal * w.b) / max(w.r + w.g + w.b, 1e-3);
  float thick = smoothstep(0.35, 0.9, max(pc.r, max(pc.g, pc.b)));
  // bumpy normal from the height field (screen-space derivative bump mapping)
  float H = (h * 1.6 + thick * 2.5);
  vec3 dpx = dFdx(vW), dpy = dFdy(vW);
  vec3 r1 = cross(dpy, N0), r2 = cross(N0, dpx);
  float det = dot(dpx, r1);
  vec3 grad = sign(det) * (dFdx(H) * r1 + dFdy(H) * r2);
  vec3 N = normalize(abs(det) * N0 - grad);
  vec3 V = normalize(uEye.xyz - vW);
  float exposure = uEye.w;
  vec3 light = texture(tLM, vLM).rgb + dynamicLight(vW, N);
  vec3 R = reflect(-V, N);
  vec3 env = (vCube >= 0.0 && uInfo.z > 0.5) ? pow(texture(tEnv, vec4(R.x, R.z, -R.y, vCube)).rgb, vec3(2.2)) : procEnv(R);
  float fres = 0.05 + 0.95 * pow(1.0 - max(dot(N, V), 0.0), 5.0);
  vec3 spec = env * (0.06 + 0.5 * fres);
  for (int i = 0; i < uMisc.x; i++) {   // highlights from dynamic lights
    vec3 L = uLightPos[i].xyz - vW; float d = length(L); L /= max(d, 1e-3);
    float att = clamp(1.0 - d / uLightPos[i].w, 0.0, 1.0);
    spec += uLightColor[i].rgb * pow(max(dot(reflect(-L, N), V), 0.0), 60.0) * att * att;
  }
  vec3 c = (albedo * (light * 0.9 + 0.22) + spec) * exposure;
  frag = vec4(c, a);
}
