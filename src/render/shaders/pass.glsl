// Per-view constants shared by world / model / overlay / portal shaders (see rhi::PassUniforms).
UBO(0) uniform Pass {
  mat4 uVP;
  vec4 uClip;          // world-space plane: fragments with dot(xyz, p) < w are discarded
  vec4 uEye;           // xyz eye, w = exposure
  ivec4 uMisc;         // x = dynamic light count, y = time (ms)
  vec4 uLightPos[8];   // xyz, radius
  vec4 uLightColor[8]; // rgb, w = cos inner
  vec4 uLightDir[8];   // xyz dir, w = cos outer
};
vec3 dynamicLight(vec3 p, vec3 n) {
  vec3 sum = vec3(0.0);
  for (int i = 0; i < uMisc.x; i++) {
    vec3 L = uLightPos[i].xyz - p;
    float d = length(L); L /= max(d, 1e-3);
    float att = clamp(1.0 - d / uLightPos[i].w, 0.0, 1.0); att *= att;
    float spot = 1.0;
    if (uLightDir[i].w > -1.5) spot = smoothstep(uLightDir[i].w, uLightColor[i].w, dot(-L, uLightDir[i].xyz));
    sum += uLightColor[i].rgb * max(dot(n, L), 0.0) * att * spot;
  }
  return sum;
}
