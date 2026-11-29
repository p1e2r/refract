#include "formats/bsp_tree.h"
#include "core/lzma.h"
#include <cmath>
#include <cstring>

namespace rf {
namespace {
enum { L_PLANES = 1, L_VIS = 4, L_NODES = 5, L_LEAFS = 10, L_LEAFFACES = 16, L_LEAFBRUSHES = 17, L_PAK = 40,
       L_AMB_IDX_HDR = 51, L_AMB_IDX = 52, L_AMB_LIGHT_HDR = 55, L_AMB_LIGHT = 56 };
struct Lump { int64_t ofs = 0, len = 0; const uint8_t* ptr = nullptr; };
template <class T> T rd(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }
}

Vec3 decodeColorRGBExp32(const uint8_t* p) {
    float s = std::ldexp(1.f / 255.f, (int8_t)p[3]);
    return {p[0] * s, p[1] * s, p[2] * s};
}

int BspTree::leafCluster(int leaf) const {
    if (leaf < 0 || leaf >= (int)leaves.size()) return -1;
    return leaves[(size_t)leaf].cluster;
}

int BspTree::pointLeaf(Vec3 p, int headNode) const {
    if (nodes.empty() || headNode < 0 || headNode >= (int)nodes.size()) return -1;
    int n = headNode;
    for (size_t steps = 0; steps <= nodes.size(); steps++) {
        const BspTreeNode& nd = nodes[(size_t)n];
        if (nd.plane < 0 || nd.plane >= (int)planes.size()) return -1;
        const BspTreePlane& pl = planes[(size_t)nd.plane];
        int c = nd.child[(dot(pl.n, p) - pl.d) >= 0.f ? 0 : 1];
        if (c < 0) { int leaf = -1 - c; return leaf < (int)leaves.size() ? leaf : -1; }
        if (c >= (int)nodes.size()) return -1;
        n = c;
    }
    return -1; // cycle
}

static std::vector<uint8_t> decompressRow(const BspTree& t, int cluster, int which) {
    std::vector<uint8_t> row;
    if (t.numClusters <= 0 || cluster < 0 || cluster >= t.numClusters || (size_t)cluster >= t.visOfs.size()) return row;
    size_t rowBytes = ((size_t)t.numClusters + 7) / 8;
    row.assign(rowBytes, 0);
    int64_t pos = t.visOfs[(size_t)cluster][(size_t)which];
    if (pos < 0) return row;
    size_t o = 0, n = t.visData.size();
    while (o < rowBytes && (size_t)pos < n) {
        uint8_t b = t.visData[(size_t)pos++];
        if (b != 0) { row[o++] = b; continue; }
        if ((size_t)pos >= n) break;
        uint8_t cnt = t.visData[(size_t)pos++];
        if (cnt == 0) break; // malformed (would not advance)
        o += cnt; // zeros already present
    }
    return row;
}
std::vector<uint8_t> BspTree::decompressPVS(int c) const { return decompressRow(*this, c, 0); }
std::vector<uint8_t> BspTree::decompressPAS(int c) const { return decompressRow(*this, c, 1); }

bool BspTree::clusterVisible(int from, int to) const {
    if (numClusters <= 0 || visOfs.empty() || from < 0) return true;
    if (to < 0 || to >= numClusters) return false;
    auto row = decompressPVS(from);
    if (row.empty()) return true; // bad from cluster: fail open
    return (row[(size_t)to >> 3] >> (to & 7)) & 1;
}

bool BspTree::ambientCube(Vec3 p, Vec3 out[6]) const {
    int leaf = pointLeaf(p);
    if (leaf < 0 || (size_t)leaf >= leafAmbient.size()) return false;
    auto [count, first] = leafAmbient[(size_t)leaf];
    if (count == 0 || (size_t)first + count > ambientSamples.size()) return false;
    // pick up to 3 nearest
    int best[3] = {-1, -1, -1}; float bd[3] = {1e30f, 1e30f, 1e30f};
    for (int i = 0; i < count; i++) {
        Vec3 d = ambientSamples[(size_t)first + i].pos - p;
        float dist = length(d);
        for (int k = 0; k < 3; k++) {
            if (dist < bd[k]) {
                for (int j = 2; j > k; j--) { bd[j] = bd[j - 1]; best[j] = best[j - 1]; }
                bd[k] = dist; best[k] = i; break;
            }
        }
    }
    float wsum = 0;
    for (int f = 0; f < 6; f++) out[f] = Vec3{0, 0, 0};
    for (int k = 0; k < 3; k++) {
        if (best[k] < 0) break;
        float w = 1.f / (bd[k] + 1.f);
        const BspAmbientSample& s = ambientSamples[(size_t)first + (size_t)best[k]];
        for (int f = 0; f < 6; f++) out[f] += s.cube[f] * w;
        wsum += w;
    }
    for (int f = 0; f < 6; f++) out[f] = out[f] / wsum;
    return true;
}

bool loadBspTree(const Bytes& d, BspTree& b, std::string& err) {
    b = BspTree{};
    if (d.size() < 1036 || std::memcmp(d.data(), "VBSP", 4) != 0) { err = "not a VBSP file"; return false; }
    b.version = rd<int>(d.data() + 4);
    if (b.version < 19 || b.version > 21) { err = "unsupported BSP version " + std::to_string(b.version); return false; }

    // lump_t is normally {ofs,len,ver,fourCC}; some v21 branches use {ver,ofs,len,fourCC}. (Same detection as bsp.cpp.)
    Lump L[64];
    auto parseLumps = [&](bool alt) {
        int bad = 0;
        for (int i = 0; i < 64; i++) {
            const uint8_t* p = d.data() + 8 + i * 16;
            int a = rd<int>(p), c1 = rd<int>(p + 4), c2 = rd<int>(p + 8);
            if (!alt) { L[i].ofs = a; L[i].len = c1; } else { L[i].ofs = c1; L[i].len = c2; }
            L[i].ptr = nullptr;
            if (L[i].len < 0 || L[i].ofs < 0 || (L[i].len > 0 && (size_t)(L[i].ofs + L[i].len) > d.size())) bad++;
            else if (L[i].len > 0 && L[i].ofs < 1036) bad++;
        }
        return bad;
    };
    if (parseLumps(false) > 0 && parseLumps(true) > 0) { err = "corrupt lump directory"; return false; }

    std::vector<Bytes> storage;
    storage.reserve(64);
    for (int i = 0; i < 64; i++) {
        if (L[i].len <= 0) { L[i].len = 0; continue; }
        L[i].ptr = d.data() + L[i].ofs;
        if (L[i].len >= 4 && std::memcmp(L[i].ptr, "LZMA", 4) == 0 && i != L_PAK) {
            Bytes dec;
            if (decompressValveLzma(L[i].ptr, (size_t)L[i].len, dec) && dec.size() <= 0x7FFFFFFF) {
                storage.push_back(std::move(dec));
                L[i].ptr = storage.back().data(); L[i].len = (int64_t)storage.back().size();
                if (L[i].len == 0) L[i].ptr = nullptr;
            } else { L[i].len = 0; L[i].ptr = nullptr; }
        }
    }

    // planes
    {
        const Lump& l = L[L_PLANES];
        size_t n = (size_t)l.len / 20;
        b.planes.resize(n);
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = l.ptr + i * 20;
            b.planes[i].n = {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)};
            b.planes[i].d = rd<float>(p + 12);
        }
    }
    // nodes
    {
        const Lump& l = L[L_NODES];
        size_t n = (size_t)l.len / 32;
        b.nodes.resize(n);
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = l.ptr + i * 32;
            BspTreeNode& o = b.nodes[i];
            o.plane = rd<int>(p); o.child[0] = rd<int>(p + 4); o.child[1] = rd<int>(p + 8);
            for (int k = 0; k < 3; k++) { o.mins[k] = rd<int16_t>(p + 12 + k * 2); o.maxs[k] = rd<int16_t>(p + 18 + k * 2); }
            o.firstFace = rd<uint16_t>(p + 24); o.numFaces = rd<uint16_t>(p + 26); o.area = rd<int16_t>(p + 28);
        }
    }
    // leafs: detect stride (32 for v20/v21, 56 for v19 with embedded ambient cube)
    size_t leafStride = 32;
    {
        const Lump& l = L[L_LEAFS];
        int maxLeafRef = -1;
        for (auto& nd : b.nodes) for (int c : nd.child) if (c < 0) maxLeafRef = std::max(maxLeafRef, -1 - c);
        size_t pref[2] = {b.version <= 19 ? (size_t)56 : (size_t)32, b.version <= 19 ? (size_t)32 : (size_t)56};
        bool found = false;
        for (size_t s : pref) {
            if (l.len % (int64_t)s == 0 && (int64_t)maxLeafRef < l.len / (int64_t)s) { leafStride = s; found = true; break; }
        }
        if (!found && l.len > 0) {
            if (l.len % 32 != 0 && l.len % 56 != 0) { err = "leaf lump size not a multiple of a known stride"; return false; }
            leafStride = (l.len % pref[0] == 0) ? pref[0] : pref[1];
        }
        size_t n = (size_t)l.len / leafStride;
        b.leaves.resize(n);
        b.leafAmbient.assign(n, std::pair<uint32_t, uint32_t>{0, 0});
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = l.ptr + i * leafStride;
            BspTreeLeaf& o = b.leaves[i];
            o.contents = rd<int>(p); o.cluster = rd<int16_t>(p + 4);
            uint16_t af = rd<uint16_t>(p + 6);
            o.area = (int16_t)(af & 0x1FF); o.flags = (int16_t)(af >> 9);
            for (int k = 0; k < 3; k++) { o.mins[k] = rd<int16_t>(p + 8 + k * 2); o.maxs[k] = rd<int16_t>(p + 14 + k * 2); }
            o.firstLeafFace = rd<uint16_t>(p + 20); o.numLeafFaces = rd<uint16_t>(p + 22);
            o.firstLeafBrush = rd<uint16_t>(p + 24); o.numLeafBrushes = rd<uint16_t>(p + 26);
            o.waterDataId = rd<int16_t>(p + 28);
        }
    }
    // leaffaces / leafbrushes
    for (int which = 0; which < 2; which++) {
        const Lump& l = L[which ? L_LEAFBRUSHES : L_LEAFFACES];
        auto& v = which ? b.leafBrushes : b.leafFaces;
        size_t n = (size_t)l.len / 2; v.resize(n);
        for (size_t i = 0; i < n; i++) v[i] = rd<uint16_t>(l.ptr + i * 2);
    }
    // visibility
    {
        const Lump& l = L[L_VIS];
        if (l.len >= 4) {
            int32_t nc = rd<int32_t>(l.ptr);
            if (nc > 0 && (int64_t)nc <= (l.len - 4) / 8) {
                b.numClusters = nc;
                b.visOfs.resize((size_t)nc);
                for (int i = 0; i < nc; i++) {
                    b.visOfs[(size_t)i][0] = rd<int32_t>(l.ptr + 4 + i * 8);
                    b.visOfs[(size_t)i][1] = rd<int32_t>(l.ptr + 8 + i * 8);
                }
                b.visData.assign(l.ptr, l.ptr + l.len);
            }
        }
    }
    // ambient lighting (prefer HDR)
    {
        const Lump& li = L[L_AMB_IDX_HDR].len > 0 ? L[L_AMB_IDX_HDR] : L[L_AMB_IDX];
        const Lump& ls = L[L_AMB_IDX_HDR].len > 0 ? L[L_AMB_LIGHT_HDR] : L[L_AMB_LIGHT];
        size_t ns = (size_t)ls.len / 28;
        for (size_t i = 0; i < ns; i++) {
            const uint8_t* p = ls.ptr + i * 28;
            BspAmbientSample s{};
            for (int f = 0; f < 6; f++) s.cube[f] = decodeColorRGBExp32(p + f * 4);
            // position bytes are placed within the owning leaf's bounds; fixed up below
            s.pos = {(float)p[24], (float)p[25], (float)p[26]};
            b.ambientSamples.push_back(s);
        }
        size_t nl = std::min((size_t)li.len / 4, b.leaves.size());
        for (size_t i = 0; i < nl; i++) {
            uint16_t cnt = rd<uint16_t>(li.ptr + i * 4), first = rd<uint16_t>(li.ptr + i * 4 + 2);
            if ((size_t)first + cnt > ns) continue; // corrupt entry: ignore
            b.leafAmbient[i] = {cnt, first};
        }
        // Position decode: raw bytes were kept in pos; convert once per sample using its first owning leaf.
        std::vector<char> done(ns, 0);
        for (size_t i = 0; i < nl; i++) {
            auto [cnt, first] = b.leafAmbient[i];
            const BspTreeLeaf& lf = b.leaves[i];
            for (uint16_t k = 0; k < cnt; k++) {
                size_t si = (size_t)first + k;
                if (done[si]) continue;
                done[si] = 1;
                Vec3 raw = b.ambientSamples[si].pos;
                for (int a = 0; a < 3; a++)
                    b.ambientSamples[si].pos[a] = lf.mins[a] + raw[a] / 255.f * (float)(lf.maxs[a] - lf.mins[a]);
            }
        }
        // Samples never claimed by any leaf keep raw bytes; harmless since no leaf references them.
        // v19: leaves embed a single cube at the leaf centre; use it when no lump-based samples exist for the leaf.
        if (leafStride == 56 && b.ambientSamples.empty()) {
            const Lump& l = L[L_LEAFS];
            for (size_t i = 0; i < b.leaves.size(); i++) {
                const uint8_t* p = l.ptr + i * 56 + 30; // cube follows waterDataId
                BspAmbientSample s{};
                for (int f = 0; f < 6; f++) s.cube[f] = decodeColorRGBExp32(p + f * 4);
                const BspTreeLeaf& lf = b.leaves[i];
                for (int a = 0; a < 3; a++) s.pos[a] = 0.5f * (lf.mins[a] + lf.maxs[a]);
                b.leafAmbient[i] = {1, (uint32_t)b.ambientSamples.size()};
                b.ambientSamples.push_back(s);
            }
        }
    }
    err.clear();
    return true;
}

} // namespace rf
