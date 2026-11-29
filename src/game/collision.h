#pragma once
#include "formats/bsp.h"
#include <functional>

namespace rf {

struct Trace {
    float fraction = 1.f;
    Vec3 end;
    Vec3 normal;
    float planeDist = 0;
    bool startSolid = false, allSolid = false;
    int brush = -1;
    int side = -1;         // brush side index that was hit
    int texinfo = -1;
    uint32_t contents = 0;
    int entity = -1;       // Sim entity id when a brush entity / dynamic object was hit (-1 = world)
};

// Brushes the caller wants ignored for this trace (portal holes).
using BrushFilter = std::function<bool(int brushIndex, const Vec3& start, const Vec3& end)>;

class Collision {
public:
    void build(const Bsp& bsp);
    // Sweep an AABB (mins/maxs relative to start/end) through the brushes.
    Trace trace(Vec3 start, Vec3 end, Vec3 mins, Vec3 maxs, uint32_t mask, const BrushFilter& skip = nullptr) const;
    Trace line(Vec3 start, Vec3 end, uint32_t mask, const BrushFilter& skip = nullptr) const { return trace(start, end, {}, {}, mask, skip); }
    // Sweep against an explicit brush list only (brush entities: caller transforms into model space). mask 0 = any contents.
    Trace traceBrushes(const std::vector<int>& brushes, Vec3 start, Vec3 end, Vec3 mins, Vec3 maxs, uint32_t mask) const;
    // When true (default) trace() only considers world (model 0) brushes; brush entities are handled by the Sim.
    bool worldOnly = true;
    const Bsp* bsp = nullptr;
    struct BrushBox { Vec3 mins, maxs; };
    std::vector<BrushBox> boxes;
    // uniform grid broadphase
    Vec3 gmin; float cell = 256.f; int gx = 0, gy = 0, gz = 0;
    std::vector<std::vector<int>> cells;
private:
    void clipBrush(int bi, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, Trace& tr) const;
};

} // namespace rf
