// Excursion funnels (clean-room, MIT): a prop_tractor_beam projects a cylinder along its forward axis (through
// portals). Anything inside floats without gravity, is pulled to the axis and carried along it at the beam's linear
// speed (negative force = towards the emitter); at the far end things hover just short of the wall.
// The player is handled by Elements::playerMove (called from Game::move); physics objects here.
#include "game/elements/elements.h"
#include "game/game.h"
#include "game/sim.h"
#include <algorithm>
#include <cmath>

namespace rf {

void Elements::tickFunnels(float dt) {
    (void)dt;
    Sim& S = *sim_;
    Physics& P = *S.phys_;
    for (Funnel& F : funnels_) {
        F.segs.clear();
        if (!F.enabled) continue;
        auto hit = [&](Vec3 s, Vec3 e) { return lineScene(s, e); };
        traceBeam(F.origin, F.f, F.u, funnel::kMaxPortalHops, 16384.f, hit, F.segs);
    }
    std::vector<int> nowIn;
    for (size_t i = 0; i < S.objs_.size(); i++) {
        SimObject& o = S.objs_[i];
        int body = S.ost_[i].body;
        if (!o.dynamic || body < 0 || !o.visible || o.carried) continue;
        Vec3 c = P.center(body);
        bool done = false;
        for (const Funnel& F : funnels_) {
            for (const BeamSegment& s : F.segs) {
                float t = dot(c - s.a, s.dir);
                if (t < 0 || t > s.length) continue;
                Vec3 axisP = s.a + s.dir * t;
                if (length(c - axisP) > F.radius) continue;
                float sgn = F.force >= 0 ? 1.f : -1.f, speed = std::fabs(F.force);
                float toEnd = sgn > 0 ? (s.endsInPortal ? 1e9f : s.length - t) : (s.viaPortal ? 1e9f : t);
                float axial = std::clamp((toEnd - funnel::kEndHold) * 4.f, -speed, speed);
                Vec3 pull = (axisP - c) * funnel::kCentering;
                if (length(pull) > funnel::kMaxCentering) pull = normalize(pull) * funnel::kMaxCentering;
                Vec3 w = P.angularVelocity(body) * 0.9f;   // tumble slowly settles
                P.setVelocity(body, s.dir * (axial * sgn) + pull, w);
                P.setGravityFactor(body, 0);
                P.wake(body);
                nowIn.push_back(o.entity);
                done = true;
                break;
            }
            if (done) break;
        }
    }
    // objects that left every funnel fall again (carried objects keep the carry's zero gravity)
    for (int ent : funnelObjs_) {
        if (std::find(nowIn.begin(), nowIn.end(), ent) != nowIn.end()) continue;
        int i = objIndex(ent);
        if (i < 0 || S.ost_[i].body < 0 || S.objs_[i].carried) continue;
        P.setGravityFactor(S.ost_[i].body, 1);
    }
    funnelObjs_ = nowIn;
}

} // namespace rf
