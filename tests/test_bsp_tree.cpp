// Tests for BspTree (nodes/leaves/PVS/ambient) on synthetic VBSP data.
// Build (from repo root):
//   g++ -std=c++20 -O1 -fsanitize=address,undefined -Isrc tests/test_bsp_tree.cpp src/formats/bsp_tree.cpp src/core/lzma.cpp -o /tmp/test_bsp_tree
#include "formats/bsp_tree.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

using namespace rf;
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)
static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }

struct W {
    Bytes b;
    template <class T> void put(T v) { size_t o = b.size(); b.resize(o + sizeof(T)); std::memcpy(&b[o], &v, sizeof(T)); }
    void raw(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};

static void plane(W& w, float nx, float ny, float nz, float d) { w.put(nx); w.put(ny); w.put(nz); w.put(d); w.put<int32_t>(0); }
static void node(W& w, int pl, int c0, int c1) {
    w.put<int32_t>(pl); w.put<int32_t>(c0); w.put<int32_t>(c1);
    for (int i = 0; i < 6; i++) w.put<int16_t>(0);
    w.put<uint16_t>(0); w.put<uint16_t>(0); w.put<int16_t>(0); w.put<int16_t>(0);
}
static void leaf(W& w, int cluster, int area, int flags, int16_t mn, int16_t mx, bool v19, const uint8_t* cube = nullptr) {
    w.put<int32_t>(1); w.put<int16_t>((int16_t)cluster); w.put<uint16_t>((uint16_t)(area | (flags << 9)));
    for (int i = 0; i < 3; i++) w.put<int16_t>(mn);
    for (int i = 0; i < 3; i++) w.put<int16_t>(mx);
    w.put<uint16_t>(5); w.put<uint16_t>(2); w.put<uint16_t>(7); w.put<uint16_t>(1);
    w.put<int16_t>(-1);
    if (v19) { uint8_t z[24] = {}; w.raw(cube ? cube : z, 24); }
    w.put<int16_t>(0);
}
static void sample(W& w, const uint8_t cube[24], uint8_t x, uint8_t y, uint8_t z) { w.raw(cube, 24); w.put(x); w.put(y); w.put(z); w.put<uint8_t>(0); }

static Bytes buildBsp(int version, bool alt = false) {
    bool v19 = version == 19;
    // lumps
    std::map<int, Bytes> L;
    { W w; plane(w, 1, 0, 0, 0); plane(w, 0, 1, 0, 0); L[1] = w.b; }
    { W w; node(w, 0, 1, -3); node(w, 1, -1, -2); L[5] = w.b; }  // node0: x>=0 -> node1, else leaf2; node1: y>=0 leaf0 else leaf1
    uint8_t embedded[24] = {};
    for (int f = 0; f < 6; f++) { embedded[f * 4] = 128; embedded[f * 4 + 3] = 0; }
    {
        W w; leaf(w, 0, 3, 5, 0, 256, v19, embedded); leaf(w, 1, 4, 0, -256, 0, v19, embedded); leaf(w, -1, 0, 0, -256, 0, v19, embedded);
        L[10] = w.b;
    }
    { W w; for (uint16_t i = 0; i < 4; i++) w.put<uint16_t>(100 + i); L[16] = w.b; }
    { W w; for (uint16_t i = 0; i < 3; i++) w.put<uint16_t>(200 + i); L[17] = w.b; }
    {   // vis: 20 clusters, rowBytes 3
        W w; w.put<int32_t>(20);
        int base = 4 + 20 * 8;
        // rows: c0 at base, c1 at base+4, c2 at base+7; others point to a zero run
        std::vector<uint8_t> data = {0x03, 0x00, 0x01, 0x02,   0x00, 0x02, 0x04,   0xFF, 0x00, 0x02};
        for (int c = 0; c < 20; c++) {
            int o = c == 0 ? base : c == 1 ? base + 4 : c == 2 ? base + 7 : base + 4;
            w.put<int32_t>(o); w.put<int32_t>(o);
        }
        w.raw(data.data(), data.size());
        L[4] = w.b;
    }
    // ambient: non-HDR (should be ignored) and HDR
    uint8_t cA[24] = {}, cB[24] = {};
    for (int f = 0; f < 6; f++) { cA[f * 4 + 0] = 255; cA[f * 4 + 3] = 0; }      // r=1.0
    cA[0] = 255; cA[1] = 51; cA[2] = 0;                                        // +X: (1, 0.2, 0)
    for (int f = 0; f < 6; f++) { cB[f * 4 + 2] = 255; cB[f * 4 + 3] = (uint8_t)(int8_t)-1; } // b = 0.5
    uint8_t cOld[24]; for (int i = 0; i < 24; i++) cOld[i] = (i % 4 == 3) ? 0 : 9;
    { W w; for (int i = 0; i < 3; i++) { w.put<uint16_t>(i == 0 ? 2 : 0); w.put<uint16_t>(0); } L[51] = w.b; }
    { W w; sample(w, cA, 0, 0, 0); sample(w, cB, 255, 255, 255); L[55] = w.b; }
    { W w; for (int i = 0; i < 3; i++) { w.put<uint16_t>(i == 0 ? 1 : 0); w.put<uint16_t>(0); } L[52] = w.b; }
    { W w; sample(w, cOld, 0, 0, 0); L[56] = w.b; }
    if (v19) { L.erase(51); L.erase(55); L.erase(52); L.erase(56); }

    W out;
    out.raw((const uint8_t*)"VBSP", 4); out.put<int32_t>(version);
    int ofs = 1036;
    std::vector<std::array<int32_t, 4>> dir(64, {0, 0, 0, 0});
    Bytes body;
    for (auto& [i, b] : L) {
        dir[(size_t)i] = {ofs + (int)body.size(), (int)b.size(), 0, 0};
        body.insert(body.end(), b.begin(), b.end());
        while (body.size() % 4) body.push_back(0);
    }
    for (auto& e : dir) {
        if (alt) { out.put(e[2]); out.put(e[0]); out.put(e[1]); out.put(e[3]); }
        else { out.put(e[0]); out.put(e[1]); out.put(e[2]); out.put(e[3]); }
    }
    out.put<int32_t>(1);
    out.raw(body.data(), body.size());
    return out.b;
}

static void checkTree(const BspTree& t, bool v19) {
    CHECK(t.planes.size() == 2 && t.nodes.size() == 2 && t.leaves.size() == 3);
    CHECK(t.leaves[0].cluster == 0 && t.leaves[1].cluster == 1 && t.leaves[2].cluster == -1);
    CHECK(t.leaves[0].area == 3 && t.leaves[0].flags == 5);
    CHECK(t.leaves[0].firstLeafFace == 5 && t.leaves[0].numLeafFaces == 2 && t.leaves[0].firstLeafBrush == 7 && t.leaves[0].numLeafBrushes == 1);
    CHECK(t.leaves[0].waterDataId == -1 && t.leaves[1].mins[0] == -256);
    CHECK(t.leafFaces.size() == 4 && t.leafFaces[3] == 103 && t.leafBrushes.size() == 3 && t.leafBrushes[2] == 202);
    CHECK(t.pointLeaf({10, 10, 5}) == 0);
    CHECK(t.pointLeaf({10, -10, 5}) == 1);
    CHECK(t.pointLeaf({-10, 10, 5}) == 2);
    CHECK(t.pointLeaf({-10, -10, 5}) == 2);
    CHECK(t.pointLeaf({0, 0, 0}) == 0); // on plane -> front
    CHECK(t.leafCluster(0) == 0 && t.leafCluster(2) == -1 && t.leafCluster(9) == -1 && t.leafCluster(-1) == -1);
    CHECK(t.pointLeaf({1, 1, 1}, 99) == -1);

    CHECK(t.numClusters == 20);
    auto r0 = t.decompressPVS(0), r1 = t.decompressPVS(1), r2 = t.decompressPVS(2);
    CHECK(r0.size() == 3 && r0[0] == 3 && r0[1] == 0 && r0[2] == 2);
    CHECK(r1.size() == 3 && r1[0] == 0 && r1[1] == 0 && r1[2] == 4);
    CHECK(r2.size() == 3 && r2[0] == 0xFF && r2[1] == 0 && r2[2] == 0);  // 0xFF, then zero run of 2 -> 0x02 out of the row (row full)
    CHECK(t.clusterVisible(0, 0) && t.clusterVisible(0, 1) && t.clusterVisible(0, 17));
    CHECK(!t.clusterVisible(0, 2) && !t.clusterVisible(0, 16) && !t.clusterVisible(0, 18));
    CHECK(t.clusterVisible(1, 18) && !t.clusterVisible(1, 0));
    CHECK(t.clusterVisible(2, 7) && !t.clusterVisible(2, 8));
    CHECK(!t.clusterVisible(0, -1) && !t.clusterVisible(0, 20) && t.clusterVisible(-1, 5));
    CHECK(t.decompressPVS(99).empty() && t.decompressPVS(-1).empty());

    Vec3 c[6];
    if (!v19) {
        // leaf0 spans 0..256 -> sample A at (0,0,0), B at (256,256,256); midpoint = equal weights
        CHECK(t.ambientSamples.size() == 2);
        CHECK(near(t.ambientSamples[1].pos.x, 256.f) && near(t.ambientSamples[0].pos.z, 0.f));
        CHECK(t.ambientCube({128, 128, 128}, c));
        // A: +X (1, 0.2, 0) ; others r=1.0 ; B: b=0.5 everywhere
        CHECK(near(c[0].x, 0.5f) && near(c[0].y, 0.1f) && near(c[0].z, 0.25f));
        CHECK(near(c[5].x, 0.5f) && near(c[5].y, 0.0f) && near(c[5].z, 0.25f));
        // very close to A -> dominated by A
        CHECK(t.ambientCube({0.01f, 0.01f, 0.01f}, c) && c[0].x > 0.9f && c[0].z < 0.05f);
        CHECK(!t.ambientCube({10, -10, 5}, c));   // leaf1 has no samples
        CHECK(!t.ambientCube({-10, 10, 5}, c));
    } else {
        CHECK(t.ambientCube({10, 10, 10}, c) && near(c[0].x, 128.f / 255.f) && near(c[3].x, 128.f / 255.f));
    }
}

int main() {
    for (int v : {21, 20, 19}) {
        for (int alt = 0; alt < 2; alt++) {
            Bytes b = buildBsp(v, alt);
            BspTree t; std::string err;
            bool ok = loadBspTree(b, t, err);
            if (!ok) std::printf("err v%d: %s\n", v, err.c_str());
            CHECK(ok);
            if (ok) checkTree(t, v == 19);
        }
    }
    { const uint8_t p[4] = {255, 51, 0, 0}; CHECK(std::fabs(decodeColorRGBExp32(p).y - 0.2f) < 1e-5f); }
    { const uint8_t p[4] = {255, 255, 255, 2}; CHECK(near(decodeColorRGBExp32(p).x, 4.f)); }

    // rejects
    { BspTree t; std::string e; Bytes b(100, 0); CHECK(!loadBspTree(b, t, e) && !e.empty()); }
    { Bytes b = buildBsp(21); b[4] = 18; BspTree t; std::string e; CHECK(!loadBspTree(b, t, e)); }

    // fuzz: every truncation + random corruption; must not crash and queries must stay safe
    Bytes good = buildBsp(21);
    unsigned seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (size_t n = 0; n < good.size(); n += (n < 1100 ? 7 : 1)) {
        Bytes b(good.begin(), good.begin() + (long)n);
        BspTree t; std::string e;
        if (loadBspTree(b, t, e)) { Vec3 c[6]; t.pointLeaf({1, 2, 3}); t.clusterVisible(0, 1); t.ambientCube({1, 1, 1}, c); }
    }
    for (int it = 0; it < 6000; it++) {
        Bytes b = good;
        int flips = 1 + (int)(rnd() % 6);
        for (int k = 0; k < flips; k++) b[1036 + rnd() % (b.size() - 1036)] = (uint8_t)rnd();
        if (it % 5 == 0) b[8 + (rnd() % 64) * 16 + (rnd() % 12)] = (uint8_t)rnd();
        BspTree t; std::string e;
        if (loadBspTree(b, t, e)) {
            Vec3 c[6];
            for (int q = 0; q < 4; q++) {
                Vec3 p{(float)(int)(rnd() % 600) - 300, (float)(int)(rnd() % 600) - 300, 5};
                t.pointLeaf(p); t.ambientCube(p, c);
                for (int a = -1; a < 22; a++) { t.clusterVisible(a, (int)(rnd() % 24) - 2); t.decompressPAS(a); }
            }
        }
    }
    std::printf(g_fail ? "FAILED (%d)\n" : "bsp_tree: all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
