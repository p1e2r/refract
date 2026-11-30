#include "game/collision.h"
#include "core/log.h"
#include <cmath>
#include <algorithm>

namespace rf {

static constexpr float kDistEpsilon = 0.03125f;

void Collision::build(const Bsp& b) {
    bsp = &b;
    boxes.assign(b.brushes.size(), {});
    Vec3 wmin{1e9f, 1e9f, 1e9f}, wmax{-1e9f, -1e9f, -1e9f};
    for (size_t i = 0; i < b.brushes.size(); i++) {
        const BspBrush& br = b.brushes[i];
        Vec3 mn{-1e9f, -1e9f, -1e9f}, mx{1e9f, 1e9f, 1e9f};
        for (int s = 0; s < br.numSides; s++) {
            int si = br.firstSide + s;
            if (si < 0 || si >= (int)b.brushSides.size()) continue;
            const BspPlane& p = b.planes[b.brushSides[si].plane];
            for (int a = 0; a < 3; a++) {
                if (p.n[a] > 0.9999f) mx[a] = std::min(mx[a], p.d);
                else if (p.n[a] < -0.9999f) mn[a] = std::max(mn[a], -p.d);
            }
        }
        // brushes without full axial bevels: fall back to a huge box (rare)
        for (int a = 0; a < 3; a++) { if (mn[a] < -1e8f) mn[a] = -65536; if (mx[a] > 1e8f) mx[a] = 65536; }
        boxes[i] = {mn, mx};
        if (br.contents & MASK_PLAYERSOLID) { wmin = vmin(wmin, mn); wmax = vmax(wmax, mx); }
    }
    if (wmin.x > wmax.x) { wmin = {-1, -1, -1}; wmax = {1, 1, 1}; }
    wmin = vmax(wmin, Vec3{-32768, -32768, -32768}); wmax = vmin(wmax, Vec3{32768, 32768, 32768});
    gmin = wmin;
    gx = std::max(1, (int)std::ceil((wmax.x - wmin.x) / cell));
    gy = std::max(1, (int)std::ceil((wmax.y - wmin.y) / cell));
    gz = std::max(1, (int)std::ceil((wmax.z - wmin.z) / cell));
    while ((size_t)gx * gy * gz > 2000000) { cell *= 2; gx = (gx + 1) / 2; gy = (gy + 1) / 2; gz = (gz + 1) / 2; }
    cells.assign((size_t)gx * gy * gz, {});
    for (size_t i = 0; i < boxes.size(); i++) {
        if (!(b.brushes[i].contents & (MASK_PLAYERSOLID | MASK_PORTALSHOT | 0x20u /*CONTENTS_WATER: gel washing*/))) continue;
        auto& bx = boxes[i];
        int x0 = std::clamp((int)std::floor((bx.mins.x - gmin.x) / cell), 0, gx - 1), x1 = std::clamp((int)std::floor((bx.maxs.x - gmin.x) / cell), 0, gx - 1);
        int y0 = std::clamp((int)std::floor((bx.mins.y - gmin.y) / cell), 0, gy - 1), y1 = std::clamp((int)std::floor((bx.maxs.y - gmin.y) / cell), 0, gy - 1);
        int z0 = std::clamp((int)std::floor((bx.mins.z - gmin.z) / cell), 0, gz - 1), z1 = std::clamp((int)std::floor((bx.maxs.z - gmin.z) / cell), 0, gz - 1);
        for (int z = z0; z <= z1; z++) for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++)
            cells[((size_t)z * gy + y) * gx + x].push_back((int)i);
    }
    RF_LOG("collision: %zu brushes, grid %dx%dx%d cell %.0f", boxes.size(), gx, gy, gz, cell);
}

void Collision::clipBrush(int bi, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, Trace& tr) const {
    const BspBrush& br = bsp->brushes[bi];
    float enterFrac = -1, leaveFrac = 1;
    bool getOut = false, startOut = false;
    int hitSide = -1; const BspPlane* hitPlane = nullptr;
    for (int k = 0; k < br.numSides; k++) {
        int si = br.firstSide + k;
        if (si < 0 || si >= (int)bsp->brushSides.size()) continue;
        const BspBrushSide& side = bsp->brushSides[si];
        const BspPlane& p = bsp->planes[side.plane];
        Vec3 ofs{p.n.x < 0 ? maxs.x : mins.x, p.n.y < 0 ? maxs.y : mins.y, p.n.z < 0 ? maxs.z : mins.z};
        float dist = p.d - dot(ofs, p.n);
        float d1 = dot(s, p.n) - dist, d2 = dot(e, p.n) - dist;
        if (d2 > 0) getOut = true;
        if (d1 > 0) startOut = true;
        if (d1 > 0 && d2 >= d1) return;     // completely in front of this face
        if (d1 <= 0 && d2 <= 0) continue;
        if (d1 > d2) {                       // entering
            float f = (d1 - kDistEpsilon) / (d1 - d2);
            if (f > enterFrac) { enterFrac = f; hitSide = si; hitPlane = &p; }
        } else {                             // leaving
            float f = (d1 + kDistEpsilon) / (d1 - d2);
            if (f < leaveFrac) leaveFrac = f;
        }
    }
    if (!startOut) {
        tr.startSolid = true;
        if (!getOut) { tr.allSolid = true; tr.fraction = 0; tr.brush = bi; tr.contents = br.contents; }
        return;
    }
    if (enterFrac < leaveFrac && enterFrac > -1 && enterFrac < tr.fraction) {
        if (enterFrac < 0) enterFrac = 0;
        tr.fraction = enterFrac;
        tr.normal = hitPlane->n; tr.planeDist = hitPlane->d;
        tr.brush = bi; tr.side = hitSide; tr.texinfo = bsp->brushSides[hitSide].texinfo;
        tr.contents = br.contents;
    }
}

Trace Collision::trace(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask, const BrushFilter& skip) const {
    Trace tr; tr.end = e;
    if (!bsp || cells.empty()) return tr;
    Vec3 bmn = vmin(s, e) + mins - Vec3{1, 1, 1}, bmx = vmax(s, e) + maxs + Vec3{1, 1, 1};
    int x0 = std::clamp((int)std::floor((bmn.x - gmin.x) / cell), 0, gx - 1), x1 = std::clamp((int)std::floor((bmx.x - gmin.x) / cell), 0, gx - 1);
    int y0 = std::clamp((int)std::floor((bmn.y - gmin.y) / cell), 0, gy - 1), y1 = std::clamp((int)std::floor((bmx.y - gmin.y) / cell), 0, gy - 1);
    int z0 = std::clamp((int)std::floor((bmn.z - gmin.z) / cell), 0, gz - 1), z1 = std::clamp((int)std::floor((bmx.z - gmin.z) / cell), 0, gz - 1);
    // dedupe with a small seen-list (traces touch few cells)
    static thread_local std::vector<uint32_t> stamp; static thread_local uint32_t cur = 0;
    if (stamp.size() < boxes.size()) stamp.assign(boxes.size(), 0);
    if (++cur == 0) { std::fill(stamp.begin(), stamp.end(), 0); cur = 1; }
    for (int z = z0; z <= z1; z++) for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        for (int bi : cells[((size_t)z * gy + y) * gx + x]) {
            if (stamp[bi] == cur) continue;
            stamp[bi] = cur;
            if (!(bsp->brushes[bi].contents & mask)) continue;
            if (worldOnly && bi < (int)bsp->brushModel.size() && bsp->brushModel[bi] != 0) continue;
            const auto& bx = boxes[bi];
            if (bx.mins.x > bmx.x || bx.maxs.x < bmn.x || bx.mins.y > bmx.y || bx.maxs.y < bmn.y || bx.mins.z > bmx.z || bx.maxs.z < bmn.z) continue;
            if (skip && skip(bi, s, e)) continue;
            clipBrush(bi, s, e, mins, maxs, tr);
            if (tr.allSolid) { tr.end = s; return tr; }
        }
    }
    tr.end = s + (e - s) * tr.fraction;
    return tr;
}

Trace Collision::traceBrushes(const std::vector<int>& list, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask) const {
    Trace tr; tr.end = e;
    if (!bsp) return tr;
    Vec3 bmn = vmin(s, e) + mins - Vec3{1, 1, 1}, bmx = vmax(s, e) + maxs + Vec3{1, 1, 1};
    for (int bi : list) {
        if (bi < 0 || bi >= (int)boxes.size()) continue;
        if (mask && !(bsp->brushes[bi].contents & mask)) continue;
        const auto& bx = boxes[bi];
        if (bx.mins.x > bmx.x || bx.maxs.x < bmn.x || bx.mins.y > bmx.y || bx.maxs.y < bmn.y || bx.mins.z > bmx.z || bx.maxs.z < bmn.z) continue;
        clipBrush(bi, s, e, mins, maxs, tr);
        if (tr.allSolid) { tr.end = s; return tr; }
    }
    tr.end = s + (e - s) * tr.fraction;
    return tr;
}

} // namespace rf
