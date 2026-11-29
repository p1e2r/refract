#pragma once
// Excursion funnels: prop_tractor_beam (clean-room).
#include "core/math.h"
#include <string>
#include <vector>

namespace rf {

struct BeamSegment;

struct Funnel {
    int entity = 0;
    std::string targetname;
    Vec3 origin, f, l, u;                 // emitter frame: beam along f
    bool enabled = true;
    float force = 250.f;                  // linear speed (in/s); sign = direction (negative pulls back to the emitter)
    float radius = 60.f;
    std::vector<BeamSegment> segs;
};

namespace funnel {
constexpr float kRadius = 60.f;
constexpr float kCentering = 4.f;         // 1/s pull towards the axis
constexpr float kMaxCentering = 160.f;    // in/s
constexpr float kPlayerSteer = 0.35f;     // fraction of wish velocity allowed across the axis
constexpr float kEndHold = 40.f;          // things stop this far before the far end
constexpr int kMaxPortalHops = 8;
}

} // namespace rf
