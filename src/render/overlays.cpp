#include "render/overlays.h"
#include "render/lights.h"
#include "core/log.h"
#include <algorithm>

namespace rf {

void OverlayRenderer::init() {
    rhi::VertexLayout L; L.stride = 32; L.count = 3;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    L.attrs[2] = {2, rhi::AttrFmt::F3, 20};
    static const char* const samplers[8] = {"tBase"};
    prog_ = rhi::dev().createShader("overlay", "overlay", L, samplers);
}

void OverlayRenderer::destroy() {
    rhi::dev().destroyBuffer(vbo_);
    vbo_ = nullptr; batches_.clear();
}

void OverlayRenderer::build(const Bsp& bsp, const BspExtra& extra, MaterialSystem& ms, const WorldRenderer& world) {
    destroy();
    if (!prog_) init();
    struct V { float p[3], uv[2], l[3]; };
    std::vector<std::pair<Material*, std::vector<V>>> groups;
    std::vector<int> orders;
    for (const Overlay& ov : extra.overlays) {
        const std::string& name = bsp.texName(ov.texinfo);
        if (name.empty()) continue;
        Material* m = ms.get(name);
        if (m->noDraw) continue;
        Vec3 n = normalize(ov.basisNormal);
        // The U basis vector is packed into the otherwise-unused z of the first three UV points.
        Vec3 bu = normalize(Vec3{ov.uvPoints[0].z, ov.uvPoints[1].z, ov.uvPoints[2].z});
        if (length(bu) < 0.5f) { bu = std::fabs(n.z) > 0.9f ? Vec3{1, 0, 0} : normalize(cross(Vec3{0, 0, 1}, n)); }
        Vec3 bv = normalize(cross(n, bu));
        Vec3 light{0, 0, 0}; int nf = 0;
        for (int f : ov.faces) if (f >= 0) { light += world.faceLight(f); nf++; }
        light = nf ? light / (float)nf : Vec3{0.6f, 0.6f, 0.6f};
        const float uvs[4][2] = {{ov.u[0], ov.v[0]}, {ov.u[0], ov.v[1]}, {ov.u[1], ov.v[1]}, {ov.u[1], ov.v[0]}};
        V q[4];
        for (int i = 0; i < 4; i++) {
            Vec3 p = ov.origin + bu * ov.uvPoints[i].x + bv * ov.uvPoints[i].y + n * 0.1f;
            q[i] = {{p.x, p.y, p.z}, {uvs[i][0], uvs[i][1]}, {light.x, light.y, light.z}};
        }
        std::vector<V>* dst = nullptr;
        for (auto& g : groups) if (g.first == m) dst = &g.second;
        if (!dst) { groups.push_back({m, {}}); orders.push_back((ov.faceCountAndRenderOrder >> 14) & 3); dst = &groups.back().second; }
        for (int i : {0, 1, 2, 0, 2, 3}) dst->push_back(q[i]);
    }
    std::vector<V> all;
    for (size_t gi = 0; gi < groups.size(); gi++) {
        batches_.push_back({groups[gi].first, (int)all.size(), (int)groups[gi].second.size(), orders[gi]});
        all.insert(all.end(), groups[gi].second.begin(), groups[gi].second.end());
    }
    std::stable_sort(batches_.begin(), batches_.end(), [](auto& a, auto& b) { return a.order < b.order; });
    if (all.empty()) return;
    vbo_ = rhi::dev().createBuffer(rhi::BufferKind::Vertex, all.size() * sizeof(V), all.data());
    RF_LOG("overlays: %zu quads in %zu batches", all.size() / 6, batches_.size());
}

void OverlayRenderer::draw(const Mat4& vp, Vec4 clip, float exposure, const rhi::RenderState& base) {
    if (!vbo_) return;
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, Vec3{}, exposure, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    rhi::RenderState st = base;
    st.blend = rhi::Blend::Alpha; st.depthWrite = false;
    st.depthBias = true; st.biasSlope = -1; st.biasConst = -4;
    D.setState(st);
    D.setVertexBuffer(vbo_);
    struct { float color[4]; int32_t flags[4]; } u{};
    for (auto& b : batches_) {
        D.setTexture(0, b.mat->base);
        u.color[0] = b.mat->color[0]; u.color[1] = b.mat->color[1]; u.color[2] = b.mat->color[2];
        u.flags[0] = b.mat->unlit ? 1 : 0;
        D.setUniforms(1, &u, sizeof u);
        D.draw(b.first, b.count);
    }
}

} // namespace rf
