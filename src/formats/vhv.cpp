#include "formats/vhv.h"
#include <cmath>
#include <cstring>

namespace rf {

VhvColor vhvLinearize(const std::array<uint8_t, 4>& c, bool bgra, float gamma, float scale) {
    auto f = [&](uint8_t v) { return std::pow(v / 255.f, gamma) * scale; };
    VhvColor o;
    if (bgra) { o.r = f(c[2]); o.g = f(c[1]); o.b = f(c[0]); }
    else      { o.r = f(c[0]); o.g = f(c[1]); o.b = f(c[2]); }
    o.a = c[3] / 255.f;
    return o;
}

bool loadVhv(const Bytes& d, VhvData& out, std::string& err) {
    out = VhvData{};
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, d.data() + o, 4); return v; };
    if (d.size() < 40) { err = "vhv: file too small"; return false; }
    out.version = (int32_t)u32(0);
    if (out.version != 2) { err = "vhv: unsupported version " + std::to_string(out.version); return false; }
    out.checksum = u32(4); out.vertexFlags = u32(8);
    uint32_t vsize = u32(12);
    out.numVertexes = u32(16);
    int32_t numMeshes = (int32_t)u32(20);
    if (vsize != 4) { err = "vhv: unsupported vertex size"; return false; }
    if (numMeshes < 0 || (uint64_t)numMeshes > (d.size() - 40) / 28) { err = "vhv: bad mesh count"; return false; }
    for (int32_t i = 0; i < numMeshes; i++) {
        size_t h = 40 + (size_t)i * 28;
        int32_t lod = (int32_t)u32(h);
        uint32_t cnt = u32(h + 4), ofs = u32(h + 8);
        if ((uint64_t)ofs > d.size() || (uint64_t)cnt * 4 > d.size() - ofs) { err = "vhv: mesh data out of range"; return false; }
        if (lod != 0) continue;
        VhvMesh m;
        m.colors.resize(cnt);
        if (cnt) std::memcpy(m.colors.data(), d.data() + ofs, (size_t)cnt * 4);
        out.meshes.push_back(std::move(m));
    }
    err.clear();
    return true;
}

} // namespace rf
