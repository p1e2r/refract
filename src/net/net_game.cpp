// Game members for co-op (declared in game/game.h): partner spawn, partner avatar + ping markers, world->screen.
#include "game/game.h"
#include "core/log.h"
#include "render/rhi.h"
#include "render/lights.h"
#include <cmath>

namespace rf {

// info_coop_spawn #player in map order; with fewer than two of them (single-player maps, test maps) the partner
// spawns beside the first start point.
bool Game::coopSpawn(int player, Vec3& o, Vec3& ang) const {
    std::vector<const BspEntity*> coop, starts;
    for (const BspEntity& e : bsp_.entities) {
        const std::string c = e.get("classname");
        if (c == "info_coop_spawn") coop.push_back(&e);
        else if (c == "info_player_start" || c == "info_player_teamspawn") starts.push_back(&e);
    }
    const BspEntity* e = nullptr;
    bool offset = false;
    if ((int)coop.size() > player) e = coop[(size_t)player];
    else if (!coop.empty()) { e = coop[0]; offset = player > 0; }
    else if (!starts.empty()) { e = starts[0]; offset = player > 0; }
    if (!e) return false;
    o = e->vec("origin"); Vec3 a = e->vec("angles"); ang = a;
    if (offset) {
        Vec3 f, l, u; angleVectors(0, a.y, f, l, u);
        // try beside, behind, other side
        const Vec3 tries[] = {-l * 56.f, l * 56.f, -f * 56.f, f * 56.f, -l * 96.f, l * 96.f};
        Vec3 best = o;
        for (const Vec3& d : tries) {
            Vec3 p = o + d + Vec3{0, 0, 2};   // 2 up: a hull resting exactly on the floor reports start-solid
            Trace t = traceHull(p, p);
            if (!t.startSolid && !t.allSolid) { best = p; break; }
        }
        o = best;
    }
    for (int i = 0; i < 32; i++) { if (!traceHull(o, o).startSolid) break; o.z += 2; }
    return true;
}

namespace {
struct FlatMesh {
    std::vector<float> v;
    void tri(Vec3 a, Vec3 b, Vec3 c) {
        for (Vec3 p : {a, b, c}) v.insert(v.end(), {p.x, p.y, p.z, 0.f, 0.f});
    }
    void quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d) { tri(a, b, c); tri(a, c, d); }
};
}

void Game::drawNetOverlays(const Mat4& vp, Vec3 eyeP, Vec4 clip) {
    if (!netAvatar.active && netPings.empty()) return;
    auto& D = rhi::dev();
    auto flat = [&](const FlatMesh& m, Vec3 col, float a, const rhi::RenderState& st) {
        if (m.v.empty() || !portalProg_) return;
        D.setShader(portalProg_);
        rhi::PassUniforms pu = makePassUniforms(vp, clip, Vec3{}, 1.f, nullptr);
        D.setUniforms(0, &pu, sizeof pu);
        float u[8] = {col.x, col.y, col.z, a, 0.f, time_, 0, 0};   // rim = 0: flat colour
        D.setUniforms(1, u, sizeof u);
        D.setState(st);
        D.drawTransient(m.v.data(), m.v.size() * sizeof(float), (int)(m.v.size() / 5));
    };
    const rhi::RenderState base = rs_;

    if (netAvatar.active) {
        const int idx = netAvatar.index == 0 ? 0 : 1;
        // The game's co-op robot models from the user's own files (Atlas / P-body), when they can be loaded.
        static const char* const kRobot[2] = {"models/player/ballbot/ballbot.mdl", "models/player/eggbot/eggbot.mdl"};
        GpuModel* g = models_.get(vfs_, ms_, kRobot[idx]);
        if (g && g->ok) {
            ModelInstance mi;
            mi.model = g;
            mi.xform = sourceTransform(netAvatar.origin, Vec3{0, netAvatar.yaw, 0});
            mi.ambient = sampleLight(netAvatar.origin + Vec3{0, 0, 40});
            mi.center = netAvatar.origin + Vec3{0, 0, 36}; mi.radius = 64;
            if (g->skinnable) { int s = g->findSequence("idle"); poseInstance(mi, s >= 0 ? s : 0, 0.f); }
            std::vector<ModelInstance> one{mi};
            float ex = 1.f;
            models_.draw(one, vp, eyeP, clip, false, ms_, ex, rs_);
            models_.draw(one, vp, eyeP, clip, true, ms_, ex, rs_);
        } else {
            // fallback: capsule (radius 16, standing 72 / crouched 36 tall) + a visor wedge showing where it looks
            const float H = netAvatar.ducked ? 36.f : 72.f, R = 16.f;
            const Vec3 org = netAvatar.origin;
            Vec3 col = portals[idx * 2].color;
            const int SL = 14, ST = 6;
            auto ringPt = [&](int i, float z, float r) {
                float t = (float)i / SL * 2 * kPi;
                return org + Vec3{std::cos(t) * r, std::sin(t) * r, z};
            };
            FlatMesh m[3];
            auto band = [&](FlatMesh& mm, float z0, float r0, float z1, float r1) {
                for (int i = 0; i < SL; i++) mm.quad(ringPt(i, z0, r0), ringPt(i + 1, z0, r0), ringPt(i + 1, z1, r1), ringPt(i, z1, r1));
            };
            // bottom hemisphere, cylinder, top hemisphere (three brightness bands for a cheap shading cue)
            for (int s = 0; s < ST; s++) {
                float a0 = (float)s / ST * (kPi * 0.5f), a1 = (float)(s + 1) / ST * (kPi * 0.5f);
                band(m[0], R - std::sin(a0) * R, std::cos(a0) * R, R - std::sin(a1) * R, std::cos(a1) * R);
                band(m[2], H - R + std::sin(a0) * R, std::cos(a0) * R, H - R + std::sin(a1) * R, std::cos(a1) * R);
            }
            band(m[1], R, R, H - R, R);
            flat(m[0], col * 0.55f, 1.f, base);
            flat(m[1], col * 0.85f, 1.f, base);
            flat(m[2], col * 1.0f, 1.f, base);
            // visor: dark wedge on the facing side, at eye height
            Vec3 f, l, u; angleVectors(0, netAvatar.yaw, f, l, u);
            float ez = H - 10.f;
            FlatMesh v;
            Vec3 c0 = org + Vec3{0, 0, ez} + f * (R - 1.f);
            v.quad(c0 + l * 9.f + u * 5.f, c0 - l * 9.f + u * 5.f, c0 - l * 9.f - u * 4.f, c0 + l * 9.f - u * 4.f);
            rhi::RenderState vs = base; vs.depthBias = true; vs.biasSlope = -2; vs.biasConst = -2;
            flat(v, Vec3{0.03f, 0.04f, 0.05f}, 1.f, vs);
        }
    }

    // ping markers: a translucent pillar + a diamond, the diamond also shows through walls (faint)
    for (const NetPing& p : netPings) {
        if (p.timeLeft <= 0) continue;
        Vec3 col = portals[(p.owner == 0 ? 0 : 2) + 1].color;     // owner's orange/green slot reads well on any wall
        float fade = std::min(1.f, p.timeLeft * 2.f);
        float bob = std::sin(time_ * 4.f) * 3.f;
        Vec3 c = p.pos + Vec3{0, 0, 40.f + bob};
        const float r = 10.f, h = 16.f;
        FlatMesh d;
        Vec3 top = c + Vec3{0, 0, h}, bot = c - Vec3{0, 0, h};
        Vec3 ring[4] = {c + Vec3{r, 0, 0}, c + Vec3{0, r, 0}, c - Vec3{r, 0, 0}, c - Vec3{0, r, 0}};
        for (int i = 0; i < 4; i++) { d.tri(top, ring[i], ring[(i + 1) % 4]); d.tri(bot, ring[(i + 1) % 4], ring[i]); }
        FlatMesh pillar;
        for (int k = 0; k < 2; k++) {
            Vec3 a = k ? Vec3{0, 6, 0} : Vec3{6, 0, 0};
            pillar.quad(p.pos - a, p.pos + a, p.pos + a + Vec3{0, 0, 120}, p.pos - a + Vec3{0, 0, 120});
            pillar.quad(p.pos + a, p.pos - a, p.pos - a + Vec3{0, 0, 120}, p.pos + a + Vec3{0, 0, 120});
        }
        rhi::RenderState st = base; st.blend = rhi::Blend::Alpha; st.depthWrite = false;
        flat(pillar, col, 0.35f * fade, st);
        flat(d, col, 1.f * fade, base);
        rhi::RenderState xr = st; xr.depthTest = false;
        flat(d, col, 0.30f * fade, xr);
    }
    D.setState(base);
}

// Project a world point with the camera used for the last rendered frame. Returns false when behind the camera.
bool Game::project(Vec3 p, int w, int h, float& sx, float& sy) const {
    Vec3 f, l, u; angleVectors(pitch, yaw, f, l, u);
    Mat4 vp = proj_ * Mat4::view(eye() + viewOffset, f, l, u);
    Vec4 c = vp * Vec4{p.x, p.y, p.z, 1.f};
    if (c.w <= 0.01f) return false;
    sx = (c.x / c.w * 0.5f + 0.5f) * (float)w;
    sy = (1.f - (c.y / c.w * 0.5f + 0.5f)) * (float)h;
    return true;
}

} // namespace rf
