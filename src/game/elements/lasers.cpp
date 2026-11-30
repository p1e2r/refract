// Thermal discouragement beams (clean-room, MIT). Behaviour as observed in the game:
//  * env_portal_laser fires a straight beam out of its muzzle (entity forward) until something solid stops it.
//  * the beam passes through portals (recursively) and through relays, stops at catchers, cubes and walls.
//  * a redirection cube (CubeType 2) hit from any side re-emits the beam out of its lens side (cube forward); while
//    carried the cube faces where the player looks (yaw only), so the player aims the beam.
//  * catchers/relays fire OnPowered / OnUnpowered when the beam starts/stops reaching them.
//  * the beam hurts the player and shoves them sideways out of it.
#include "game/elements/elements.h"
#include "game/game.h"
#include "game/sim.h"
#include <algorithm>
#include <cmath>

namespace rf {

namespace {
constexpr float kCubeHalf = 18.f;

// Squared distance between segments p0-p1 and q0-q1.
float segSegDist2(Vec3 p0, Vec3 p1, Vec3 q0, Vec3 q1, Vec3* onP = nullptr) {
    Vec3 d1 = p1 - p0, d2 = q1 - q0, r = p0 - q0;
    float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
    float s = 0, t = 0;
    if (a < 1e-6f && e < 1e-6f) { s = t = 0; }
    else if (a < 1e-6f) { t = std::clamp(f / e, 0.f, 1.f); }
    else {
        float c = dot(d1, r);
        if (e < 1e-6f) { s = std::clamp(-c / a, 0.f, 1.f); }
        else {
            float b = dot(d1, d2), den = a * e - b * b;
            s = den > 1e-6f ? std::clamp((b * f - c * e) / den, 0.f, 1.f) : 0.f;
            t = (b * s + f) / e;
            if (t < 0) { t = 0; s = std::clamp(-c / a, 0.f, 1.f); }
            else if (t > 1) { t = 1; s = std::clamp((b - c) / a, 0.f, 1.f); }
        }
    }
    Vec3 cp = p0 + d1 * s, cq = q0 + d2 * t;
    if (onP) *onP = cp;
    Vec3 dd = cp - cq;
    return dot(dd, dd);
}

// Ray s->e against an oriented box; returns entry fraction or -1.
float rayObb(Vec3 s, Vec3 e, const Xf& x, Vec3 he) {
    Vec3 ls = x.invApply(s), ld = x.invRotate(e - s);
    float t0 = 0, t1 = 1;
    for (int a = 0; a < 3; a++) {
        if (std::fabs(ld[a]) < 1e-7f) { if (ls[a] < -he[a] || ls[a] > he[a]) return -1; continue; }
        float ta = (-he[a] - ls[a]) / ld[a], tb = (he[a] - ls[a]) / ld[a];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta); t1 = std::min(t1, tb);
        if (t0 > t1) return -1;
    }
    return t0;
}
} // namespace

float Elements::laserHitObjects(const Laser& L, Vec3 s, Vec3 e, int ignoreEnt, int& hitObj, int& hitCatcher) const {
    (void)L;
    Sim& S = *sim_;
    hitObj = -1; hitCatcher = -1;
    const uint32_t mask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE;
    float fr = game_->collision().line(s, e, mask).fraction;
    Trace m = S.trace(s, e, {}, {}, mask | MASK_RF_NOBRIDGE, ignoreEnt);
    if (m.fraction < fr) {
        fr = m.fraction;
        if (m.brush <= -1000) hitObj = -1000 - m.brush;
    }
    // Sim::trace skips the carried object: test it as an oriented box
    if (S.carried_ >= 0 && S.objs_[S.carried_].entity != ignoreEnt && S.ost_[S.carried_].body >= 0) {
        Xf x = S.phys_->transform(S.ost_[S.carried_].body);
        float t = rayObb(s, e, x, {kCubeHalf, kCubeHalf, kCubeHalf});
        if (t >= 0 && t < fr) { fr = t; hitObj = S.carried_; }
    }
    // catchers: the beam is caught when it passes close enough to the lens centre
    Vec3 d = e - s; float dd = dot(d, d);
    if (dd > 1e-6f) {
        for (size_t i = 0; i < targets_.size(); i++) {
            const LaserTarget& t = targets_[i];
            if (t.relay) continue;
            float k = dot(t.center - s, d) / dd;
            if (k < 0 || k > fr) continue;
            if (length(s + d * k - t.center) > t.radius) continue;
            if (dot(d, t.f) > 0) continue;    // coming from behind the catcher
            fr = k; hitCatcher = (int)i; hitObj = -1;
        }
    }
    return fr;
}

void Elements::tickLasers(float dt) {
    Sim& S = *sim_; Game& G = *game_;
    auto reflective = [&](int i) {
        return i >= 0 && S.objs_[i].visible && S.ost_[i].dissolveT < 0 &&
               (S.ost_[i].cubeType == 2 || S.objs_[i].model.find("reflection_cube") != std::string::npos);
    };
    // a carried redirection cube faces the player's view yaw
    if (S.carried_ >= 0 && reflective(S.carried_) && S.ost_[S.carried_].body >= 0) {
        int b = S.ost_[S.carried_].body;
        Xf x = S.phys_->transform(b);
        S.phys_->setTransform(b, Xf::fromAngles(x.o, {0, G.yaw, 0}));
    }
    std::vector<char> powered(targets_.size(), 0);
    const uint32_t mask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE;
    for (Laser& L : lasers_) {
        L.segs.clear(); L.reflectors.clear();
        if (!L.on) continue;
        Vec3 start = L.origin + L.f * 1.f, dir = L.f;
        for (int k = 0; k < 16 && G.collision().line(start, start + dir, mask).startSolid; k++) start += dir * 4.f;
        int ignoreEnt = -1;
        for (int refl = 0; refl <= laser::kMaxReflections; refl++) {
            int lastObj = -1, lastCatcher = -1;
            auto hit = [&](Vec3 s, Vec3 e) { return laserHitObjects(L, s, e, ignoreEnt, lastObj, lastCatcher); };
            traceBeam(start, dir, L.u, laser::kMaxPortalHops, laser::kMaxLength, hit, L.segs);
            if (lastCatcher >= 0) { powered[lastCatcher] = 1; break; }
            if (!reflective(lastObj)) break;
            int ent = S.objs_[lastObj].entity;
            if (std::find(L.reflectors.begin(), L.reflectors.end(), ent) != L.reflectors.end()) break;   // loop
            L.reflectors.push_back(ent);
            Vec3 c, f;
            if (lastObj == S.carried_) {
                c = S.phys_->center(S.ost_[lastObj].body);
                f = normalize(Vec3{std::cos(deg2rad(G.yaw)), std::sin(deg2rad(G.yaw)), 0});
            } else {
                Xf x = S.phys_->transform(S.ost_[lastObj].body);
                c = x.o; f = x.ax[0];
            }
            start = c + f * (kCubeHalf + 0.5f); dir = f;
            ignoreEnt = ent;
        }
    }
    // relays: powered when any beam segment passes through the ring around their vertical axis
    for (size_t i = 0; i < targets_.size(); i++) {
        const LaserTarget& t = targets_[i];
        if (!t.relay) continue;
        Vec3 q0 = t.origin + t.u * laser::kRelayLow, q1 = t.origin + t.u * laser::kRelayHigh;
        for (const Laser& L : lasers_) for (const BeamSegment& s : L.segs)
            if (segSegDist2(s.a, s.b, q0, q1) < t.radius * t.radius) powered[i] = 1;
    }
    for (size_t i = 0; i < targets_.size(); i++) {
        LaserTarget& t = targets_[i];
        bool p = powered[i] != 0;
        int oi = objIndex(t.entity);
        if (oi >= 0) { S.objs_[oi].activated = p; S.objs_[oi].skin = p ? 1 : 0; }
        if (p == t.powered) continue;
        t.powered = p;
        if (Entity* e = S.ents.byId(t.entity)) S.ents.fireOutput(*e, p ? "onpowered" : "onunpowered", nullptr);
    }
    // player damage + shove
    if (G.noclip) return;
    Vec3 mn = G.hullMins(), mx = G.hullMaxs();
    Vec3 p0 = G.origin + Vec3{0, 0, mn.z + 16.f}, p1 = G.origin + Vec3{0, 0, mx.z - 16.f};
    bool hurt = false;
    for (const Laser& L : lasers_) {
        for (const BeamSegment& s : L.segs) {
            Vec3 onBeam;
            float d2 = segSegDist2(s.a, s.b, p0, p1, &onBeam);
            if (d2 > 20.f * 20.f) continue;
            hurt = true;
            Vec3 c = G.origin + (mn + mx) * 0.5f;
            Vec3 away = c - onBeam; away -= s.dir * dot(away, s.dir); away.z = 0;
            if (length(away) < 1e-3f) away = cross(s.dir, Vec3{0, 0, 1});
            away = normalize(away);
            if (dot(G.velocity, away) < laser::kPlayerPush) G.velocity += away * (laser::kPlayerPush - std::max(0.f, dot(G.velocity, away)));
        }
    }
    if (hurt) { playerHealth = std::max(0.f, playerHealth - laser::kPlayerDps * dt); playerLaserHits++; }
    else if (time_ - playerHurtAt > 3.f) playerHealth = std::min(100.f, playerHealth + 10.f * dt);
}

} // namespace rf
