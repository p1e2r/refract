#include "formats/bsp_extra.h"
#include <cstdio>
#include <cstring>
#include <cmath>
using namespace rf;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

template <class T> static void put(Bytes& b, size_t off, T v) { if (b.size() < off + sizeof(T)) b.resize(off + sizeof(T)); std::memcpy(b.data() + off, &v, sizeof(T)); }
template <class T> static void app(Bytes& b, T v) { put(b, b.size(), v); }

static Bytes makeSprp(int ver, size_t stride, int nprops) {
    Bytes s;
    app<int>(s, 2);
    for (const char* n : {"models/Props/Box.mdl", "models\\props\\Ball.mdl"}) {
        char buf[128] = {}; std::strncpy(buf, n, 127); s.insert(s.end(), buf, buf + 128);
    }
    app<int>(s, 3); for (int i = 0; i < 3; i++) app<uint16_t>(s, (uint16_t)i);
    app<int>(s, nprops);
    for (int i = 0; i < nprops; i++) {
        size_t b = s.size(); s.resize(b + stride, 0);
        put<float>(s, b, 1.f + i); put<float>(s, b + 4, 2.f); put<float>(s, b + 8, 3.f);
        put<float>(s, b + 12, 10.f); put<float>(s, b + 16, 20.f); put<float>(s, b + 20, 30.f);
        put<uint16_t>(s, b + 24, (uint16_t)(i % 2));
        put<uint8_t>(s, b + 30, 6); put<uint8_t>(s, b + 31, 0x10);
        put<int>(s, b + 32, 5);
        put<float>(s, b + 36, 100.f); put<float>(s, b + 40, 200.f);
        put<float>(s, b + 44, 7.f);
        if (ver >= 7 && stride >= 68) { uint8_t c[4] = {10, 20, 30, 40}; std::memcpy(s.data() + b + 64, c, 4); }
        if (ver >= 11) put<float>(s, b + 76, 2.5f);
        if (ver == 10) put<uint32_t>(s, b + 72, 0xabcd);
    }
    return s;
}

static Bytes makeBsp(const Bytes* sprp, int sprpVer, bool alt, bool compressed = false) {
    Bytes b(1036, 0);
    std::memcpy(b.data(), "VBSP", 4); put<int>(b, 4, 21);
    auto setLump = [&](int i, int ofs, int len) {
        size_t p = 8 + (size_t)i * 16;
        if (!alt) { put<int>(b, p, ofs); put<int>(b, p + 4, len); put<int>(b, p + 8, 0); }
        else { put<int>(b, p, 0); put<int>(b, p + 4, ofs); put<int>(b, p + 8, len); }
    };
    // cubemaps
    int cofs = (int)b.size();
    for (int i = 0; i < 2; i++) { app<int>(b, 10 * (i + 1)); app<int>(b, 20); app<int>(b, 30); app<int>(b, i ? 64 : 32); }
    setLump(42, cofs, 32);
    // overlays
    int oofs = (int)b.size();
    Bytes ov(352, 0);
    put<int>(ov, 0, 77); put<int16_t>(ov, 4, 9);
    put<uint16_t>(ov, 6, (uint16_t)(3 | (2 << 14)));
    put<int>(ov, 8, 100); put<int>(ov, 12, 101); put<int>(ov, 16, 102);
    put<float>(ov, 264, 0.f); put<float>(ov, 268, 1.f); put<float>(ov, 272, 0.25f); put<float>(ov, 276, 0.75f);
    put<float>(ov, 280 + 12, 5.f);
    put<float>(ov, 328, 11.f); put<float>(ov, 332, 12.f); put<float>(ov, 336, 13.f);
    put<float>(ov, 340, 0.f); put<float>(ov, 344, 0.f); put<float>(ov, 348, 1.f);
    b.insert(b.end(), ov.begin(), ov.end());
    setLump(45, oofs, 352);
    // game lump
    if (sprp) {
        int gofs = (int)b.size();
        int dataOfs = gofs + 4 + 16;
        app<int>(b, 1);
        app<int>(b, 0x73707270); app<uint16_t>(b, compressed ? 1 : 0); app<uint16_t>(b, (uint16_t)sprpVer);
        app<int>(b, dataOfs); app<int>(b, (int)sprp->size());
        b.insert(b.end(), sprp->begin(), sprp->end());
        setLump(35, gofs, (int)(b.size() - gofs));
    }
    return b;
}

static void testProps(int ver, size_t stride, bool alt) {
    Bytes sp = makeSprp(ver, stride, 3);
    Bytes bsp = makeBsp(&sp, ver, alt);
    BspExtra e; std::string err;
    CHECK(loadBspExtra(bsp, e, err));
    CHECK(e.staticProps.version == ver);
    CHECK(e.staticProps.models.size() == 2);
    CHECK(e.staticProps.models[0] == "models/props/box.mdl");
    CHECK(e.staticProps.models[1] == "models/props/ball.mdl");
    CHECK(e.staticProps.props.size() == 3);
    if (e.staticProps.props.size() == 3) {
        const StaticProp& p = e.staticProps.props[2];
        CHECK(p.origin.x == 3.f && p.origin.y == 2.f && p.origin.z == 3.f);
        CHECK(p.angles.z == 30.f);
        CHECK(p.model == 0 && e.staticProps.props[1].model == 1);
        CHECK(p.solid == 6 && p.skin == 5 && p.fadeMin == 100.f && p.fadeMax == 200.f);
        CHECK(p.lightingOrigin.x == 7.f);
        CHECK(p.disableShadows);
        if (ver >= 7) CHECK(p.color[0] == 10 && p.color[3] == 40); else CHECK(p.color[0] == 255);
        if (ver >= 11) CHECK(p.scale == 2.5f); else CHECK(p.scale == 1.f);
    }
    CHECK(e.overlays.size() == 1);
    if (e.overlays.size() == 1) {
        const Overlay& o = e.overlays[0];
        CHECK(o.id == 77 && o.texinfo == 9);
        CHECK((o.faceCountAndRenderOrder >> 14) == 2);
        CHECK(o.faces.size() == 3 && o.faces[2] == 102);
        CHECK(o.u[1] == 1.f && o.v[0] == 0.25f && o.v[1] == 0.75f);
        CHECK(o.uvPoints[1].x == 5.f);
        CHECK(o.origin.z == 13.f && o.basisNormal.z == 1.f);
    }
    CHECK(e.cubemaps.size() == 2);
    if (e.cubemaps.size() == 2) CHECK(e.cubemaps[1].origin[0] == 20 && e.cubemaps[1].size == 64 && e.cubemaps[0].size == 32);
    std::printf("v%d stride %zu alt=%d done\n", ver, stride, (int)alt);
}

int main() {
    for (bool alt : {false, true}) {
        testProps(6, 64, alt);
        testProps(7, 72, alt);
        testProps(7, 68, alt);
        testProps(10, 76, alt);
        testProps(11, 80, alt);
    }
    // compressed game lump is skipped without failing
    {
        Bytes sp = makeSprp(10, 76, 1); Bytes bsp = makeBsp(&sp, 10, false, true);
        BspExtra e; std::string err;
        CHECK(loadBspExtra(bsp, e, err)); CHECK(e.staticProps.props.empty()); CHECK(e.cubemaps.size() == 2);
    }
    // truncated / garbage never crashes
    {
        Bytes sp = makeSprp(10, 76, 3); Bytes bsp = makeBsp(&sp, 10, false);
        for (size_t cut = 1036; cut < bsp.size(); cut += 7) {
            Bytes t(bsp.begin(), bsp.begin() + cut); BspExtra e; std::string err;
            loadBspExtra(t, e, err);
        }
        // corrupt prop count
        Bytes bad = bsp; size_t gofs = bsp.size() - sp.size();
        put<int>(bad, gofs + 4 + 128 * 2 + 4 + 6, 0x7fffffff);
        BspExtra e; std::string err; loadBspExtra(bad, e, err);
        CHECK(e.staticProps.props.empty());
    }
    std::printf(fails ? "%d FAILURES\n" : "ALL PASS\n", fails);
    return fails ? 1 : 0;
}
