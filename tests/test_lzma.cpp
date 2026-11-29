// LZMA decoder tests. Vectors come from tools/make_lzma_vectors.py (reference encoder = Python stdlib).
// usage: test_lzma VECTOR_DIR
#include "core/lzma.h"
#include "core/vfs.h"
#include "formats/bsp.h"
#include "formats/bsp_extra.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
using namespace rf;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static std::string dir;

static Bytes load(const std::string& n) {
    std::ifstream f(dir + "/" + n, std::ios::binary);
    if (!f) { std::printf("missing vector %s\n", n.c_str()); fails++; return {}; }
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void roundtrip(const std::string& tag, const std::string& orig) {
    Bytes o = load(orig), p = load(tag + ".props"), s = load(tag + ".stream");
    Bytes dst(o.size() + 8, 0xAB);   // guard bytes after the end
    bool ok = lzmaDecode(p.data(), s.data(), s.size(), dst.data(), o.size());
    CHECK(ok);
    CHECK(o.empty() || std::memcmp(dst.data(), o.data(), o.size()) == 0);
    for (size_t i = o.size(); i < dst.size(); i++) CHECK(dst[i] == 0xAB);
}

static void wrongSize(const std::string& name) {
    Bytes o = load(name + ".orig"), p = load(name + ".props"), s = load(name + ".stream");
    Bytes big(o.size() + 1000);   // declared size larger than stream encodes: must fail, not overrun
    CHECK(!lzmaDecode(p.data(), s.data(), s.size(), big.data(), big.size()));
}

static void corrupt(const std::string& name) {
    Bytes o = load(name + ".orig"), p = load(name + ".props"), s = load(name + ".stream");
    if (o.empty()) return;
    Bytes dst(o.size());
    // truncation must be rejected (stay well clear of the final flush bytes)
    for (size_t cut : {size_t(0), size_t(1), size_t(4), size_t(5), size_t(6), s.size() / 4, s.size() / 2, s.size() - 12}) {
        if (cut >= s.size() || (cut + 8 > s.size() && cut != 0)) continue;
        CHECK(!lzmaDecode(p.data(), s.data(), cut, dst.data(), dst.size()));
    }
    // bad props
    uint8_t bp[5] = {225, 0, 0, 1, 0};
    CHECK(!lzmaDecode(bp, s.data(), s.size(), dst.data(), dst.size()));
    // bit flips: must not crash (ASan/UBSan); result may legitimately be true with different data
    std::mt19937 rng(7);
    for (int it = 0; it < 300; it++) {
        Bytes c = s;
        int nflip = 1 + it % 4;
        for (int k = 0; k < nflip; k++) c[rng() % c.size()] ^= (uint8_t)(1u << (rng() % 8));
        lzmaDecode(p.data(), c.data(), c.size(), dst.data(), dst.size());
    }
    // pure garbage
    for (int it = 0; it < 100; it++) {
        Bytes c(1 + rng() % 200); for (auto& b : c) b = (uint8_t)rng();
        if (it % 2) c[0] = 0;
        lzmaDecode(p.data(), c.data(), c.size(), dst.data(), dst.size());
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: test_lzma VECTOR_DIR\n"); return 2; }
    dir = argv[1];

    for (const char* n : {"empty", "one", "random", "text", "rep", "mixed", "big"}) roundtrip(n, std::string(n) + ".orig");
    for (int i = 1; i <= 4; i++) roundtrip("mixed.v" + std::to_string(i), "mixed.v" + std::to_string(i) + ".orig");
    for (int i = 1; i <= 2; i++) roundtrip("text.v" + std::to_string(i), "text.v" + std::to_string(i) + ".orig");
    for (const char* n : {"one", "random", "text", "rep", "mixed"}) { corrupt(n); wrongSize(n); }

    // Valve headers
    for (const char* n : {"empty", "one", "random", "text", "rep", "mixed", "big"}) {
        Bytes o = load(std::string(n) + ".orig"), v = load(std::string(n) + ".valve"), out;
        CHECK(decompressValveLzma(v.data(), v.size(), out));
        CHECK(out == o);
        // trailing slack after lzmaSize bytes is fine
        Bytes v2 = v; v2.insert(v2.end(), 16, 0);
        CHECK(decompressValveLzma(v2.data(), v2.size(), out) && out == o);
    }
    {
        Bytes v = load("text.valve"), out;
        CHECK(!decompressValveLzma(v.data(), 10, out));
        CHECK(!decompressValveLzma(v.data(), v.size() - 20, out));          // lzmaSize > available
        Bytes b = v; b[0] = 'X'; CHECK(!decompressValveLzma(b.data(), b.size(), out));
        b = v; uint32_t huge = 0xFFFFFFF0u; std::memcpy(b.data() + 4, &huge, 4);
        CHECK(!decompressValveLzma(b.data(), b.size(), out));
        b = v; huge = 5u << 20; std::memcpy(b.data() + 4, &huge, 4);          // claims more than stream holds
        CHECK(!decompressValveLzma(b.data(), b.size(), out));
        b = v; uint32_t big = 0xFFFFFFFFu; std::memcpy(b.data() + 8, &big, 4);
        CHECK(!decompressValveLzma(b.data(), b.size(), out));
        CHECK(!decompressValveLzma(nullptr, 0, out));
        std::mt19937 rng(11);
        for (int it = 0; it < 300; it++) {
            b = v; for (int k = 0; k < 1 + it % 3; k++) b[12 + rng() % (b.size() - 12)] ^= (uint8_t)(1u << (rng() % 8));
            decompressValveLzma(b.data(), b.size(), out);
        }
    }

    // BSP with LZMA lumps parses identically to the original
    {
        Bytes a = load("orig.bsp"), z = load("lzma.bsp");
        Bsp ba, bz; std::string e1, e2;
        CHECK(loadBsp(a, ba, e1));
        CHECK(loadBsp(z, bz, e2));
        CHECK(ba.faces.size() > 0);
        CHECK(ba.faces.size() == bz.faces.size());
        CHECK(ba.verts.size() == bz.verts.size());
        CHECK(ba.planes.size() == bz.planes.size());
        CHECK(ba.edges.size() == bz.edges.size());
        CHECK(ba.surfedges.size() == bz.surfedges.size());
        CHECK(ba.texinfo.size() == bz.texinfo.size());
        CHECK(ba.texdata.size() == bz.texdata.size());
        CHECK(ba.models.size() == bz.models.size());
        CHECK(ba.brushes.size() == bz.brushes.size());
        CHECK(ba.brushSides.size() == bz.brushSides.size());
        CHECK(ba.lighting.size() == bz.lighting.size());
        CHECK(ba.texNames == bz.texNames);
        CHECK(ba.entities.size() == bz.entities.size());
        CHECK(ba.brushModel == bz.brushModel);
        if (!ba.verts.empty()) CHECK(std::memcmp(ba.verts.data(), bz.verts.data(), ba.verts.size() * sizeof(ba.verts[0])) == 0);
        std::printf("bsp: %zu faces %zu verts (orig) vs %zu faces %zu verts (lzma)\n",
                    ba.faces.size(), ba.verts.size(), bz.faces.size(), bz.verts.size());
        // corrupted compressed lump data must not crash and must not yield garbage-sized arrays
        std::mt19937 rng(3);
        for (int it = 0; it < 100; it++) {
            Bytes c = z; for (int k = 0; k < 4; k++) c[1036 + rng() % (c.size() - 1036)] ^= (uint8_t)(1u << (rng() % 8));
            Bsp bb; std::string e; loadBsp(c, bb, e);
            BspExtra ex; loadBspExtra(c, ex, e);
        }
    }

    // compressed game lump
    {
        BspExtra p, c; std::string e;
        Bytes a = load("game_plain.bsp"), z = load("game_lzma.bsp");
        CHECK(loadBspExtra(a, p, e));
        CHECK(loadBspExtra(z, c, e));
        CHECK(p.staticProps.models.size() == 1);
        CHECK(c.staticProps.models.size() == p.staticProps.models.size());
        std::mt19937 rng(5);
        for (int it = 0; it < 100; it++) {
            Bytes b = z; b[b.size() - 1 - rng() % 60] ^= (uint8_t)(1u << (rng() % 8));
            BspExtra x; loadBspExtra(b, x, e);
        }
    }

    // zip with method-14 entries
    {
        auto m = mountZipMemory(load("pak.zip"));
        CHECK(m != nullptr);
        if (m) {
            for (const char* n : {"materials/a.vmt", "materials/b.vmt", "scripts/c.txt", "models/rand.bin", "empty.txt"}) {
                std::string flat = n; for (auto& ch : flat) if (ch == '/') ch = '_';
                Bytes want = load("pak." + flat);
                auto got = m->read(n);
                CHECK(got.has_value());
                if (got) CHECK(*got == want);
            }
        }
        // corrupt the LZMA payload of the zip: must not crash, just fail the read
        Bytes zb = load("pak.zip"); std::mt19937 rng(9);
        for (int it = 0; it < 100; it++) {
            Bytes c = zb; c[30 + rng() % 3000] ^= (uint8_t)(1u << (rng() % 8));
            auto mm = mountZipMemory(c);
            if (mm) { mm->read("materials/a.vmt"); mm->read("models/rand.bin"); }
        }
    }

    std::printf(fails ? "test_lzma: %d FAILURES\n" : "test_lzma: all passed\n", fails);
    return fails ? 1 : 0;
}
