#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include "render/world.h"
#include "core/log.h"
#include "formats/vtf.h"
#include "render/lights.h"
#include <cmath>
#include <map>
#include <cstring>
#include <algorithm>
#include <cstddef>

namespace rf {

void WorldRenderer::initShaders() {
    rhi::VertexLayout L; L.stride = sizeof(WorldVertex); L.count = 6;
    L.attrs[0] = {0, rhi::AttrFmt::F3, (uint16_t)offsetof(WorldVertex, pos)};
    L.attrs[1] = {1, rhi::AttrFmt::F2, (uint16_t)offsetof(WorldVertex, uv)};
    L.attrs[2] = {2, rhi::AttrFmt::F2, (uint16_t)offsetof(WorldVertex, lm)};
    L.attrs[3] = {3, rhi::AttrFmt::F3, (uint16_t)offsetof(WorldVertex, nrm)};
    L.attrs[4] = {4, rhi::AttrFmt::F1, (uint16_t)offsetof(WorldVertex, alpha)};
    L.attrs[5] = {5, rhi::AttrFmt::F1, (uint16_t)offsetof(WorldVertex, cube)};
    static const char* const samplers[8] = {"tBase", "tBase2", "tLM", "tLM1", "tLM2", "tLM3", "tBump", "tEnv"};
    prog_ = rhi::dev().createShader("world", "world", L, samplers);
}

namespace {
struct Atlas {
    int w = 2048, h = 0, x = 0, y = 0, rowH = 0;
    std::vector<float> px[4]; // rgb float: flat + 3 bump directions
    bool alloc(int bw, int bh, int& ox, int& oy) {
        if (bw > w) return false;
        if (x + bw > w) { x = 0; y += rowH; rowH = 0; }
        ox = x; oy = y; x += bw; rowH = std::max(rowH, bh);
        if (y + rowH > h) { int nh = std::max(64, h); while (y + rowH > nh) nh *= 2; for (auto& p : px) p.resize((size_t)w * nh * 3, 0.f); h = nh; }
        return true;
    }
    float* at(int ax, int ay, int layer = 0) { return &px[layer][((size_t)ay * w + ax) * 3]; }
};
inline Vec3 decodeLux(const ColorRGBExp32& c) {
    float s = std::ldexp(1.f, c.e) / 255.f;
    return {c.r * s, c.g * s, c.b * s};
}
}

bool WorldRenderer::build(const Bsp& bsp, MaterialSystem& ms) {
    destroy();
    ms_ = &ms;
    if (!prog_) initShaders();

    // Which faces to draw, and with which offset/rotation (brush entities)
    struct FaceRef { int face; Vec3 org; Vec3 ax[3]; bool rot; int model; };
    std::vector<FaceRef> refs;
    if (!bsp.models.empty())
        for (int i = 0; i < bsp.models[0].numFaces; i++) refs.push_back({bsp.models[0].firstFace + i, {}, {}, false, 0});
    for (auto& e : bsp.entities) {
        std::string mdl = e.get("model");
        if (mdl.size() < 2 || mdl[0] != '*') continue;
        std::string cls = e.get("classname");
        if (cls.rfind("trigger_", 0) == 0 || cls == "func_areaportal" || cls == "func_occluder" || cls == "func_clip_vphysics") continue;
        int mi = std::atoi(mdl.c_str() + 1);
        if (mi <= 0 || mi >= (int)bsp.models.size()) continue;
        // kept in model space; placed every frame via modelTransform (falls back to the spawn origin)
        for (int i = 0; i < bsp.models[mi].numFaces; i++) refs.push_back({bsp.models[mi].firstFace + i, {}, {}, false, mi});
        Vec3 org = e.vec("origin"), ang = e.vec("angles");
        spawnXf_[mi] = Xf::fromAngles(org, ang);
    }

    Atlas atlas;
    faceLight_.assign(bsp.faces.size(), Vec3{0.5f, 0.5f, 0.5f});
    faceLm_.assign(bsp.faces.size(), FaceLm{});
    faceRange_.assign(bsp.faces.size(), FaceRange{});
    struct Pending { int face; const std::vector<WorldVertex>* vec; size_t start, count; };
    std::vector<Pending> pending;   // opaque model-0 faces -> vertex ranges (resolved once the batches are concatenated)
    std::map<std::pair<int, Material*>, std::vector<WorldVertex>> opaque, trans;
    std::map<std::pair<int, Material*>, Vec3> transCenter;
    int skipped = 0;

    // reserve a 4x4 white block at atlas origin for faces without lightmaps (full bright)
    int wx, wy; atlas.alloc(4, 4, wx, wy);
    for (int yy = 0; yy < 4; yy++) for (int xx = 0; xx < 4; xx++) for (int L = 0; L < 4; L++) { float* p = atlas.at(xx, yy, L); p[0] = p[1] = p[2] = 1.f; }

    for (auto& ref : refs) {
        if (ref.face < 0 || ref.face >= (int)bsp.faces.size()) continue;
        const BspFace& f = bsp.faces[ref.face];
        if (f.texinfo < 0 || f.texinfo >= (int)bsp.texinfo.size() || f.numEdges < 3) continue;
        const BspTexInfo& ti = bsp.texinfo[f.texinfo];
        if (ti.flags & (SURF_NODRAW | SURF_SKY | SURF_SKY2D | SURF_TRIGGER | SURF_HINT | SURF_SKIP)) { skipped++; continue; }
        Material* mat = ms.get(bsp.texName(f.texinfo));
        if (mat->noDraw || mat->sky) { skipped++; continue; }
        int tdw = 512, tdh = 512;
        if (ti.texdata >= 0 && ti.texdata < (int)bsp.texdata.size()) { tdw = std::max(1, bsp.texdata[ti.texdata].width); tdh = std::max(1, bsp.texdata[ti.texdata].height); }

        Vec3 n = f.plane < bsp.planes.size() ? bsp.planes[f.plane].n : Vec3{0, 0, 1};
        if (f.side) n = -n;

        // polygon verts
        std::vector<Vec3> poly;
        for (int i = 0; i < f.numEdges; i++) {
            int se = f.firstEdge + i;
            if (se < 0 || se >= (int)bsp.surfedges.size()) break;
            int e = bsp.surfedges[se];
            int ei = std::abs(e);
            if (ei >= (int)bsp.edges.size()) break;
            int vi = e >= 0 ? bsp.edges[ei][0] : bsp.edges[ei][1];
            if (vi >= (int)bsp.verts.size()) break;
            poly.push_back(bsp.verts[vi]);
        }
        if (poly.size() < 3) continue;

        // lightmap
        bool hasLM = f.lightofs >= 0 && f.styles[0] != 255 && !(ti.flags & SURF_NOLIGHT) && !bsp.lighting.empty();
        int lw = f.lmSize[0] + 1, lh = f.lmSize[1] + 1, ax = 0, ay = 0;
        if (hasLM && (lw <= 0 || lh <= 0 || lw > 1024 || lh > 1024)) hasLM = false;
        size_t base = (size_t)std::max(0, f.lightofs) / 4;
        bool bumpLM = (ti.flags & SURF_BUMPLIGHT) != 0;
        size_t need = (size_t)lw * lh * (bumpLM ? 4 : 1);
        if (hasLM && base + need > bsp.lighting.size()) { bumpLM = false; need = (size_t)lw * lh; }
        if (hasLM && base + need > bsp.lighting.size()) hasLM = false;
        if (hasLM && atlas.alloc(lw + 2, lh + 2, ax, ay)) {
            for (int L = 0; L < 4; L++) {
                size_t lb = base + (bumpLM ? (size_t)L * lw * lh : 0);
                for (int y = -1; y <= lh; y++) for (int x = -1; x <= lw; x++) {
                    int sx = std::clamp(x, 0, lw - 1), sy = std::clamp(y, 0, lh - 1);
                    Vec3 c = decodeLux(bsp.lighting[lb + (size_t)sy * lw + sx]);
                    float* p = atlas.at(ax + 1 + x, ay + 1 + y, L);
                    p[0] = c.x; p[1] = c.y; p[2] = c.z;
                }
            }
            Vec3 avg{};
            for (int k = 0; k < lw * lh; k++) avg += decodeLux(bsp.lighting[base + k]);
            faceLight_[ref.face] = avg / (float)(lw * lh);
            faceLm_[ref.face] = FaceLm{ax + 1, ay + 1, lw, lh, bumpLM};
        } else hasLM = false;

        float faceCube = -1.f;
        if (!cubePos_.empty() && mat->hasEnvmap) {
            Vec3 c{}; for (auto& p : poly) c += p; c = c / (float)poly.size();
            float bd = 1e30f;
            for (size_t k = 0; k < cubePos_.size(); k++) { float d = length(cubePos_[k] - (c + ref.org)); if (d < bd) { bd = d; faceCube = (float)k; } }
        }
        auto xform = [&](Vec3 p) {
            if (ref.rot) p = ref.ax[0] * p.x + ref.ax[1] * p.y + ref.ax[2] * p.z;
            return p + ref.org;
        };
        Vec3 nn = ref.rot ? normalize(ref.ax[0] * n.x + ref.ax[1] * n.y + ref.ax[2] * n.z) : n;
        auto mkv = [&](Vec3 p /*local, undisplaced for LM*/, Vec3 disp, float alpha) {
            WorldVertex v{};
            Vec3 w = xform(disp);
            v.pos[0] = w.x; v.pos[1] = w.y; v.pos[2] = w.z;
            v.uv[0] = (dot(disp, {ti.tv[0][0], ti.tv[0][1], ti.tv[0][2]}) + ti.tv[0][3]) / tdw;
            v.uv[1] = (dot(disp, {ti.tv[1][0], ti.tv[1][1], ti.tv[1][2]}) + ti.tv[1][3]) / tdh;
            if (hasLM) {
                float s = dot(p, {ti.lv[0][0], ti.lv[0][1], ti.lv[0][2]}) + ti.lv[0][3] - f.lmMins[0];
                float t = dot(p, {ti.lv[1][0], ti.lv[1][1], ti.lv[1][2]}) + ti.lv[1][3] - f.lmMins[1];
                s = std::clamp(s, 0.f, (float)f.lmSize[0]); t = std::clamp(t, 0.f, (float)f.lmSize[1]);
                v.lm[0] = (ax + 1 + s + 0.5f) / atlas.w;
                v.lm[1] = (ay + 1 + t + 0.5f);   // divide by final height later
            } else { v.lm[0] = 2.f / atlas.w; v.lm[1] = 2.f; }
            v.nrm[0] = nn.x; v.nrm[1] = nn.y; v.nrm[2] = nn.z;
            v.alpha = alpha;
            v.cube = faceCube;
            return v;
        };

        bool tr = mat->translucent || mat->water || mat->additive;
        auto key = std::make_pair(ref.model, mat);
        auto& out = tr ? trans[key] : opaque[key];
        if (tr) { Vec3 c{}; for (auto& p : poly) c += xform(p); transCenter[key] = c / (float)poly.size(); }
        const size_t startSize = out.size();

        if (f.dispinfo >= 0 && f.dispinfo < (int)bsp.disps.size() && poly.size() == 4) {
            const BspDispInfo& di = bsp.disps[f.dispinfo];
            int best = 0; float bd = 1e30f;
            for (int i = 0; i < 4; i++) { float d = length(poly[i] - di.start); if (d < bd) { bd = d; best = i; } }
            Vec3 c[4]; for (int i = 0; i < 4; i++) c[i] = poly[(best + i) % 4];
            int ns = (1 << di.power) + 1;
            if (di.power < 1 || di.power > 4 || di.vertStart < 0 || di.vertStart + ns * ns > (int)bsp.dispVerts.size()) continue;
            std::vector<WorldVertex> grid(ns * ns);
            for (int y = 0; y < ns; y++) {
                float ty = (float)y / (ns - 1);
                Vec3 le = lerp(c[0], c[1], ty), re = lerp(c[3], c[2], ty);
                for (int x = 0; x < ns; x++) {
                    float tx = (float)x / (ns - 1);
                    Vec3 bp = lerp(le, re, tx);
                    const BspDispVert& dv = bsp.dispVerts[di.vertStart + y * ns + x];
                    Vec3 dp = bp + dv.v * dv.dist;
                    grid[y * ns + x] = mkv(bp, dp, dv.alpha / 255.f);
                }
            }
            // per-vertex normals from the grid
            for (int y = 0; y < ns; y++) for (int x = 0; x < ns; x++) {
                auto P = [&](int xx, int yy) { xx = std::clamp(xx, 0, ns - 1); yy = std::clamp(yy, 0, ns - 1);
                    auto& g = grid[yy * ns + xx]; return Vec3{g.pos[0], g.pos[1], g.pos[2]}; };
                Vec3 dn = normalize(cross(P(x + 1, y) - P(x - 1, y), P(x, y + 1) - P(x, y - 1)));
                if (dot(dn, nn) < 0) dn = -dn;
                grid[y * ns + x].nrm[0] = dn.x; grid[y * ns + x].nrm[1] = dn.y; grid[y * ns + x].nrm[2] = dn.z;
            }
            for (int y = 0; y < ns - 1; y++) for (int x = 0; x < ns - 1; x++) {
                auto& a = grid[y * ns + x]; auto& b = grid[y * ns + x + 1];
                auto& cc = grid[(y + 1) * ns + x + 1]; auto& d = grid[(y + 1) * ns + x];
                out.push_back(a); out.push_back(b); out.push_back(cc);
                out.push_back(a); out.push_back(cc); out.push_back(d);
            }
        } else {
            std::vector<WorldVertex> pv;
            for (auto& p : poly) pv.push_back(mkv(p, p, 0));
            for (size_t i = 1; i + 1 < pv.size(); i++) { out.push_back(pv[0]); out.push_back(pv[i]); out.push_back(pv[i + 1]); }
        }
        if (!tr && ref.model == 0 && out.size() > startSize) pending.push_back({ref.face, &out, startSize, out.size() - startSize});
    }

    // finalize lightmap V coordinates
    std::vector<WorldVertex> all;
    std::map<const std::vector<WorldVertex>*, size_t> vecBase;
    auto emit = [&](auto& m, bool tr) {
        for (auto& [key, vs] : m) {
            vecBase[&vs] = all.size();
            DrawBatch b{key.second, (int)all.size(), (int)vs.size(), tr, tr ? transCenter[key] : Vec3{}, key.first};
            for (auto v : vs) { v.lm[1] /= atlas.h; all.push_back(v); }
            batches_.push_back(b);
        }
    };
    emit(opaque, false);
    emit(trans, true);
    for (const Pending& pd : pending) faceRange_[pd.face] = FaceRange{(int)(vecBase[pd.vec] + pd.start), (int)pd.count};

    auto& D = rhi::dev();
    if (!all.empty()) vbo_ = D.createBuffer(rhi::BufferKind::Vertex, all.size() * sizeof(WorldVertex), all.data());
    {
        rhi::TextureDesc d; d.format = rhi::Format::RGBA16F; d.width = atlas.w; d.height = atlas.h;
        d.sampler.linear = true; d.sampler.mipmaps = false; d.sampler.clampU = d.sampler.clampV = true;
        std::vector<uint16_t> half((size_t)atlas.w * atlas.h * 4);
        for (int L = 0; L < 4; L++) {
            const float* src = atlas.px[L].data();
            for (size_t i = 0, n = (size_t)atlas.w * atlas.h; i < n; i++) {
                half[i * 4 + 0] = rhi::floatToHalf(src[i * 3 + 0]);
                half[i * 4 + 1] = rhi::floatToHalf(src[i * 3 + 1]);
                half[i * 4 + 2] = rhi::floatToHalf(src[i * 3 + 2]);
                half[i * 4 + 3] = 0x3C00;   // 1.0
            }
            const void* p = half.data(); size_t sz = half.size() * 2;
            lmTex_[L] = D.createTexture(d, &p, &sz);
        }
    }
    lmW_ = atlas.w; lmH_ = atlas.h;
    RF_LOG("world: %zu verts, %zu batches, lightmap atlas %dx%d, %d faces skipped", all.size(), batches_.size(), atlas.w, atlas.h, skipped);
    return true;
}

void WorldRenderer::destroy() {
    auto& D = rhi::dev();
    D.destroyBuffer(vbo_); vbo_ = nullptr;
    for (auto& t : lmTex_) { D.destroyTexture(t); t = nullptr; }
    batches_.clear();
    spawnXf_.clear();
}

void WorldRenderer::draw(const Mat4& vp, Vec3 eye, Vec4 clip, bool translucentPass, const rhi::RenderState& base) {
    if (!vbo_) return;
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, lights);
    D.setUniforms(0, &pu, sizeof pu);
    D.setVertexBuffer(vbo_);
    for (int L = 0; L < 4; L++) D.setTexture(2 + L, lmTex_[L]);
    D.setTexture(7, envTex_ ? envTex_ : D.dummyCubeArray());
    std::vector<const DrawBatch*> list;
    for (auto& b : batches_) if (b.translucent == translucentPass) list.push_back(&b);
    rhi::RenderState st = base;
    if (!translucentPass) std::stable_sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->model < b->model; });
    if (translucentPass) {
        std::sort(list.begin(), list.end(), [&](auto* a, auto* b) { return length(a->center - eye) > length(b->center - eye); });
        st.depthWrite = false;
    } else st.blend = rhi::Blend::Off;
    D.setState(st);
    struct { float color[4]; float envTint[4]; int32_t flags[4]; } u{};
    int curModel = 0;
    for (auto* b : list) {
        Material* m = b->mat;
        if (b->model != curModel) {
            // brush entity: draw in its model space at its current transform
            Xf xf;
            bool visible = true;
            if (b->model == 0) xf = Xf{};
            else if (modelTransform) visible = modelTransform(b->model, xf);
            else { auto it = spawnXf_.find(b->model); if (it != spawnXf_.end()) xf = it->second; }
            if (!visible) continue;
            curModel = b->model;
            Vec3 n{clip.x, clip.y, clip.z};
            Vec3 ln = xf.invRotate(n);
            Vec4 lclip{ln.x, ln.y, ln.z, clip.w - dot(n, xf.o)};
            rhi::PassUniforms mu = makePassUniforms(vp * xf.toMat4(), lclip, xf.invApply(eye), exposure, lights);
            D.setUniforms(0, &mu, sizeof mu);
        }
        if (translucentPass) { st.blend = m->additive ? rhi::Blend::Additive : rhi::Blend::Alpha; D.setState(st); }
        D.setTexture(0, m->base ? m->base : ms_->whiteTex());
        D.setTexture(1, m->base2 ? m->base2 : ms_->whiteTex());
        D.setTexture(6, m->bump ? m->bump : ms_->whiteTex());
        bool env = m->hasEnvmap && envTex_;
        int flags = (m->unlit ? 1 : 0) | (m->blend ? 2 : 0) | (m->alphaTest ? 4 : 0) | (m->bump ? 8 : 0) | (m->selfIllum ? 16 : 0)
                  | (env ? 32 : 0) | (env && m->envMaskInBaseAlpha ? 64 : 0) | (env && m->envMaskInNormalAlpha && m->bump ? 128 : 0);
        u.color[0] = m->color[0]; u.color[1] = m->color[1]; u.color[2] = m->color[2];
        u.color[3] = translucentPass ? m->alpha : 1.f;
        u.envTint[0] = m->envTint[0]; u.envTint[1] = m->envTint[1]; u.envTint[2] = m->envTint[2];
        u.flags[0] = flags;
        D.setUniforms(1, &u, sizeof u);
        D.draw(b->first, b->count);
    }
}

} // namespace rf

namespace rf {
void WorldRenderer::loadCubemaps(const BspExtra& extra, Vfs& vfs, const std::string& mapName) {
    rhi::dev().destroyTexture(envTex_); envTex_ = nullptr;
    cubePos_.clear();
    const int S = 64;   // every cubemap is resampled to SxS so they fit one array texture
    std::vector<uint8_t> all;
    // GL cube faces (+X,-X,+Y,-Y,+Z,-Z in GL space) <- Source faces (rt,lf,bk,ft,up,dn) with GL(x,y,z) = Source(x,z,-y)
    const int srcFace[6] = {0, 1, 4, 5, 3, 2};
    for (const Cubemap& cm : extra.cubemaps) {
        std::string base = "materials/maps/" + mapName + "/c" + std::to_string(cm.origin[0]) + "_" + std::to_string(cm.origin[1]) + "_" + std::to_string(cm.origin[2]);
        auto data = vfs.read(base + ".hdr.vtf");
        if (!data) data = vfs.read(base + ".vtf");
        if (!data) continue;
        std::vector<uint8_t> faces((size_t)S * S * 4 * 6);
        bool ok = true;
        for (int f = 0; f < 6 && ok; f++) {
            auto img = loadVtfFace(data->data(), data->size(), srcFace[f], 4096, true);
            if (!img || img->mips.empty()) { ok = false; break; }
            const TexMip& m = img->mips[0];
            for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) {
                int sx = x * m.width / S, sy = y * m.height / S;
                const uint8_t* sp = &m.data[((size_t)sy * m.width + sx) * 4];
                std::copy(sp, sp + 4, &faces[(((size_t)f * S + y) * S + x) * 4]);
            }
        }
        if (!ok) continue;
        all.insert(all.end(), faces.begin(), faces.end());
        cubePos_.push_back({(float)cm.origin[0], (float)cm.origin[1], (float)cm.origin[2]});
    }
    if (cubePos_.empty()) { RF_LOG("cubemaps: none found (envmaps off)"); return; }
    rhi::TextureDesc d; d.type = rhi::TexType::CubeArray; d.width = d.height = S; d.layers = (int)cubePos_.size() * 6;
    d.sampler.linear = true; d.sampler.mipmaps = false; d.sampler.clampU = d.sampler.clampV = true;
    const void* p = all.data(); size_t sz = all.size();
    envTex_ = rhi::dev().createTexture(d, &p, &sz);
    RF_LOG("cubemaps: %zu loaded", cubePos_.size());
}
}
