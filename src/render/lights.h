#pragma once
// Dynamic lights (env_projectedtexture, light_dynamic, point_spotlight) applied on top of baked lighting.
#include "core/math.h"
#include "formats/bsp.h"
#include "render/rhi.h"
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

// Fill the shader "Pass" block's light arrays with up to kMaxDynLights (closest to `eye`); see shaders/pass.glsl.
void fillPassLights(rhi::PassUniforms& pu, const std::vector<DynLight>* lights, Vec3 eye);
// Pass block for a view: view-projection, clip plane, eye, exposure, lights.
rhi::PassUniforms makePassUniforms(const Mat4& vp, Vec4 clip, Vec3 eye, float exposure, const std::vector<DynLight>* lights);
// Build the light list from BSP entities.
std::vector<DynLight> collectDynLights(const std::vector<BspEntity>& ents);

}
