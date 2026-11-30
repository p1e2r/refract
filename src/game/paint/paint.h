#pragma once
// Refract gels (Portal 2 "paint"), clean-room (MIT).
//
// Storage: one RGBA8 paint atlas laid out exactly like the world's lightmap atlas (same per-face rectangles, scaled by
// `scale` texels per luxel), so a face's paint UV is its lightmap UV. Channels hold coverage 0..255 per gel type:
//   R = repulsion (blue, bounce)   G = propulsion (orange, speed)   B = conversion (white, portalable)   A = unused
// Cleansing gel / water erases all channels. Gameplay treats coverage >= 50% as painted.
//
// Sources: info_paint_sprayer emits blobs (point particles with gravity) that fly through linked portals, are cleansed
// by water and portal cleansers (fizzlers), and splat into the atlas (or onto cubes) when they hit something.
// Player / object effects hook into Game::move (groundEffects / afterMove) and Game::surfacePortalable.
#include "core/math.h"
#include "formats/bsp.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

class Game;
class Vfs;
class MaterialSystem;
class WorldRenderer;
class EntitySystem;

enum class PaintType : uint8_t { None = 0, Bounce = 1, Speed = 2, Portal = 3, Erase = 4 };
const char* paintTypeName(PaintType t);
// info_paint_sprayer "paint_type" value -> type (0 repulsion, 1 reflectivity [unsupported: None], 2 propulsion,
// 3 conversion, 4 cleansing)
PaintType paintTypeFromKey(int v);
Vec3 paintColor(PaintType t);   // display colour (sRGB 0..1)

// ---- tuning (Portal 2-like numbers; to verify against the real game, see the module notes in the report)
struct PaintTuning {
    float bounceMinSpeed = 500.f;      // standing on / softly landing on repulsion gel launches at least this fast (in/s)
    float bounceJumpSpeed = 700.f;     // ... with the jump key held
    float bounceRestitution = 1.f;     // landing from a fall keeps the fall speed
    float bounceMaxSpeed = 1400.f;
    float wallBounceMin = 300.f;       // outward speed off a repulsion wall
    float wallBounceUp = 220.f;        // upward kick off a repulsion wall
    float wallBounceMinImpact = 100.f; // slower impacts do nothing
    float speedMax = 650.f;            // wish speed on propulsion gel (normal: 175)
    float speedAccel = 0.08f;          // accel multiplier on propulsion gel (builds speed over ~1-2 s)
    float speedFriction = 0.05f;       // friction multiplier on propulsion gel
    float blobGravity = 600.f;
    float splatRadiusMin = 26.f, splatRadiusMax = 40.f;
    float cubeBounceRestitution = 0.95f;
    float cubeSlideFriction = 0.03f;
};

struct PaintBlob {
    Vec3 p, v;
    float radius = 4;        // visual radius
    float splat = 32;        // splat radius
    PaintType type = PaintType::Bounce;
    float life = 0;
    int sprayer = -1;
    bool drawOnly = false;
    int portalCooldown = 0;
};

struct PaintSprayer {
    int entity = 0;
    std::string name;
    Vec3 o, f, l, u;
    PaintType type = PaintType::Bounce;
    bool active = false, drawOnly = false, silent = false;
    float rate = 20, minSpeed = 100, maxSpeed = 100, spreadRadius = 0, spreadAngle = 0;
    int maxBlobs = 250, alive = 0;
    float acc = 0;
};

// One paintable world face in the atlas.
struct PaintFace {
    int face = -1;
    int rx = 0, ry = 0, rw = 0, rh = 0;    // paint texel rect (incl. the 1-luxel lightmap border)
    Vec3 n; float d = 0;                   // plane (front-facing)
    Vec3 p0, ds, dt;                       // world centre of rect texel (x,y) = p0 + ds*x + dt*y
    float inv[4] = {1, 0, 0, 1};           // 2x2 inverse of the (ds, dt) gram matrix
    Vec3 mins, maxs;
    int lmX = 0, lmY = 0;                  // world lightmap atlas texel of luxel (0,0)
};

// What the floor under the player does (Game::move).
struct PaintMoveFx { PaintType floor = PaintType::None; float friction = 1.f, accel = 1.f, speed = 1.f; };

class PaintSystem {
public:
    PaintTuning tune;

    // Called after the world renderer and the Sim were built for a map.
    void load(const Bsp& bsp, const WorldRenderer& world, MaterialSystem& ms, Vfs& vfs, EntitySystem& ents);
    void unload();
    void tick(float dt, Game& g);
    bool enabled() const { return enabled_; }   // map has paint maps ("paintinmap" or REFRACT_PAINT=1)

    // ---- world paint
    // Splat a disc of radius r centred at p (surface normal n). Erase removes all gel. Returns texels changed.
    int splat(Vec3 p, Vec3 n, float r, PaintType t, uint32_t seed = 0);
    // Gel at a surface point (normal n, both world space); None if unpainted / unpaintable.
    PaintType at(Vec3 p, Vec3 n, float tolerance = 3.f) const;
    float coverage(Vec3 p, Vec3 n, PaintType t, float tolerance = 3.f) const;
    bool portalable(Vec3 p, Vec3 n) const { return enabled_ && at(p, n) == PaintType::Portal; }
    void clearAll();

    // ---- player (hooks called from Game::move)
    // Before friction/acceleration: what is under the feet and how it changes friction / acceleration / wish speed.
    PaintMoveFx groundEffects(Game& g) const;
    // After the move: repulsion bounce off floors and walls. v0 = velocity at the start of the move.
    void afterMove(Game& g, Vec3 v0, bool jumpHeld, bool duckHeld, float dt);
    int playerBounces = 0;
    float lastBounceSpeed = 0;

    // ---- painted objects (cubes) by entity id
    PaintType objectPaint(int entity) const;
    void paintObject(int entity, PaintType t);   // Erase clears

    // ---- renderer data
    int scale() const { return scale_; }
    int atlasW() const { return aw_; }
    int atlasH() const { return ah_; }
    const std::vector<uint8_t>& atlas() const { return atlas_; }
    const std::vector<PaintFace>& faces() const { return faces_; }
    const std::vector<PaintBlob>& blobs() const { return blobs_; }
    const std::vector<PaintSprayer>& sprayers() const { return sprayers_; }
    PaintSprayer* sprayer(const std::string& name);
    // Dirty rectangle since the last takeDirty() (false: clean). Faces that ever got paint are flagged in painted().
    bool takeDirty(int& x, int& y, int& w, int& h);
    const std::vector<uint8_t>& painted() const { return facePainted_; }   // per faces_ index
    uint32_t paintVersion() const { return version_; }

    // ---- debug / stats
    int splats = 0, blobsSpawned = 0, blobsTeleported = 0, blobsFizzled = 0, blobsWashed = 0;

private:
    int faceAt(Vec3 p, Vec3 n, float tol, std::vector<int>& out) const;
    void cellRange(Vec3 mn, Vec3 mx, int c0[3], int c1[3]) const;
    void markDirty(int x, int y, int w, int h);
    bool texelOf(const PaintFace& f, Vec3 p, float& x, float& y) const;
    void stepBlobs(float dt, Game& g);
    void emit(float dt, Game& g);
    void updateObjects(float dt, Game& g);
    bool paintableMaterial(const std::string& name, MaterialSystem& ms, Vfs& vfs);
    PaintType footPaint(Game& g) const;

    bool enabled_ = false;
    int scale_ = 2, aw_ = 0, ah_ = 0;
    std::vector<uint8_t> atlas_;
    std::vector<PaintFace> faces_;
    std::vector<uint8_t> facePainted_;
    std::vector<int> faceIndex_;               // BSP face -> faces_ index (-1)
    // uniform grid over face bounds
    Vec3 gmin_; float cell_ = 128.f; int gx_ = 0, gy_ = 0, gz_ = 0;
    std::vector<std::vector<int>> grid_;
    int dx0_ = 0, dy0_ = 0, dx1_ = 0, dy1_ = 0; bool dirty_ = false;
    uint32_t version_ = 0;

    std::vector<PaintBlob> blobs_;
    std::vector<PaintSprayer> sprayers_;
    std::unordered_map<int, PaintType> objPaint_;
    struct ObjTrack { PaintType fx = PaintType::None; bool valid = false; };
    std::unordered_map<int, ObjTrack> objTrack_;
    std::unordered_map<std::string, bool> matPaintable_;
    uint32_t rng_ = 0x9E3779B9u;
    float rnd();
    float bounceCool_ = 0;
    bool erasedThisTick_ = false;
    EntitySystem* ents_ = nullptr;
};

} // namespace rf
