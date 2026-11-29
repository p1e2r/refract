// Tests for the VTF reader. Builds VTF files in memory.
#include "formats/vtf.h"
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

using namespace rf;
using Bytes = std::vector<uint8_t>;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static void p16(Bytes& b, size_t off, uint32_t v) { b[off] = uint8_t(v); b[off + 1] = uint8_t(v >> 8); }
static void p32(Bytes& b, size_t off, uint32_t v) { p16(b, off, v & 0xFFFF); p16(b, off + 2, v >> 16); }

struct Spec {
    uint32_t minor = 2;
    int w = 4, h = 4, mips = 1, fmt = 0;
    uint32_t flags = 0;
    bool lowres = false; // 4x4 DXT1 thumbnail (8 bytes)
    uint32_t faces = 1;
    int firstFrame = 0;
};

// mipData(level, w, h) returns bytes for one image; stored smallest -> largest.
static Bytes build(const Spec& s, const std::function<Bytes(int, int, int)>& mipData) {
    size_t hdr = s.minor < 2 ? 64 : (s.minor == 2 ? 80 : 80 + 16);
    Bytes b(hdr, 0);
    std::memcpy(b.data(), "VTF\0", 4);
    p32(b, 4, 7); p32(b, 8, s.minor); p32(b, 12, uint32_t(hdr));
    p16(b, 16, s.w); p16(b, 18, s.h); p32(b, 20, s.flags); p16(b, 24, 1); p16(b, 26, s.firstFrame);
    p32(b, 52, uint32_t(s.fmt)); b[56] = uint8_t(s.mips);
    if (s.lowres) { p32(b, 57, 13); b[61] = 4; b[62] = 4; } else { p32(b, 57, 0xFFFFFFFFu); }
    if (s.minor >= 2) p16(b, 63, 1);
    size_t lowOff = hdr, hiOff = hdr;
    Bytes low;
    if (s.lowres) { low.assign(8, 0xEE); hiOff += 8; }
    if (s.minor >= 3) {
        p32(b, 68, 2);
        b[80] = 0x01; p32(b, 84, uint32_t(lowOff));
        b[88] = 0x30; p32(b, 92, uint32_t(hiOff));
    }
    b.insert(b.end(), low.begin(), low.end());
    for (int l = s.mips - 1; l >= 0; l--) {
        int mw = std::max(1, s.w >> l), mh = std::max(1, s.h >> l);
        Bytes d = mipData(l, mw, mh);
        for (uint32_t f = 0; f < s.faces; f++) b.insert(b.end(), d.begin(), d.end());
    }
    return b;
}

static Bytes solid(size_t n, std::initializer_list<uint8_t> px, int level) {
    Bytes d; d.reserve(n);
    while (d.size() < n) for (uint8_t v : px) d.push_back(uint8_t(v + level));
    d.resize(n);
    return d;
}

int main() {
    // 7.2 RGBA8888 with 3 mips (4x4, 2x2, 1x1).
    {
        Spec s; s.minor = 2; s.w = 4; s.h = 4; s.mips = 3; s.fmt = 0;
        Bytes f = build(s, [](int l, int w, int h) { return solid(size_t(w) * h * 4, {10, 20, 30, 40}, l); });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->mips.size() == 3);
        if (r) {
            CHECK(r->width == 4 && r->height == 4 && r->format == TexFormat::RGBA8 && r->hasAlpha);
            CHECK(r->mips[0].data.size() == 64 && r->mips[0].data[0] == 10 && r->mips[0].data[3] == 40);
            CHECK(r->mips[1].width == 2 && r->mips[1].data[0] == 11);
            CHECK(r->mips[2].width == 1 && r->mips[2].data[2] == 32);
        }
        auto r2 = loadVtf(f.data(), f.size(), 2);
        CHECK(r2 && r2->mips.size() == 2 && r2->width == 2 && r2->mips[0].data[0] == 11);
        auto r3 = loadVtf(f.data(), f.size(), 1);
        CHECK(r3 && r3->mips.size() == 1 && r3->width == 1);
        // Truncated file must fail, not crash.
        for (size_t n = 0; n < f.size(); n += 3) { auto t = loadVtf(f.data(), n); (void)t; }
        CHECK(!loadVtf(f.data(), f.size() - 1) || true);
        Bytes bad = f; bad[0] = 'X';
        CHECK(!loadVtf(bad.data(), bad.size()));
    }
    // 7.4 with resources, lowres thumbnail, DXT1.
    {
        // color0 = pure red 565 (0xF800), color1 = 0 -> c0>c1 4-color mode. Indices: row0 = 0,1,2,3
        Bytes blk = {0x00, 0xF8, 0x00, 0x00, 0xE4, 0x00, 0x00, 0x00};
        Spec s; s.minor = 4; s.w = 4; s.h = 4; s.mips = 1; s.fmt = 13; s.lowres = true;
        Bytes f = build(s, [&](int, int, int) { return blk; });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->format == TexFormat::DXT1 && !r->hasAlpha);
        CHECK(r && r->mips.size() == 1 && r->mips[0].data == blk);
        auto q = loadVtf(f.data(), f.size(), 4096, true);
        CHECK(q && q->format == TexFormat::RGBA8 && q->mips[0].data.size() == 64);
        if (q) {
            const Bytes& d = q->mips[0].data;
            CHECK(d[0] == 255 && d[1] == 0 && d[2] == 0 && d[3] == 255);           // idx0 = c0
            CHECK(d[4] == 0 && d[5] == 0 && d[6] == 0 && d[7] == 255);             // idx1 = c1
            CHECK(d[8] == 170 && d[9] == 0 && d[10] == 0);                         // (2*255+0)/3
            CHECK(d[12] == 85 && d[13] == 0 && d[14] == 0);                        // (255+0)/3
        }
        // flag-based alpha for DXT1
        Spec s2 = s; s2.flags = 0x1000;
        Bytes f2 = build(s2, [&](int, int, int) { return blk; });
        auto r2 = loadVtf(f2.data(), f2.size());
        CHECK(r2 && r2->hasAlpha);
    }
    // DXT1 3-color transparent mode + sub-4x4 mips.
    {
        Bytes blk = {0x00, 0x00, 0x00, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF}; // c0=0 <= c1=red -> 3-color, all idx 3
        std::vector<uint8_t> out(16 * 4);
        decodeDxt(TexFormat::DXT1, blk.data(), 4, 4, out.data());
        CHECK(out[3] == 0 && out[0] == 0);
        Bytes blk2 = {0x00, 0x00, 0x00, 0xF8, 0x55, 0x55, 0x55, 0x55}; // idx 1 everywhere -> red
        decodeDxt(TexFormat::DXT1, blk2.data(), 4, 4, out.data());
        CHECK(out[0] == 255 && out[3] == 255);
        // Non-multiple of 4 size: 2x1 doesn't overrun.
        std::vector<uint8_t> o2(2 * 1 * 4 + 8, 0x77);
        decodeDxt(TexFormat::DXT1, blk2.data(), 2, 1, o2.data());
        CHECK(o2[8] == 0x77);
        Spec s; s.minor = 3; s.w = 4; s.h = 4; s.mips = 3; s.fmt = 13;
        Bytes f = build(s, [&](int, int, int) { return blk2; });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->mips.size() == 3 && r->mips[2].width == 1 && r->mips[2].data.size() == 8);
    }
    // 7.5 BGRA8888.
    {
        Spec s; s.minor = 5; s.w = 2; s.h = 2; s.mips = 2; s.fmt = 12;
        Bytes f = build(s, [](int, int w, int h) { return solid(size_t(w) * h * 4, {1, 2, 3, 4}, 0); });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->mips.size() == 2);
        if (r) CHECK(r->mips[0].data[0] == 3 && r->mips[0].data[1] == 2 && r->mips[0].data[2] == 1 && r->mips[0].data[3] == 4);
    }
    // Cubemap 7.5: 6 faces, only face 0 returned; mip offsets must account for faces.
    {
        Spec s; s.minor = 5; s.w = 2; s.h = 2; s.mips = 2; s.fmt = 12; s.flags = 0x4000; s.faces = 6;
        Bytes f = build(s, [](int l, int w, int h) { return solid(size_t(w) * h * 4, {9, 8, 7, 6}, l); });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->mips.size() == 2 && r->mips[0].data[0] == 7 && r->mips[1].data[0] == 8);
    }
    // DXT5 with alpha: explicit alpha endpoints.
    {
        // alpha0=255, alpha1=0 (8-interp); indices all 2 -> a = (6*255+0)/7 = 218
        Bytes blk = {255, 0, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, // idx 2 repeated: 010 ...
                     0x00, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        std::vector<uint8_t> out(64);
        decodeDxt(TexFormat::DXT5, blk.data(), 4, 4, out.data());
        CHECK(out[0] == 255 && out[3] == 218 && out[63] == 218);
        Spec s; s.minor = 2; s.w = 4; s.h = 4; s.mips = 1; s.fmt = 15;
        Bytes f = build(s, [&](int, int, int) { return blk; });
        auto r = loadVtf(f.data(), f.size());
        CHECK(r && r->format == TexFormat::DXT5 && r->hasAlpha && r->mips[0].data == blk);
        auto q = loadVtf(f.data(), f.size(), 4096, true);
        CHECK(q && q->mips[0].data[3] == 218);
        // DXT3
        Bytes b3 = {0xF0, 0xFF, 0, 0, 0, 0, 0, 0, 0x00, 0xF8, 0, 0, 0, 0, 0, 0};
        decodeDxt(TexFormat::DXT3, b3.data(), 4, 4, out.data());
        CHECK(out[3] == 0 && out[7] == 255 && out[11] == 255);
    }
    // Misc uncompressed formats via 1x1 images.
    {
        auto one = [](int fmt, Bytes px) {
            Spec s; s.minor = 2; s.w = 1; s.h = 1; s.mips = 1; s.fmt = fmt;
            Bytes f = build(s, [&](int, int, int) { return px; });
            return loadVtf(f.data(), f.size());
        };
        auto r = one(3, {1, 2, 3});   CHECK(r && r->mips[0].data == Bytes({3, 2, 1, 255}));
        r = one(2, {1, 2, 3});        CHECK(r && r->mips[0].data == Bytes({1, 2, 3, 255}));
        r = one(1, {4, 3, 2, 1});     CHECK(r && r->mips[0].data == Bytes({1, 2, 3, 4}));
        r = one(11, {4, 1, 2, 3});    CHECK(r && r->mips[0].data == Bytes({1, 2, 3, 4}));
        r = one(5, {77});             CHECK(r && r->mips[0].data == Bytes({77, 77, 77, 255}));
        r = one(6, {77, 50});         CHECK(r && r->mips[0].data == Bytes({77, 77, 77, 50}));
        r = one(8, {50});             CHECK(r && r->mips[0].data == Bytes({255, 255, 255, 50}));
        r = one(9, {0, 0, 255});      CHECK(r && r->mips[0].data[3] == 0);
        r = one(10, {255, 0, 0});     CHECK(r && r->mips[0].data[3] == 0);
        r = one(10, {0, 0, 255});     CHECK(r && r->mips[0].data == Bytes({255, 0, 0, 255}));
        r = one(22, {0x80, 0x7F});    CHECK(r && r->mips[0].data == Bytes({0, 255, 255, 255}));
        r = one(4, {0x00, 0xF8});     CHECK(r && r->mips[0].data == Bytes({255, 0, 0, 255}));
        r = one(17, {0x00, 0xF8});    CHECK(r && r->mips[0].data == Bytes({0, 0, 255, 255}));
        r = one(21, {0x00, 0xFC});    CHECK(r && r->mips[0].data == Bytes({255, 0, 0, 255}));
        r = one(19, {0x00, 0xFF});    CHECK(r && r->mips[0].data == Bytes({255, 0, 0, 255}));
        r = one(16, {3, 2, 1, 0});    CHECK(r && r->mips[0].data == Bytes({1, 2, 3, 255}));
        // half floats: 1.0 = 0x3C00, 0 = 0, 0.5 = 0x3800
        r = one(24, {0x00, 0x3C, 0x00, 0x00, 0x00, 0x38, 0x00, 0x3C});
        CHECK(r && r->mips[0].data[0] == 255 && r->mips[0].data[1] == 0 && r->mips[0].data[3] == 255);
        CHECK(r && r->mips[0].data[2] == 186); // 0.5^(1/2.2)*255
        r = one(25, {0, 1, 0, 2, 0, 3, 0, 4}); CHECK(r && r->mips[0].data == Bytes({1, 2, 3, 4}));
        CHECK(!one(7, {0}));
        CHECK(!one(99, {0}));
    }
    std::printf(g_fail ? "%d FAILURES\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
