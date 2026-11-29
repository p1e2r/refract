#include "render/sky.h"
#include <cstring>
#include "core/log.h"

namespace rf {

// Face suffixes and their world directions (Source Z-up). Order matches faces_[].
// NOTE: orientation of each face image should be confirmed against real maps.
static const char* kSuffix[6] = {"ft", "bk", "lf", "rt", "up", "dn"};

void SkyRenderer::init() {
    rhi::VertexLayout L; L.stride = 20; L.count = 2;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    static const char* const samplers[8] = {"tBase"};
    prog_ = rhi::dev().createShader("sky", "sky", L, samplers);
    // unit cube faces: center dir, image-right axis, image-up axis
    const Vec3 c[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vec3 r[6] = {{0, -1, 0}, {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, -1, 0}, {0, -1, 0}};
    const Vec3 u[6] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    std::vector<float> v;
    for (int f = 0; f < 6; f++) {
        Vec3 q[4] = {c[f] - r[f] - u[f], c[f] + r[f] - u[f], c[f] + r[f] + u[f], c[f] - r[f] + u[f]};
        float uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
        for (int i : {0, 1, 2, 0, 2, 3}) v.insert(v.end(), {q[i].x * 10, q[i].y * 10, q[i].z * 10, uv[i][0], uv[i][1]});
    }
    vbo_ = rhi::dev().createBuffer(rhi::BufferKind::Vertex, v.size() * 4, v.data());
}

void SkyRenderer::load(MaterialSystem& ms, const std::string& name) {
    for (auto& f : faces_) f = nullptr;
    if (name.empty()) return;
    for (int i = 0; i < 6; i++) {
        Material* m = ms.get("skybox/" + name + "_hdr" + kSuffix[i]);
        if (m->shader.empty()) m = ms.get("skybox/" + name + kSuffix[i]);
        if (m->shader.empty()) { RF_LOG("sky: missing face %s%s", name.c_str(), kSuffix[i]); for (auto& f : faces_) f = nullptr; return; }
        faces_[i] = m;
    }
    RF_LOG("sky: %s", name.c_str());
}

void SkyRenderer::draw(const Mat4& proj, Vec3 f, Vec3 l, Vec3 u, const rhi::RenderState& base) {
    if (!active()) return;
    Mat4 vp = proj * Mat4::view({0, 0, 0}, f, l, u);
    auto& D = rhi::dev();
    D.setShader(prog_);
    D.setUniforms(1, vp.m, sizeof vp.m);
    rhi::RenderState st = base;
    st.depthWrite = false; st.blend = rhi::Blend::Off;
    D.setState(st);
    D.setVertexBuffer(vbo_);
    rhi::SamplerDesc clampS; clampS.clampU = clampS.clampV = true; clampS.aniso = true;
    for (int i = 0; i < 6; i++) {
        D.setTexture(0, faces_[i]->base, &clampS);
        D.draw(i * 6, 6);
    }
}

}
