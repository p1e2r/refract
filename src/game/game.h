#pragma once
#include "core/vfs.h"
#include "formats/bsp.h"
#include "render/materials.h"
#include "render/world.h"
#include "render/models.h"
#include "render/overlays.h"
#include "render/post.h"
#include "render/sky.h"
#include "render/lights.h"
#include "render/beams.h"
#include "render/particles.h"
#include "render/paint.h"
#include "game/paint/paint.h"
#include "game/turrets/turrets.h"
#include "render/beams.h"
#include "formats/bsp_extra.h"
#include "formats/bsp_tree.h"
#include "game/collision.h"
#include "game/sim.h"
#include "audio/audio.h"
#include <memory>
#include <string>

namespace rf {

class ScriptSystem;   // script/vscript.h
namespace net { class Session; }   // src/net/session.h

struct Settings {
    float fov = 90.f;              // horizontal at 4:3, Source-style
    float sensitivity = 2.5f;
    int portalDepth = 4;           // recursion levels
    bool fullscreen = false;
    bool vsync = true;
    int maxTexDim = 1024;
    float exposure = 1.0f;
    int subtitles = 0;             // closed captions: 0 off, 1 dialog only, 2 all captions (incl. <sfx>)
    bool bloom = true;
    float masterVolume = 1.f, musicVolume = 1.f, voiceVolume = 1.f, effectsVolume = 1.f;   // 0..1
    void applyAudio(Audio* a) const;   // push the volume settings to the audio system
    void load(const std::string& path);
    void save(const std::string& path) const;
};

struct Portal {
    bool placed = false;
    Vec3 o, f, l, u;               // origin, forward (out of surface), left, up
    float open = 0.f;              // open animation 0..1
    Vec3 color;
};

struct Input {
    bool fwd = false, back = false, left = false, right = false, jump = false, duck = false, use = false;
    float mouseDX = 0, mouseDY = 0;
    bool fireBlue = false, fireOrange = false;
};

class Game {
public:
    Game(Vfs& vfs, MaterialSystem& ms) : vfs_(vfs), ms_(ms) {}
    bool loadMap(const std::string& name, std::string& err);   // name without "maps/" and ".bsp"
    void unload();
    void tick(const Input& in, float dt);
    void render(int w, int h);
    void initRender();

    Settings* settings = nullptr;
    bool noclip = false;
    std::string mapName;
    std::string lastMessage; float messageTime = 0;

    // player
    Vec3 origin, velocity;
    float pitch = 0, yaw = 0, roll = 0;
    bool onGround = false, ducked = false;
    Portal portals[4];             // [0],[1] = player 0 (blue/orange); [2],[3] = the co-op partner's pair
    int portalBase = 0;            // first portals[] index of the pair the local gun places (co-op client: 2)
    int teleports = 0;

    // Level transitions (trigger_changelevel). When set, the app loads `pendingLevel` and calls
    // applyLandmark() so the player keeps their position relative to the shared info_landmark.
    std::string pendingLevel, pendingLandmark;
    Vec3 landmarkOffset;
    void applyLandmark(const std::string& landmark, Vec3 offset);

    // Save games (player + portals for now; entity/physics state will be added with the Sim).
    bool saveState(const std::string& path) const;
    static bool readSaveMap(const std::string& path, std::string& map);   // which map a save belongs to
    bool loadState(const std::string& path);                             // call after loadMap(map)

    // ---- co-op (src/net): partner avatar / pings drawn by drawNetOverlays (src/net/net_game.cpp)
    struct NetAvatar { bool active = false; Vec3 origin; float yaw = 0, pitch = 0; bool ducked = false; int index = 1; };
    struct NetPing { Vec3 pos; float timeLeft = 0; int owner = 0; };
    NetAvatar netAvatar;
    std::vector<NetPing> netPings;
    Vec3 viewOffset;               // prediction-error smoothing: added to the camera only
    Vec3 portalColor(int i) const { return portals[i].color; }
    bool project(Vec3 p, int w, int h, float& sx, float& sy) const;   // world -> screen (last frame's camera)
    bool coopSpawn(int player, Vec3& origin, Vec3& angles) const;   // info_coop_spawn #player (or an offset of the start)
    Vec3 eye() const { return origin + Vec3{0, 0, ducked ? 28.f : 64.f}; }
    Vec3 hullMins() const { return {-16, -16, 0}; }
    Vec3 hullMaxs() const { return {16, 16, ducked ? 36.f : 72.f}; }
    bool firePortal(int which, Vec3 start, Vec3 dir);
    void addDebugProp(const std::string& model, Vec3 origin, Vec3 angles, const std::string& seq = "", float cycle = 0, int body = 0, float poseParam = 0, int skin = 0);   // testing aid
    const Bsp& bsp() const { return bsp_; }
    const Collision& collision() const { return col_; }
    Sim& sim() { return sim_; }
    Vfs& vfs() { return vfs_; }
    Audio* audio() { return audio_.get(); }   // sound system (src/audio/audio.h); created in initRender
    ScriptSystem* scripts() { return scripts_.get(); }   // VScript VM for the loaded map (may be null)
    ParticleManager& particles() { return particles_; }  // .pcf effects (src/render/particles.h)
    const WorldRenderer& world() const { return world_; }

    // ---- gels + turrets + player health (src/game/paint, src/game/turrets, src/game/gels.cpp)
    PaintSystem& paint() { return paint_; }
    TurretSystem& turrets() { return turrets_; }
    float health();                // shared with the laser damage in Elements::playerHealth
    bool dead = false;             // dying: movement is frozen until the respawn
    float deadTime = 0;
    int deaths = 0;
    void damagePlayer(float amount, Vec3 fromDir = {});   // turret bullets etc.; lasers write Elements::playerHealth directly
    void respawn();                                        // back to the map's start with full health
    void paintCheckPortals();                              // fizzle portals whose conversion gel was washed off
    void gelScript(const std::string& line);               // test command: "gel <...>" (gels.cpp)
    struct MoveStats { float maxZ = -1e9f, minZ = 1e9f, maxSpeed = 0, maxHSpeed = 0; } stats;   // test aids (script "gel stats")

private:
    friend class net::Session;
    void drawNetOverlays(const Mat4& vp, Vec3 eye, Vec4 clip);   // partner avatar + pings (src/net/net_game.cpp)
    void move(const Input& in, float dt);
    void slideMove(float dt);
    bool stepMove(float dt);
    void categorize();
    void checkTeleport(Vec3 prevCenter);
    Trace traceHull(Vec3 s, Vec3 e) const;
    bool skipForPortal(int brush, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs) const;
    bool fitPortal(int which, Vec3& o, Vec3 f, Vec3 l, Vec3 u, const BspPlane& plane);
    bool surfacePortalable(const Trace& t) const;
    int faceTexinfoAt(Vec3 p, Vec3 n) const;

    void renderLevel(const Mat4& vp, Vec3 eye, Vec3 f, Vec3 l, Vec3 u, Vec4 clip, int level, int fromPortal);
    void drawPortalMesh(int which, const Mat4& vp, Vec4 clip, bool tube, float r, float g, float b, float a, bool rim);
    void fullscreen(float r, float g, float b, float a, bool farDepth);

    Vfs& vfs_;
    MaterialSystem& ms_;
    Bsp bsp_;
    WorldRenderer world_;
    ModelRenderer models_;
    PostFX post_;
    SkyRenderer sky_;
    ParticleManager particles_;
    void registerParticleEntities();   // info_particle_system (game.cpp)
    BeamRenderer beams_;            // lasers, light bridges, funnels (sim_.elements())
    PaintSystem paint_;
    TurretSystem turrets_;
    PaintRenderer paintRender_;
    Vec3 spawnOrigin_; float spawnYaw_ = 0, spawnPitch_ = 0;
    std::vector<DynLight> dynLights_;
    float lastRenderTime_ = 0;
    void renderScene(int w, int h);
    OverlayRenderer overlays_;
    BspExtra extra_;
    BspTree tree_;
    std::vector<ModelInstance> staticProps_;
    std::vector<ModelInstance> simInstances_;
    void refreshSimInstances();
    struct ChangeLevelTrigger { Vec3 mins, maxs; std::string map, landmark; bool enabled = true; bool armed = false; };
    std::vector<ChangeLevelTrigger> changeLevels_;
    void buildChangeLevels();
    void checkChangeLevels();
    void buildStaticProps();
    Vec3 sampleLight(Vec3 p) const;   // linear light below/around a point (from world faces)
    Collision col_;
    Sim sim_;
    std::shared_ptr<ScriptSystem> scripts_;   // VScript (src/script)
    std::unique_ptr<Audio> audio_;
    bool lastUse_ = false;
    Mat4 proj_;
    rhi::Shader* portalProg_ = nullptr;
    rhi::Shader* fsProg_ = nullptr;
    rhi::RenderState rs_;           // current render state (GL-style) for the portal passes
    float time_ = 0;
    bool loaded_ = false;
};

} // namespace rf
