#pragma once
// Renders Portal 2 test elements (clean-room, MIT): laser beams as camera-facing ribbons, hard light bridges as
// translucent slabs, excursion funnels as scrolling cylinders. Uses the game's own materials from the user's files
// when present (candidate names below, overridable with REFRACT_LASER_MATERIAL / REFRACT_BRIDGE_MATERIAL /
// REFRACT_FUNNEL_MATERIAL), otherwise a procedural look. Drawn inside every portal view (clip plane honoured).
#include "core/math.h"
#include "core/vfs.h"
#include "render/materials.h"
#include "render/rhi.h"
#include <string>
#include <vector>

namespace rf {

class Elements;

class BeamRenderer {
public:
    void init();
    void draw(const Elements& el, MaterialSystem& ms, Vfs& vfs, const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base);
    // Extra camera-facing laser-look ribbons (turret laser sights and bullet tracers, src/game/turrets).
    struct Ribbon { Vec3 a, b; float color[3]; float halfWidth; float alpha; };
    void drawRibbons(const std::vector<Ribbon>& ribbons, MaterialSystem& ms, Vfs& vfs, const Mat4& vp, Vec3 eye, Vec4 clip,
                     const rhi::RenderState& base);
    // resolved material names ("" = procedural), valid after the first draw of a map
    std::string laserMat, bridgeMat, funnelMat;
private:
    void resolve(Vfs& vfs);
    rhi::Shader* prog_ = nullptr;
    int loadId_ = -1;
    bool ribbonResolved_ = false;
};

} // namespace rf
