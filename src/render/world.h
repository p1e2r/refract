#pragma once
#include "formats/bsp.h"
#include "render/materials.h"
#include "game/transform.h"
#include <functional>
#include <unordered_map>
#include "formats/bsp_extra.h"
#include <vector>

namespace rf {

struct WorldVertex { float pos[3]; float uv[2]; float lm[2]; float nrm[3]; float alpha; float cube; };

struct DrawBatch { Material* mat; int first, count; bool translucent; Vec3 center; int model = 0; };

class WorldRenderer {
public:
    // Load the map's baked env_cubemaps (from the pakfile) into a cube-map array. Call before build().
    void loadCubemaps(const BspExtra& extra, Vfs& vfs, const std::string& mapName);
    bool build(const Bsp& bsp, MaterialSystem& ms);
    void destroy();
    // clip: world-space plane (n, d) — fragments with dot(n,p) < d are discarded; pass n=0 to disable.
    // base: caller's render state (stencil/depth); blending and depth writes are adjusted per pass.
    void draw(const Mat4& viewProj, Vec3 eye, Vec4 clip, bool translucentPass, const rhi::RenderState& base);
    void initShaders();
    float exposure = 1.0f;
    // Brush entities (doors, platforms, func_brush): their faces are kept in model space and drawn at the transform
    // this returns each frame. Return false to hide the model (disabled func_brush). Unset = drawn at spawn origin.
    std::function<bool(int model, Xf& xf)> modelTransform;
    const std::vector<struct DynLight>* lights = nullptr;
    int faceCount() const { return (int)batches_.size(); }
    // average linear lightmap color per BSP face (flat layer); {0,0,0} if unlit / unknown
    Vec3 faceLight(int face) const { return face >= 0 && face < (int)faceLight_.size() ? faceLight_[face] : Vec3{0.5f, 0.5f, 0.5f}; }
    // ---- paint maps (gels, src/game/paint + src/render/paint.*): the paint atlas parallels the lightmap atlas
    // Lightmap atlas layout per BSP face: atlas texel of luxel (0,0) (x < 0: face has no lightmap), luxel count, bumped.
    // The lightmap UV of luxel coord s (from the face's lmMins) is (x + s + 0.5) / atlasW.
    struct FaceLm { int x = -1, y = -1, w = 0, h = 0; bool bump = false; };
    const std::vector<FaceLm>& faceLightmaps() const { return faceLm_; }
    int lmAtlasW() const { return lmW_; }
    int lmAtlasH() const { return lmH_; }
    rhi::Texture* lightmapTex(int layer) const { return layer >= 0 && layer < 4 ? lmTex_[layer] : nullptr; }
    rhi::Texture* envTex() const { return envTex_; }
    // Vertex range (in vertexBuffer(), same WorldVertex layout) of every opaque worldspawn face (count 0: not drawn).
    struct FaceRange { int first = 0, count = 0; };
    const std::vector<FaceRange>& faceRanges() const { return faceRange_; }
    rhi::Buffer* vertexBuffer() const { return vbo_; }
private:
    std::vector<FaceLm> faceLm_;
    std::vector<FaceRange> faceRange_;
    int lmW_ = 0, lmH_ = 0;
    rhi::Buffer* vbo_ = nullptr;
    rhi::Texture* lmTex_[4] = {};
    rhi::Shader* prog_ = nullptr;
    std::vector<DrawBatch> batches_;
    std::vector<Vec3> faceLight_;
    std::unordered_map<int, Xf> spawnXf_;
    std::vector<Vec3> cubePos_;
    rhi::Texture* envTex_ = nullptr;
    MaterialSystem* ms_ = nullptr;
};

} // namespace rf
