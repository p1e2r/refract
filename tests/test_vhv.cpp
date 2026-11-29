// Tests for the .vhv loader and MdlMesh::vtxToVertex / MdlModel::checksum.
// Build (from repo root):
//   g++ -std=c++20 -O1 -fsanitize=address,undefined -Isrc -I/home/claude/refract/build/_deps/miniz-src -I/home/claude/refract/build/_deps/miniz-build \
//     tests/test_vhv.cpp src/formats/vhv.cpp src/formats/mdl.cpp src/core/vfs.cpp src/core/lzma.cpp src/formats/keyvalues.cpp \
//     /home/claude/refract/build/_deps/miniz-build/libminiz.a -o /tmp/test_vhv
#include "formats/mdl.h"
#include "formats/vhv.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace rf;
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

template <class T> static void put(Bytes& b, T v) { size_t o = b.size(); b.resize(o + sizeof(T)); std::memcpy(&b[o], &v, sizeof(T)); }

static Bytes buildVhv(uint32_t checksum, const std::vector<size_t>& counts, bool addLod1) {
    size_t nm = counts.size() + (addLod1 ? 1 : 0);
    Bytes b;
    size_t total = 0; for (auto c : counts) total += c;
    put<int32_t>(b, 2); put<uint32_t>(b, checksum); put<uint32_t>(b, 0); put<uint32_t>(b, 4);
    put<uint32_t>(b, (uint32_t)total); put<int32_t>(b, (int32_t)nm);
    for (int i = 0; i < 4; i++) put<int32_t>(b, 0);
    size_t ofs = 40 + nm * 28;
    for (size_t i = 0; i < nm; i++) {
        bool lod1 = i >= counts.size();
        size_t cnt = lod1 ? 3 : counts[i];
        put<int32_t>(b, lod1 ? 1 : 0); put<uint32_t>(b, (uint32_t)cnt); put<uint32_t>(b, (uint32_t)ofs);
        for (int k = 0; k < 4; k++) put<int32_t>(b, 0);
        ofs += cnt * 4;
    }
    for (size_t i = 0; i < nm; i++) {
        size_t cnt = i >= counts.size() ? 3 : counts[i];
        for (size_t v = 0; v < cnt; v++) { b.push_back((uint8_t)i); b.push_back((uint8_t)(v & 255)); b.push_back((uint8_t)(v >> 8)); b.push_back(255); }
    }
    return b;
}

int main() {
    const std::string dir = "/tmp/refract_test_model_vhv";
    if (std::system(("python3 tools/make_test_model.py " + dir + " > /dev/null").c_str()) != 0) {
        std::printf("FAIL: could not run make_test_model.py (run from repo root)\n");
        return 1;
    }
    Vfs vfs; vfs.add(mountDirectory(dir), "test");
    MdlModel m; std::string err;
    CHECK(loadMdl(vfs, "models/test/box.mdl", m, err));
    CHECK(m.checksum == 0x1234ABCDu);
    CHECK(m.meshes.size() == 2);
    std::vector<size_t> counts;
    for (auto& me : m.meshes) {
        CHECK(!me.vtxToVertex.empty());
        for (auto v : me.vtxToVertex) CHECK(v < m.vertices.size());
        // every index used by the triangle list is covered by the vtx vertex list
        for (auto i : me.indices) { bool f = false; for (auto v : me.vtxToVertex) if (v == i) { f = true; break; } CHECK(f); }
        counts.push_back(me.vtxToVertex.size());
    }

    Bytes good = buildVhv(m.checksum, counts, true);
    VhvData d;
    CHECK(loadVhv(good, d, err));
    CHECK(d.version == 2 && d.checksum == m.checksum && d.meshes.size() == 2);   // LOD1 mesh skipped
    for (size_t i = 0; i < 2 && d.meshes.size() == 2; i++) {
        CHECK(d.meshes[i].colors.size() == m.meshes[i].vtxToVertex.size());
        CHECK(d.meshes[i].colors[1][0] == i && d.meshes[i].colors[1][1] == 1 && d.meshes[i].colors[1][3] == 255);
    }
    // linearize: bytes B,G,R,A
    std::array<uint8_t, 4> px{0, 128, 255, 51};
    VhvColor c = vhvLinearize(px);
    CHECK(std::fabs(c.r - 1.f) < 1e-5f && c.b == 0.f && std::fabs(c.g - std::pow(128 / 255.f, 2.2f)) < 1e-5f && std::fabs(c.a - 0.2f) < 1e-5f);
    c = vhvLinearize(px, false, 2.f, 2.f);
    CHECK(c.r == 0.f && std::fabs(c.b - 2.f) < 1e-5f);

    // rejects
    { Bytes b = good; b[0] = 3; VhvData x; CHECK(!loadVhv(b, x, err)); }
    { Bytes b = good; b[12] = 8; VhvData x; CHECK(!loadVhv(b, x, err)); }
    { Bytes b = good; b[20] = 0xFF; b[21] = 0xFF; VhvData x; CHECK(!loadVhv(b, x, err)); }
    // truncations must fail cleanly (or succeed only if all data present)
    for (size_t n = 0; n < good.size(); n++) {
        Bytes b(good.begin(), good.begin() + (long)n);
        VhvData x; std::string e;
        bool ok = loadVhv(b, x, e);
        if (n < good.size() - 12) CHECK(!ok);   // last LOD1 mesh (12 bytes) is skipped, so it may legitimately... still range-checked
        (void)ok;
    }
    unsigned seed = 7;
    for (int it = 0; it < 5000; it++) {
        Bytes b = good;
        for (int k = 0; k < 4; k++) { seed = seed * 1664525u + 1013904223u; b[(seed >> 8) % b.size()] = (uint8_t)(seed >> 3); }
        VhvData x; std::string e; loadVhv(b, x, e);
    }
    std::printf(g_fail ? "FAILED (%d)\n" : "vhv: all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
