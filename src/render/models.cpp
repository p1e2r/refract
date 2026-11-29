#include "render/models.h"
#include "core/log.h"
#include "render/lights.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace rf {

void ModelRenderer::init() {
    rhi::VertexLayout L; L.stride = 32; L.count = 3;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F3, 12};
    L.attrs[2] = {2, rhi::AttrFmt::F2, 24};
    static const char* const samplers[8] = {"tBase"};
    prog_ = rhi::dev().createShader("model", "model", L, samplers);
}

void ModelRenderer::clear() {
    for (auto& [k, m] : cache_) {
        rhi::dev().destroyBuffer(m->vbo);
        rhi::dev().destroyBuffer(m->ibo);
    }
    cache_.clear();
}

GpuModel* ModelRenderer::get(Vfs& vfs, MaterialSystem& ms, const std::string& pathIn) {
    std::string path = normalizePath(pathIn);
    auto it = cache_.find(path);
    if (it != cache_.end()) return it->second.get();
    auto gm = std::make_unique<GpuModel>();
    MdlModel mdl; std::string err;
    if (loadMdl(vfs, path, mdl, err) && !mdl.vertices.empty()) {
        std::vector<float> v; v.reserve(mdl.vertices.size() * 8);
        Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
        for (auto& mv : mdl.vertices) {
            v.insert(v.end(), {mv.pos[0], mv.pos[1], mv.pos[2], mv.nrm[0], mv.nrm[1], mv.nrm[2], mv.uv[0], mv.uv[1]});
            mn = vmin(mn, Vec3{mv.pos[0], mv.pos[1], mv.pos[2]}); mx = vmax(mx, Vec3{mv.pos[0], mv.pos[1], mv.pos[2]});
        }
        std::vector<uint32_t> idx;
        for (auto& m : mdl.meshes) {
            if (m.indices.empty()) continue;
            gm->parts.push_back({(int)idx.size(), (int)m.indices.size(), m.material});
            for (uint32_t i : m.indices) idx.push_back(std::min<uint32_t>(i, (uint32_t)mdl.vertices.size() - 1));
        }
        for (auto& name : mdl.materials) gm->mats.push_back(ms.get(name));
        for (auto& fam : mdl.skins) {
            std::vector<Material*> s;
            for (int mi : fam) s.push_back(mi >= 0 && mi < (int)mdl.materials.size() ? gm->mats[mi] : nullptr);
            gm->skins.push_back(s);
        }
        gm->vbo = rhi::dev().createBuffer(rhi::BufferKind::Vertex, v.size() * 4, v.data());
        gm->ibo = rhi::dev().createBuffer(rhi::BufferKind::Index, idx.size() * 4, idx.data());
        gm->mins = mn; gm->maxs = mx; gm->ok = true;
    } else RF_LOG("model: %s: %s", path.c_str(), err.c_str());
    GpuModel* raw = gm.get();
    cache_[path] = std::move(gm);
    return raw;
}

Mat4 sourceTransform(Vec3 o, Vec3 a, float s) {
    // Source: yaw about Z, then pitch about Y, then roll about X
    float sp = std::sin(deg2rad(a.x)), cp = std::cos(deg2rad(a.x));
    float sy = std::sin(deg2rad(a.y)), cy = std::cos(deg2rad(a.y));
    float sr = std::sin(deg2rad(a.z)), cr = std::cos(deg2rad(a.z));
    Vec3 fwd{cp * cy, cp * sy, -sp};
    // columns: X = forward, Y = left, Z = up (yaw Z, pitch Y, roll X)
    Vec3 left{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp};
    Vec3 up{cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    Mat4 m;
    m.at(0,0) = fwd.x * s;  m.at(1,0) = fwd.y * s;  m.at(2,0) = fwd.z * s;
    m.at(0,1) = left.x * s; m.at(1,1) = left.y * s; m.at(2,1) = left.z * s;
    m.at(0,2) = up.x * s;   m.at(1,2) = up.y * s;   m.at(2,2) = up.z * s;
    m.at(0,3) = o.x; m.at(1,3) = o.y; m.at(2,3) = o.z;
    return m;
}

void ModelRenderer::draw(const std::vector<ModelInstance>& list, const Mat4& vp, Vec3 eye, Vec4 clip, bool translucent, MaterialSystem& ms, float exposure,
                         const rhi::RenderState& base) {
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, lights);
    D.setUniforms(0, &pu, sizeof pu);
    rhi::RenderState st = base;
    if (translucent) st.depthWrite = false; else st.blend = rhi::Blend::Off;
    D.setState(st);
    struct { float m[16]; float ambient[4]; float tint[4]; int32_t flags[4]; } u{};
    for (auto& inst : list) {
        GpuModel* g = inst.model;
        if (!g || !g->ok) continue;
        if (dot(Vec3{clip.x, clip.y, clip.z}, inst.center) + inst.radius < clip.w) continue;
        std::memcpy(u.m, inst.xform.m, sizeof u.m);
        u.ambient[0] = inst.ambient.x; u.ambient[1] = inst.ambient.y; u.ambient[2] = inst.ambient.z;
        u.tint[0] = inst.tint.x; u.tint[1] = inst.tint.y; u.tint[2] = inst.tint.z;
        D.setVertexBuffer(g->vbo);
        D.setIndexBuffer(g->ibo);
        const auto& mats = (inst.skin > 0 && inst.skin < (int)g->skins.size()) ? g->skins[inst.skin] : g->mats;
        for (auto& p : g->parts) {
            Material* m = p.material >= 0 && p.material < (int)mats.size() ? mats[p.material] : nullptr;
            if (!m && p.material >= 0 && p.material < (int)g->mats.size()) m = g->mats[p.material];
            bool tr = m && (m->translucent || m->additive);
            if (tr != translucent) continue;
            if (m && m->noDraw) continue;
            if (translucent) { st.blend = m->additive ? rhi::Blend::Additive : rhi::Blend::Alpha; D.setState(st); }
            D.setTexture(0, m && m->base ? m->base : ms.whiteTex());
            u.flags[0] = (m && m->unlit ? 1 : 0) | (m && m->alphaTest ? 4 : 0) | (tr ? 8 : 0);
            u.tint[3] = m ? m->alpha : 1.f;
            D.setUniforms(1, &u, sizeof u);
            D.drawIndexed(p.first, p.count);
        }
    }
}

} // namespace rf
