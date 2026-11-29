#pragma once
#include "formats/bsp.h"
#include "render/materials.h"
#include "formats/bsp_extra.h"
#include <vector>

namespace rf {

struct WorldVertex { float pos[3]; float uv[2]; float lm[2]; float nrm[3]; float alpha; float cube; };

struct DrawBatch { Material* mat; int first, count; bool translucent; Vec3 center; };

class WorldRenderer {
public:
    // Load the map's baked env_cubemaps (from the pakfile) into a cube-map array. Call before build().
    void loadCubemaps(const BspExtra& extra, Vfs& vfs, const std::string& mapName);
    bool build(const Bsp& bsp, MaterialSystem& ms);
    void destroy();
    // clip: world-space plane (n, d) — fragments with dot(n,p) < d are discarded; pass n=0 to disable.
    void draw(const Mat4& viewProj, Vec3 eye, Vec4 clip, bool translucentPass);
    void initShaders();
    float exposure = 1.0f;
    const std::vector<struct DynLight>* lights = nullptr;
    int faceCount() const { return (int)batches_.size(); }
    // average linear lightmap color per BSP face (flat layer); {0,0,0} if unlit / unknown
    Vec3 faceLight(int face) const { return face >= 0 && face < (int)faceLight_.size() ? faceLight_[face] : Vec3{0.5f, 0.5f, 0.5f}; }
private:
    unsigned vao_ = 0, vbo_ = 0, lmTex_[4] = {0, 0, 0, 0}, prog_ = 0;
    int uVP_ = -1, uClip_ = -1, uAlpha_ = -1, uColor_ = -1, uFlags_ = -1, uExposure_ = -1;
    std::vector<DrawBatch> batches_;
    std::vector<Vec3> faceLight_;
    std::vector<Vec3> cubePos_;
    unsigned envTex_ = 0;
    int uEye_ = -1, uEnvTint_ = -1;
    MaterialSystem* ms_ = nullptr;
};

} // namespace rf
