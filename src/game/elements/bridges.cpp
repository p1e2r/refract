// Hard light bridges (clean-room, MIT): a prop_wall_projector extends a flat solid plane along its forward axis until
// it hits a wall; when it meets a portal it continues out of the other portal (keeping its surface orientation
// relative to the portal). Solid for the player (Sim::trace hook) and for physics objects (static Jolt boxes).
#include "game/elements/elements.h"
#include "game/game.h"
#include "game/sim.h"
#include <cmath>

namespace rf {

static bool sameSegs(const std::vector<BeamSegment>& a, const std::vector<BeamSegment>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (length(a[i].a - b[i].a) > 0.5f || length(a[i].b - b[i].b) > 0.5f || dot(a[i].up, b[i].up) < 0.999f) return false;
    return true;
}

void Elements::tickBridges(float dt) {
    (void)dt;
    Physics& P = *sim_->phys_;
    for (Bridge& b : bridges_) {
        b.segs.clear();
        if (b.enabled) {
            auto hit = [&](Vec3 s, Vec3 e) { return lineScene(s, e); };
            traceBeam(b.origin, b.f, b.u, bridge::kMaxPortalHops, 16384.f, hit, b.segs);
        }
        if (sameSegs(b.segs, b.bodySegs)) continue;
        for (int h : b.bodies) P.removeBody(h);
        b.bodies.clear();
        for (const BeamSegment& s : b.segs) {
            if (s.length < 1.f) continue;
            Xf x;
            x.ax[0] = s.dir; x.ax[2] = s.up; x.ax[1] = normalize(cross(s.up, s.dir));
            x.o = s.a + s.dir * (s.length * 0.5f) - s.up * (bridge::kThickness * 0.5f);
            int h = P.addStaticBox(x, {s.length * 0.5f, bridge::kHalfWidth, bridge::kThickness * 0.5f});
            if (h >= 0) b.bodies.push_back(h);
        }
        b.bodySegs = b.segs;
        // wake things that were resting on (or under) the old bridge
        for (size_t i = 0; i < sim_->objs_.size(); i++)
            if (sim_->objs_[i].dynamic && sim_->ost_[i].body >= 0) P.wake(sim_->ost_[i].body);
    }
}

} // namespace rf
