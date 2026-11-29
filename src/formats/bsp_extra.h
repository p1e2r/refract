#pragma once
// Extra BSP lumps: game lump (static props), overlays, cubemaps, leaf ambient lighting, visibility.
#include "formats/bsp.h"
#include <string>
#include <vector>

namespace rf {

struct StaticProp {
    Vec3 origin;
    Vec3 angles;          // pitch yaw roll (degrees)
    int model = 0;        // index into StaticProps::models
    uint8_t solid = 0;    // 0 none, 2 bbox, 6 vphysics
    uint8_t flags = 0;
    int skin = 0;
    float fadeMin = 0, fadeMax = 0;
    Vec3 lightingOrigin;
    float scale = 1.f;    // v11+ uniform scale
    uint8_t color[4] = {255, 255, 255, 255}; // diffuse modulation (v7+)
    bool disableShadows = false;
};
struct StaticProps {
    int version = 0;
    std::vector<std::string> models;   // "models/....mdl" normalized
    std::vector<StaticProp> props;
};

struct Overlay {
    int id = 0;
    int texinfo = 0;
    uint16_t faceCountAndRenderOrder = 0;
    std::vector<int> faces;
    float u[2], v[2];          // U and V start/end
    Vec3 uvPoints[4];
    Vec3 origin;
    Vec3 basisNormal;
};

struct Cubemap { int origin[3]; int size; };

struct BspExtra {
    StaticProps staticProps;
    std::vector<Overlay> overlays;
    std::vector<Cubemap> cubemaps;
};

// Parses game lump 35 ("sprp", versions 4-11 incl. Portal 2's), lump 45 overlays, lump 42 cubemaps.
// `bspData` is the whole .bsp file. Never reads out of bounds; unknown versions are skipped with a log line.
bool loadBspExtra(const Bytes& bspData, BspExtra& out, std::string& err);

} // namespace rf
