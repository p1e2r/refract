// Gel rendering (clean-room, MIT). See paint.h.
#include "render/paint.h"
#include "game/paint/paint.h"
#include "render/world.h"
#include "render/lights.h"
#include "render/materials.h"
#include "core/log.h"
#include "core/vfs.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>

namespace rf {

const PaintLookTable& PaintLookTable::defaults() {
    // Candidate names inside the user's own game files (nothing is bundled). Missing = procedural gel noise.
    static const PaintLookTable t = {{"effects/gel/gel_noise", "paint/paint_noise", "models/props_gameplay/paint_noise", "effects/paint_noise"}};
    return t;
}

namespace {
struct BV { float p[3], uv[2], c[4]; };   // beam.vert layout
}

void PaintRenderer::initShaders() {
    if (surf_) return;
    rhi::VertexLayout L; L.stride = sizeof(WorldVertex); L.count = 6;
    L.attrs[0] = {0, rhi::AttrFmt::F3, (uint16_t)offsetof(WorldVertex, pos)};
    L.attrs[1] = {1, rhi::AttrFmt::F2, (uint16_t)offsetof(WorldVertex, uv)};
    L.attrs[2] = {2, rhi::AttrFmt::F2, (uint16_t)offsetof(WorldVertex, lm)};
    L.attrs[3] = {3, rhi::AttrFmt::F3, (uint16_t)offsetof(WorldVertex, nrm)};
    L.attrs[4] = {4, rhi::AttrFmt::F1, (uint16_t)offsetof(WorldVertex, alpha)};
    L.attrs[5] = {5, rhi::AttrFmt::F1, (uint16_t)offsetof(WorldVertex, cube)};
    static const char* const samplers[8] = {"tPaint", "tLM", "tNoise", "tEnv"};
    surf_ = rhi::dev().createShader("world", "paint", L, samplers);
    rhi::VertexLayout B; B.stride = sizeof(BV); B.count = 3;
    B.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    B.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    B.attrs[2] = {2, rhi::AttrFmt::F4, 20};
    static const char* const none[8] = {};
    blob_ = rhi::dev().createShader("beam", "gelblob", B, none);
}

void PaintRenderer::destroy() {
    auto& D = rhi::dev();
    D.destroyTexture(atlas_); atlas_ = nullptr;
    noise_ = nullptr;
    ranges_.clear(); builtVersion_ = ~0u; aw_ = ah_ = drawn_ = 0;
}

void PaintRenderer::build(const PaintSystem& paint, const WorldRenderer&, const Bsp&, MaterialSystem& ms, Vfs& vfs) {
    destroy();
    ms_ = &ms;
    noiseMaterial.clear();
    if (!paint.enabled()) return;
    initShaders();
    aw_ = paint.atlasW(); ah_ = paint.atlasH();
    rhi::TextureDesc d; d.format = rhi::Format::RGBA8; d.width = aw_; d.height = ah_;
    d.sampler.linear = true; d.sampler.mipmaps = false; d.sampler.clampU = d.sampler.clampV = true;
    const void* p = paint.atlas().data(); size_t sz = paint.atlas().size();
    atlas_ = rhi::dev().createTexture(d, &p, &sz);
    int x, y, w, h; while (const_cast<PaintSystem&>(paint).takeDirty(x, y, w, h)) {}   // the initial upload covers everything
    // optional game noise material
    if (const char* e = std::getenv("REFRACT_GEL_NOISE"); e && *e) noiseMaterial = e;
    else for (const std::string& n : PaintLookTable::defaults().gelNoise) if (vfs.exists("materials/" + n + ".vmt") || vfs.exists("materials/" + n + ".vtf")) { noiseMaterial = n; break; }
    if (!noiseMaterial.empty()) {
        Material* m = ms.get(noiseMaterial);
        if (m && m->base && !m->shader.empty()) noise_ = m->base;
        else noiseMaterial.clear();
    }
    RF_LOG("gel render: paint atlas %dx%d, noise material '%s' (empty = procedural)", aw_, ah_, noiseMaterial.c_str());
}

void PaintRenderer::update(const PaintSystem& cpaint) {
    if (!atlas_) return;
    PaintSystem& paint = const_cast<PaintSystem&>(cpaint);
    int x, y, w, h;
    if (!paint.takeDirty(x, y, w, h)) return;
    x = std::clamp(x, 0, aw_ - 1); y = std::clamp(y, 0, ah_ - 1);
    w = std::min(w, aw_ - x); h = std::min(h, ah_ - y);
    if (w <= 0 || h <= 0) return;
    std::vector<uint8_t> buf((size_t)w * h * 4);
    const std::vector<uint8_t>& src = paint.atlas();
    for (int r = 0; r < h; r++) std::memcpy(&buf[(size_t)r * w * 4], &src[(((size_t)(y + r)) * aw_ + x) * 4], (size_t)w * 4);
    rhi::dev().updateTexture(atlas_, x, y, w, h, buf.data());
}

void PaintRenderer::collect(const PaintSystem& paint, const WorldRenderer& world) {
    ranges_.clear(); drawn_ = 0;
    const auto& fr = world.faceRanges();
    const auto& faces = paint.faces();
    const auto& painted = paint.painted();
    std::vector<std::pair<int, int>> v;
    for (size_t i = 0; i < faces.size(); i++) {
        if (!painted[i]) continue;
        int f = faces[i].face;
        if (f < 0 || f >= (int)fr.size() || fr[f].count <= 0) continue;
        v.push_back({fr[f].first, fr[f].count}); drawn_++;
    }
    std::sort(v.begin(), v.end());
    for (auto& r : v) {
        if (!ranges_.empty() && ranges_.back().first + ranges_.back().second == r.first) ranges_.back().second += r.second;
        else ranges_.push_back(r);
    }
    builtVersion_ = paint.paintVersion();
}

void PaintRenderer::drawSurfaces(const PaintSystem& paint, const WorldRenderer& world, const Mat4& vp, Vec3 eye, Vec4 clip,
                                 const rhi::RenderState& base, const std::vector<DynLight>* lights, float exposure, float time) {
    if (!atlas_ || !surf_ || !world.vertexBuffer()) return;
    // the paint version bumps with every splat; re-collecting the painted-face ranges is cheap
    if (builtVersion_ != paint.paintVersion()) collect(paint, world);
    if (ranges_.empty()) return;
    auto& D = rhi::dev();
    D.setShader(surf_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, lights);
    D.setUniforms(0, &pu, sizeof pu);
    float u[4] = {time, noise_ ? 1.f : 0.f, world.envTex() ? 1.f : 0.f, 0.f};
    D.setUniforms(1, u, sizeof u);
    D.setVertexBuffer(world.vertexBuffer());
    D.setTexture(0, atlas_);
    D.setTexture(1, world.lightmapTex(0) ? world.lightmapTex(0) : D.white());
    D.setTexture(2, noise_ ? noise_ : D.white());
    D.setTexture(3, world.envTex() ? world.envTex() : D.dummyCubeArray());
    rhi::RenderState st = base;
    st.blend = rhi::Blend::Alpha; st.depthWrite = false;
    st.depthBias = true; st.biasSlope = -2; st.biasConst = -2;
    D.setState(st);
    for (auto& r : ranges_) D.draw(r.first, r.second);
    D.setState(base);
}

void PaintRenderer::drawBlobs(const PaintSystem& paint, const Mat4& vp, Vec3 eye, Vec3, Vec3 camLeft, Vec3 camUp, Vec4 clip,
                              const rhi::RenderState& base, float exposure, float) {
    if (!blob_ || paint.blobs().empty()) return;
    std::vector<BV> v;
    v.reserve(paint.blobs().size() * 6);
    for (const PaintBlob& b : paint.blobs()) {
        Vec3 col = paintColor(b.type);
        float r = b.radius * 1.2f;
        Vec3 L = camLeft * r, U = camUp * r;
        auto vert = [&](Vec3 p, float uu, float vv) { return BV{{p.x, p.y, p.z}, {uu, vv}, {col.x, col.y, col.z, 1.f}}; };
        BV a = vert(b.p + L - U, 0, 0), bb = vert(b.p - L - U, 1, 0), c = vert(b.p - L + U, 1, 1), d = vert(b.p + L + U, 0, 1);
        v.push_back(a); v.push_back(bb); v.push_back(c); v.push_back(a); v.push_back(c); v.push_back(d);
    }
    auto& D = rhi::dev();
    D.setShader(blob_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    float dummy[4] = {};
    D.setUniforms(1, dummy, sizeof dummy);
    rhi::RenderState st = base;
    st.blend = rhi::Blend::Alpha; st.depthWrite = false;
    D.setState(st);
    D.drawTransient(v.data(), v.size() * sizeof(BV), (int)v.size());
    D.setState(base);
}

} // namespace rf
