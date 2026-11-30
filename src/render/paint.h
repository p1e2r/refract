#pragma once
// Refract gel rendering (clean-room, MIT): the paint layer on the world's painted faces (samples the paint atlas that
// parallels the lightmap atlas, same UVs), and the gel blobs flying out of info_paint_sprayers.
//
// Surface pass: drawn right after the opaque world in every portal recursion level (same clip plane / stencil state),
// re-using the world's vertex buffer for just the painted faces (WorldRenderer::faceRanges) - the world shader has all
// 8 texture slots in use, so the paint layer is its own alpha-blended pass with the paint atlas bound next to the
// world's lightmap. A glossy coloured layer: bumpy gel normals (procedural noise, or a game texture when the table
// below names one that exists in the user's files), lightmap + dynamic lights, cubemap / procedural reflection.
#include "core/math.h"
#include "render/rhi.h"
#include <string>
#include <vector>

namespace rf {

class PaintSystem;
class WorldRenderer;
class MaterialSystem;
class Vfs;
struct Bsp;
struct DynLight;

// Optional game materials for the gel look (first existing entry is used, else procedural). ONE place to edit; the
// REFRACT_GEL_NOISE environment variable overrides the noise material for experiments.
struct PaintLookTable {
    std::vector<std::string> gelNoise;      // greyscale splat/noise texture ("materials/<name>.vmt" or ".vtf")
    static const PaintLookTable& defaults();
};

class PaintRenderer {
public:
    void build(const PaintSystem& paint, const WorldRenderer& world, const Bsp& bsp, MaterialSystem& ms, Vfs& vfs);
    void destroy();
    // Upload dirty paint texels (call outside a pass, once per frame).
    void update(const PaintSystem& paint);
    void drawSurfaces(const PaintSystem& paint, const WorldRenderer& world, const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base,
                      const std::vector<DynLight>* lights, float exposure, float time);
    void drawBlobs(const PaintSystem& paint, const Mat4& vp, Vec3 eye, Vec3 camFwd, Vec3 camLeft, Vec3 camUp, Vec4 clip,
                   const rhi::RenderState& base, float exposure, float time);
    int drawnFaces() const { return drawn_; }
    std::string noiseMaterial;    // resolved game noise material ("" = procedural)
private:
    void initShaders();
    void collect(const PaintSystem& paint, const WorldRenderer& world);
    rhi::Shader* surf_ = nullptr;
    rhi::Shader* blob_ = nullptr;
    rhi::Texture* atlas_ = nullptr;
    rhi::Texture* noise_ = nullptr;
    MaterialSystem* ms_ = nullptr;
    std::vector<std::pair<int, int>> ranges_;   // merged vertex ranges of painted faces
    uint32_t builtVersion_ = ~0u;
    int aw_ = 0, ah_ = 0, drawn_ = 0;
};

} // namespace rf
