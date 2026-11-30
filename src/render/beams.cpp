// Test-element beam rendering (clean-room, MIT). See beams.h.
#include "render/beams.h"
#include "game/elements/elements.h"
#include "render/lights.h"
#include "core/log.h"
#include <cmath>
#include <cstdlib>
#include <vector>

namespace rf {

namespace {
struct V { float p[3], uv[2], c[4]; };
// Game material names tried in order (looked up in the user's files at runtime; nothing is bundled).
const char* const kLaserMats[] = {"effects/laser1", "effects/redlaser1", "sprites/laserbeam", "sprites/laser"};
const char* const kBridgeMats[] = {"effects/projected_wall", "effects/projected_wall_rail"};
const char* const kFunnelMats[] = {"effects/tractor_beam", "effects/tractor_beam2", "effects/tractor_beam3"};
constexpr float kLaserColor[3] = {1.0f, 0.22f, 0.08f};
constexpr float kBridgeColor[4] = {0.45f, 0.78f, 1.0f, 1.0f};
constexpr float kFunnelBlue[3] = {0.35f, 0.65f, 1.0f}, kFunnelOrange[3] = {1.0f, 0.55f, 0.15f};
constexpr float kLaserHalfWidth = 5.f;

template <size_t N> std::string pick(Vfs& vfs, const char* env, const char* const (&names)[N]) {
    if (const char* e = std::getenv(env); e && *e) return e;
    for (const char* n : names) if (vfs.exists(std::string("materials/") + n + ".vmt")) return n;
    return "";
}
void quad(std::vector<V>& out, const V& a, const V& b, const V& c, const V& d) {
    out.push_back(a); out.push_back(b); out.push_back(c);
    out.push_back(a); out.push_back(c); out.push_back(d);
}
V vert(Vec3 p, float u, float v, const float* c, float a = 1.f) { return {{p.x, p.y, p.z}, {u, v}, {c[0], c[1], c[2], a}}; }
} // namespace

void BeamRenderer::init() {
    rhi::VertexLayout L; L.stride = sizeof(V); L.count = 3;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    L.attrs[2] = {2, rhi::AttrFmt::F4, 20};
    static const char* const samplers[8] = {"tBase"};
    prog_ = rhi::dev().createShader("beam", "beam", L, samplers);
}

void BeamRenderer::resolve(Vfs& vfs) {
    laserMat = pick(vfs, "REFRACT_LASER_MATERIAL", kLaserMats);
    bridgeMat = pick(vfs, "REFRACT_BRIDGE_MATERIAL", kBridgeMats);
    funnelMat = pick(vfs, "REFRACT_FUNNEL_MATERIAL", kFunnelMats);
    RF_LOG("beams: laser '%s' bridge '%s' funnel '%s' (empty = procedural)", laserMat.c_str(), bridgeMat.c_str(), funnelMat.c_str());
}

void BeamRenderer::draw(const Elements& el, MaterialSystem& ms, Vfs& vfs, const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base) {
    if (!prog_) return;
    if (el.lasers().empty() && el.bridges().empty() && el.funnels().empty()) return;
    if (loadId_ != el.loadId()) { loadId_ = el.loadId(); resolve(vfs); }
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, 1.f, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    struct { float tint[4]; int32_t mode[4]; float params[4]; } u{};
    u.tint[0] = u.tint[1] = u.tint[2] = u.tint[3] = 1.f;
    u.params[0] = el.time();
    auto bindMat = [&](const std::string& name) {
        Material* m = name.empty() ? nullptr : ms.get(name);
        bool ok = m && m->base && !m->shader.empty();
        D.setTexture(0, ok ? m->base : D.white());
        u.mode[1] = ok ? 1 : 0;
    };
    std::vector<V> v;
    rhi::RenderState st = base;
    st.depthWrite = false;

    // ---- excursion funnels: additive scrolling cylinder per segment
    for (const Funnel& F : el.funnels()) {
        if (F.segs.empty()) continue;
        v.clear();
        const float* col = F.force >= 0 ? kFunnelBlue : kFunnelOrange;
        float along = 0;
        for (const BeamSegment& s : F.segs) {
            Vec3 side = normalize(cross(s.up, s.dir)), up = normalize(cross(s.dir, side));
            const int N = 24;
            for (int i = 0; i < N; i++) {
                float a0 = (float)i / N * 2 * kPi, a1 = (float)(i + 1) / N * 2 * kPi;
                Vec3 r0 = (side * std::cos(a0) + up * std::sin(a0)) * F.radius, r1 = (side * std::cos(a1) + up * std::sin(a1)) * F.radius;
                float v0 = along / 128.f, v1 = (along + s.length) / 128.f;
                quad(v, vert(s.a + r0, (float)i / N, v0, col), vert(s.a + r1, (float)(i + 1) / N, v0, col),
                     vert(s.b + r1, (float)(i + 1) / N, v1, col), vert(s.b + r0, (float)i / N, v1, col));
            }
            along += s.length;
        }
        u.mode[0] = 3; u.params[1] = F.force >= 0 ? 1.f : -1.f;
        bindMat(funnelMat);
        D.setUniforms(1, &u, sizeof u);
        st.blend = rhi::Blend::Additive;
        D.setState(st);
        D.drawTransient(v.data(), v.size() * sizeof(V), (int)v.size());
    }

    // ---- light bridges: translucent slab (top + bottom faces)
    v.clear();
    for (const Bridge& b : el.bridges()) {
        float along = 0;
        for (const BeamSegment& s : b.segs) {
            Vec3 l = normalize(cross(s.up, s.dir)) * bridge::kHalfWidth;
            float v0 = along / 64.f, v1 = (along + s.length) / 64.f;
            for (float h : {0.15f, -bridge::kThickness}) {
                Vec3 o = s.up * h;
                quad(v, vert(s.a - l + o, 0, v0, kBridgeColor, kBridgeColor[3]), vert(s.a + l + o, 1, v0, kBridgeColor, kBridgeColor[3]),
                     vert(s.b + l + o, 1, v1, kBridgeColor, kBridgeColor[3]), vert(s.b - l + o, 0, v1, kBridgeColor, kBridgeColor[3]));
            }
            along += s.length;
        }
    }
    if (!v.empty()) {
        u.mode[0] = 2; u.params[1] = 0;
        bindMat(bridgeMat);
        D.setUniforms(1, &u, sizeof u);
        st.blend = rhi::Blend::Alpha;
        D.setState(st);
        D.drawTransient(v.data(), v.size() * sizeof(V), (int)v.size());
    }

    // ---- lasers: camera-facing ribbons
    v.clear();
    for (const Laser& L : el.lasers()) {
        float along = 0;
        for (const BeamSegment& s : L.segs) {
            if (s.length < 0.5f) continue;
            Vec3 mid = (s.a + s.b) * 0.5f;
            Vec3 side = cross(s.dir, eye - mid);
            if (length(side) < 1e-4f) side = s.up;
            side = normalize(side) * kLaserHalfWidth;
            float u0 = along / 64.f, u1 = (along + s.length) / 64.f;
            quad(v, vert(s.a - side, u0, 0, kLaserColor), vert(s.a + side, u0, 1, kLaserColor),
                 vert(s.b + side, u1, 1, kLaserColor), vert(s.b - side, u1, 0, kLaserColor));
            along += s.length;
        }
        // impact glow at the end of the beam
        if (!L.segs.empty()) {
            const BeamSegment& s = L.segs.back();
            Vec3 view = normalize(eye - s.b);
            Vec3 r = normalize(cross(view, std::fabs(view.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{1, 0, 0})) * 10.f;
            Vec3 q = normalize(cross(r, view)) * 10.f;
            Vec3 c = s.b + view * 1.f;
            quad(v, vert(c - r - q, 0.5f, 0, kLaserColor), vert(c + r - q, 0.5f, 1, kLaserColor),
                 vert(c + r + q, 0.5f, 1, kLaserColor), vert(c - r + q, 0.5f, 0, kLaserColor));
        }
    }
    if (!v.empty()) {
        u.mode[0] = 1; u.params[1] = 0;
        bindMat(laserMat);
        D.setUniforms(1, &u, sizeof u);
        st.blend = rhi::Blend::Additive;
        D.setState(st);
        D.drawTransient(v.data(), v.size() * sizeof(V), (int)v.size());
    }
    D.setState(base);
}

void BeamRenderer::drawRibbons(const std::vector<Ribbon>& ribbons, MaterialSystem& ms, Vfs& vfs, const Mat4& vp, Vec3 eye, Vec4 clip,
                               const rhi::RenderState& base) {
    if (!prog_ || ribbons.empty()) return;
    if (!ribbonResolved_ && loadId_ < 0) { ribbonResolved_ = true; resolve(vfs); }
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, 1.f, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    struct { float tint[4]; int32_t mode[4]; float params[4]; } u{};
    u.tint[0] = u.tint[1] = u.tint[2] = u.tint[3] = 1.f;
    u.params[0] = 0.f;
    Material* m = laserMat.empty() ? nullptr : ms.get(laserMat);
    bool ok = m && m->base && !m->shader.empty();
    D.setTexture(0, ok ? m->base : D.white());
    u.mode[0] = 1; u.mode[1] = ok ? 1 : 0;
    D.setUniforms(1, &u, sizeof u);
    rhi::RenderState st = base;
    st.depthWrite = false; st.blend = rhi::Blend::Additive;
    D.setState(st);
    std::vector<V> v;
    for (const Ribbon& r : ribbons) {
        Vec3 d = r.b - r.a; float len = length(d);
        if (len < 0.5f) continue;
        d = d / len;
        Vec3 mid = (r.a + r.b) * 0.5f;
        Vec3 side = cross(d, eye - mid);
        if (length(side) < 1e-4f) continue;
        side = normalize(side) * r.halfWidth;
        float c[3] = {r.color[0] * r.alpha, r.color[1] * r.alpha, r.color[2] * r.alpha};
        float u1 = len / 64.f;
        quad(v, vert(r.a - side, 0, 0, c), vert(r.a + side, 0, 1, c), vert(r.b + side, u1, 1, c), vert(r.b - side, u1, 0, c));
    }
    if (!v.empty()) D.drawTransient(v.data(), v.size() * sizeof(V), (int)v.size());
    D.setState(base);
}

} // namespace rf
