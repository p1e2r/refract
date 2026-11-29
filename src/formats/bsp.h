#pragma once
// Source BSP (v19-v21, Portal 2 = v21) reader. Clean-room implementation from format knowledge.
#include "core/math.h"
#include "core/vfs.h"
#include <string>
#include <vector>
#include <unordered_map>

namespace rf {

enum BspLump {
    LUMP_ENTITIES = 0, LUMP_PLANES = 1, LUMP_TEXDATA = 2, LUMP_VERTEXES = 3, LUMP_VISIBILITY = 4,
    LUMP_NODES = 5, LUMP_TEXINFO = 6, LUMP_FACES = 7, LUMP_LIGHTING = 8, LUMP_LEAFS = 10,
    LUMP_EDGES = 12, LUMP_SURFEDGES = 13, LUMP_MODELS = 14, LUMP_LEAFBRUSHES = 17,
    LUMP_BRUSHES = 18, LUMP_BRUSHSIDES = 19, LUMP_DISPINFO = 26, LUMP_DISP_VERTS = 33,
    LUMP_GAME_LUMP = 35, LUMP_PAKFILE = 40, LUMP_TEXDATA_STRING_DATA = 43,
    LUMP_TEXDATA_STRING_TABLE = 44, LUMP_LIGHTING_HDR = 53, LUMP_FACES_HDR = 58,
};

// Contents / surface flags we care about
enum : uint32_t {
    CONTENTS_SOLID = 0x1, CONTENTS_WINDOW = 0x2, CONTENTS_GRATE = 0x8, CONTENTS_MOVEABLE = 0x4000,
    CONTENTS_PLAYERCLIP = 0x10000, CONTENTS_DETAIL = 0x8000000,
    MASK_PLAYERSOLID = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE | CONTENTS_PLAYERCLIP,
    // shots: no playerclip, no grates (portal shots pass grates)
    MASK_PORTALSHOT = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE,
};
enum : uint32_t {
    SURF_LIGHT = 0x1, SURF_SKY2D = 0x2, SURF_SKY = 0x4, SURF_WARP = 0x8, SURF_TRANS = 0x10,
    SURF_NOPORTAL = 0x20, SURF_TRIGGER = 0x40, SURF_NODRAW = 0x80, SURF_HINT = 0x100,
    SURF_SKIP = 0x200, SURF_NOLIGHT = 0x400, SURF_BUMPLIGHT = 0x800,
};

struct BspPlane { Vec3 n; float d; int type; };
struct BspTexInfo { float tv[2][4]; float lv[2][4]; int flags; int texdata; };
struct BspTexData { Vec3 reflectivity; int nameId; int width, height; };
struct BspFace {
    uint16_t plane; uint8_t side, onNode; int firstEdge; short numEdges, texinfo, dispinfo, fogId;
    uint8_t styles[4]; int lightofs; float area; int lmMins[2]; int lmSize[2];
};
struct BspModel { Vec3 mins, maxs, origin; int headnode, firstFace, numFaces; };
struct BspBrush { int firstSide, numSides; uint32_t contents; };
struct BspBrushSide { uint16_t plane; short texinfo, dispinfo; uint8_t bevel, thin; };
struct BspDispInfo { Vec3 start; int vertStart, triStart, power; int mapFace; };
struct BspDispVert { Vec3 v; float dist, alpha; };
struct BspEntity { std::unordered_map<std::string, std::string> kv; // keys lowercased
    std::vector<std::pair<std::string,std::string>> all; // in order (outputs repeat keys)
    std::string get(const std::string& k, const std::string& def = "") const;
    Vec3 vec(const std::string& k, Vec3 def = {}) const; };
struct ColorRGBExp32 { uint8_t r, g, b; int8_t e; };

struct Bsp {
    int version = 0;
    std::vector<BspPlane> planes;
    std::vector<Vec3> verts;
    std::vector<int> surfedges;
    std::vector<std::array<uint16_t,2>> edges;
    std::vector<BspTexInfo> texinfo;
    std::vector<BspTexData> texdata;
    std::vector<std::string> texNames;   // indexed by texdata.nameId -> resolved via string table
    std::vector<BspFace> faces;
    std::vector<BspModel> models;
    std::vector<BspBrush> brushes;
    std::vector<BspBrushSide> brushSides;
    std::vector<BspDispInfo> disps;
    std::vector<BspDispVert> dispVerts;
    std::vector<ColorRGBExp32> lighting;  // HDR if present else LDR
    bool hdr = false;
    std::vector<BspEntity> entities;
    Bytes pakfile;                        // zip
    // Owning brush model per brush (0 = world, k = "*k" brush entity), derived from nodes/leafs/leafbrushes.
    // Falls back to model-bounds containment when the BSP has no node tree. Same size as `brushes`.
    std::vector<int> brushModel;

    const std::string& texName(int texinfoIdx) const;  // material name for a texinfo (empty if none)
};

// Returns false + error on failure.
bool loadBsp(const Bytes& data, Bsp& out, std::string& err);
std::vector<BspEntity> parseEntityLump(const std::string& text);

} // namespace rf
