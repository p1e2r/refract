#pragma once
// Dynamic lights (env_projectedtexture, light_dynamic, point_spotlight) applied on top of baked lighting.
#include "core/math.h"
#include "formats/bsp.h"
#include <vector>

namespace rf {

struct DynLight {
    Vec3 pos;
    Vec3 color;          // linear, already scaled by brightness
    float radius = 256;  // attenuation distance
    Vec3 dir{1, 0, 0};   // spot direction
    float cosOuter = -2; // < -1 = omni
    float cosInner = -2;
    bool on = true;
    int entity = -1;     // source entity index in the BSP (so gameplay can toggle it)
};

constexpr int kMaxDynLights = 8;

// GLSL helper shared by world + model shaders. Expects vW (world pos) and a normal.
inline const char* dynLightGLSL() {
    return R"(
uniform int uNumLights;
uniform vec4 uLightPos[8];    // xyz, radius
uniform vec4 uLightColor[8];  // rgb, unused
uniform vec4 uLightDir[8];    // xyz dir, cos outer
uniform float uLightInner[8];
vec3 dynamicLight(vec3 p, vec3 n) {
  vec3 sum = vec3(0.0);
  for (int i = 0; i < uNumLights; i++) {
    vec3 L = uLightPos[i].xyz - p;
    float d = length(L); L /= max(d, 1e-3);
    float att = clamp(1.0 - d / uLightPos[i].w, 0.0, 1.0); att *= att;
    float spot = 1.0;
    if (uLightDir[i].w > -1.5) spot = smoothstep(uLightDir[i].w, uLightInner[i], dot(-L, uLightDir[i].xyz));
    sum += uLightColor[i].rgb * max(dot(n, L), 0.0) * att * spot;
  }
  return sum;
}
)";
}

// Upload up to kMaxDynLights (closest to `eye`) into the bound program.
void uploadDynLights(unsigned program, const std::vector<DynLight>& lights, Vec3 eye);
// Build the light list from BSP entities.
std::vector<DynLight> collectDynLights(const std::vector<BspEntity>& ents);

}
