#pragma once
// info_overlay decals baked into the BSP (signs, floor markings, grime). Clean-room implementation.
#include "formats/bsp_extra.h"
#include "render/materials.h"
#include "render/world.h"

namespace rf {

class OverlayRenderer {
public:
    void init();
    void build(const Bsp& bsp, const BspExtra& extra, MaterialSystem& ms, const WorldRenderer& world);
    void destroy();
    void draw(const Mat4& vp, Vec4 clip, float exposure, const rhi::RenderState& base);
    int count() const { return (int)batches_.size(); }
private:
    struct Batch { Material* mat; int first, count; int order; };
    rhi::Shader* prog_ = nullptr;
    rhi::Buffer* vbo_ = nullptr;
    std::vector<Batch> batches_;
};

} // namespace rf
