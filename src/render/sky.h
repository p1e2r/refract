#pragma once
// 2D skybox from worldspawn "skyname" (materials/skybox/<name>{ft,bk,lf,rt,up,dn}.vmt).
#include "render/materials.h"
#include "core/math.h"
#include <vector>
#include <string>

namespace rf {

class SkyRenderer {
public:
    void init();
    void load(MaterialSystem& ms, const std::string& skyname);   // empty name = no sky
    // Draws at the far plane; call first in each view (depth write off, depth test LEQUAL).
    void draw(const Mat4& proj, Vec3 fwd, Vec3 left, Vec3 up, const rhi::RenderState& base);
    bool active() const { return faces_[0] != nullptr; }
private:
    rhi::Shader* prog_ = nullptr;
    rhi::Buffer* vbo_ = nullptr;
    Material* faces_[6] = {};
};

}
