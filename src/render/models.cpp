#include "render/models.h"
#include "core/log.h"
#include "render/lights.h"
#include <algorithm>
#include <cctype>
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
    rhi::VertexLayout S; S.stride = 64; S.count = 5;
    S.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    S.attrs[1] = {1, rhi::AttrFmt::F3, 12};
    S.attrs[2] = {2, rhi::AttrFmt::F2, 24};
    S.attrs[3] = {3, rhi::AttrFmt::F4, 32};    // bone indices (as floats)
    S.attrs[4] = {4, rhi::AttrFmt::F4, 48};    // weights (3 used)
    skinProg_ = rhi::dev().createShader("model_skin", "model_skin", S, samplers);
}

int GpuModel::bodygroupIndex(const std::string& name) const {
    for (size_t i = 0; i < bodyParts.size(); i++) {
        const std::string& a = bodyParts[i].name;
        if (a.size() == name.size() && std::equal(a.begin(), a.end(), name.begin(), [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); }))
            return (int)i;
    }
    return -1;
}

int GpuModel::withBodygroup(int body, int group, int value) const {
    if (group < 0 || group >= (int)bodyParts.size()) return body;
    const MdlBodyPart& bp = bodyParts[(size_t)group];
    int n = std::max<int>(1, (int)bp.models.size()), b = bp.base > 0 ? bp.base : 1;
    value = std::clamp(value, 0, n - 1);
    int cur = (body < 0 ? 0 : body / b) % n;
    return body + (value - cur) * b;
}

void poseInstance(ModelInstance& inst, int seq, float cycle, const float* poseParams) {
    const GpuModel* g = inst.model;
    if (!g || !g->ok || !g->skinnable || !g->anim || seq < 0 || seq >= (int)g->anim->sequences.size()) { inst.palette.clear(); return; }
    thread_local MdlPose pose;
    thread_local std::vector<Mat34> world;
    poseSequence(*g->anim, seq, cycle, pose, poseParams);
    boneToWorld(g->anim->bones(), pose, world);
    skinningMatrices(g->anim->bones(), world, inst.palette);
}

void ModelRenderer::clear() {
    for (auto& [k, m] : cache_) {
        rhi::dev().destroyBuffer(m->vbo);
        if (m->vboSkin) rhi::dev().destroyBuffer(m->vboSkin);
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
            gm->parts.push_back({(int)idx.size(), (int)m.indices.size(), m.material, m.bodyPart, m.model});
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
        gm->bodyParts = mdl.bodyParts;
        for (auto& bp : gm->bodyParts) if (bp.models.size() > 1) gm->multiBody = true;
        gm->anim = mdl.anim;
        // Skinned vertex stream: only for models whose animation can actually move bones.
        if (mdl.anim && mdl.bones.size() > 1 && mdl.bones.size() <= (size_t)kMaxGpuBones && mdl.anim->hasMotion()) {
            std::vector<float> sv; sv.reserve(mdl.vertices.size() * 16);
            int nb = (int)mdl.bones.size();
            for (auto& mv : mdl.vertices) {
                float b[4] = {0, 0, 0, 0}, w[4] = {0, 0, 0, 0}, sum = 0;
                int n = std::clamp<int>(mv.numBones, 0, 3);
                for (int k = 0; k < n; k++) {
                    if (mv.bone[k] >= nb || !(mv.weight[k] > 0)) continue;
                    b[k] = (float)mv.bone[k]; w[k] = mv.weight[k]; sum += w[k];
                }
                if (sum > 1e-6f) for (int k = 0; k < 3; k++) w[k] /= sum;
                else { b[0] = (float)(mv.bone[0] < nb ? mv.bone[0] : 0); w[0] = 1.f; }
                sv.insert(sv.end(), {mv.pos[0], mv.pos[1], mv.pos[2], mv.nrm[0], mv.nrm[1], mv.nrm[2], mv.uv[0], mv.uv[1],
                                     b[0], b[1], b[2], b[3], w[0], w[1], w[2], w[3]});
            }
            gm->vboSkin = rhi::dev().createBuffer(rhi::BufferKind::Vertex, sv.size() * 4, sv.data());
            gm->skinnable = gm->vboSkin != nullptr;
        }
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
    D.setShader(prog_);   // (skinned instances switch to skinProg_ below, and back)
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, lights);
    D.setUniforms(0, &pu, sizeof pu);
    rhi::RenderState st = base;
    if (translucent) st.depthWrite = false; else st.blend = rhi::Blend::Off;
    D.setState(st);
    // Draw block: the skinned shader's block is the static one followed by the bone palette; the static draws send
    // only the header (sizeof(Hdr) bytes), skinned draws always send the whole block.
    struct Hdr { float m[16]; float ambient[4]; float tint[4]; int32_t flags[4]; };
    struct SkinU : Hdr { float bones[kMaxGpuBones * 12]; };
    static_assert(sizeof(SkinU) == sizeof(Hdr) + 6144, "palette block must match model_skin.vert");
    Hdr u{};
    SkinU su{};
    rhi::Shader* curProg = prog_;
    for (auto& inst : list) {
        GpuModel* g = inst.model;
        if (!g || !g->ok) continue;
        if (dot(Vec3{clip.x, clip.y, clip.z}, inst.center) + inst.radius < clip.w) continue;
        bool skinned = g->skinnable && inst.palette.size() >= g->anim->bones().size() * 12 && !inst.palette.empty();
        Hdr& h = skinned ? static_cast<Hdr&>(su) : u;
        std::memcpy(h.m, inst.xform.m, sizeof h.m);
        h.ambient[0] = inst.ambient.x; h.ambient[1] = inst.ambient.y; h.ambient[2] = inst.ambient.z;
        h.tint[0] = inst.tint.x; h.tint[1] = inst.tint.y; h.tint[2] = inst.tint.z;
        rhi::Shader* want = skinned ? skinProg_ : prog_;
        if (want != curProg) { D.setShader(want); curProg = want; }
        if (skinned) std::memcpy(su.bones, inst.palette.data(), std::min(inst.palette.size(), (size_t)kMaxGpuBones * 12) * 4);
        D.setVertexBuffer(skinned ? g->vboSkin : g->vbo);
        D.setIndexBuffer(g->ibo);
        const auto& mats = (inst.skin > 0 && inst.skin < (int)g->skins.size()) ? g->skins[inst.skin] : g->mats;
        for (auto& p : g->parts) {
            Material* m = p.material >= 0 && p.material < (int)mats.size() ? mats[p.material] : nullptr;
            if (!m && p.material >= 0 && p.material < (int)g->mats.size()) m = g->mats[p.material];
            bool tr = m && (m->translucent || m->additive);
            if (tr != translucent) continue;
            if (m && m->noDraw) continue;
            if (g->multiBody && !g->partVisible(inst.body, p)) continue;
            if (translucent) { st.blend = m->additive ? rhi::Blend::Additive : rhi::Blend::Alpha; D.setState(st); }
            D.setTexture(0, m && m->base ? m->base : ms.whiteTex());
            h.flags[0] = (m && m->unlit ? 1 : 0) | (m && m->alphaTest ? 4 : 0) | (tr ? 8 : 0);
            h.tint[3] = m ? m->alpha : 1.f;
            if (skinned) D.setUniforms(1, &su, sizeof su); else D.setUniforms(1, &u, sizeof u);
            D.drawIndexed(p.first, p.count);
        }
    }
}

} // namespace rf
