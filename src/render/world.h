#pragma once
#include "formats/bsp.h"
#include "render/materials.h"
#include <vector>

namespace rf {

struct WorldVertex { float pos[3]; float uv[2]; float lm[2]; float nrm[3]; float alpha; };

struct DrawBatch { Material* mat; int first, count; bool translucent; Vec3 center; };

class WorldRenderer {
public:
    bool build(const Bsp& bsp, MaterialSystem& ms);
    void destroy();
    // clip: world-space plane (n, d) — fragments with dot(n,p) < d are discarded; pass n=0 to disable.
    void draw(const Mat4& viewProj, Vec3 eye, Vec4 clip, bool translucentPass);
    void initShaders();
    float exposure = 1.0f;
    int faceCount() const { return (int)batches_.size(); }
    // average linear lightmap color per BSP face (flat layer); {0,0,0} if unlit / unknown
    Vec3 faceLight(int face) const { return face >= 0 && face < (int)faceLight_.size() ? faceLight_[face] : Vec3{0.5f, 0.5f, 0.5f}; }
private:
    unsigned vao_ = 0, vbo_ = 0, lmTex_[4] = {0, 0, 0, 0}, prog_ = 0;
    int uVP_ = -1, uClip_ = -1, uAlpha_ = -1, uColor_ = -1, uFlags_ = -1, uExposure_ = -1;
    std::vector<DrawBatch> batches_;
    std::vector<Vec3> faceLight_;
    MaterialSystem* ms_ = nullptr;
};

} // namespace rf
