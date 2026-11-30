#pragma once
// Hard light bridges: prop_wall_projector (clean-room).
#include "core/math.h"
#include <string>
#include <vector>

namespace rf {

struct BeamSegment;

struct Bridge {
    int entity = 0;
    std::string targetname;
    Vec3 origin, f, l, u;                 // projector frame: bridge extends along f, surface normal u
    bool enabled = true;
    std::vector<BeamSegment> segs;
    std::vector<int> bodies;              // physics static boxes (one per segment) so cubes rest on it
    std::vector<BeamSegment> bodySegs;    // segments the bodies were built for (rebuild on change)
};

namespace bridge {
constexpr float kHalfWidth = 32.f;        // 64 units wide
constexpr float kThickness = 2.f;         // solid slab below the surface plane
constexpr int kMaxPortalHops = 8;
}

} // namespace rf
