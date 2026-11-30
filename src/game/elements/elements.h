#pragma once
// Portal 2 test elements (clean-room, MIT): thermal discouragement beams (lasers) with redirection cubes, relays and
// catchers; hard light bridges; excursion funnels; aerial faith plates. Owned by Sim (Sim::elements()).
//
// Hooks (all called by Sim / Game, see sim.cpp / game.cpp):
//   load(sim)            after Sim::load spawned everything
//   tick(dt)             once per Sim::tick, before the physics step (funnels/catapults set body velocities)
//   traceSolids(...)     from Sim::trace: light bridges are solid for the player (box sweep)
//   playerMove(...)      from Game::move: funnels own the player's velocity, faith-plate flights suppress air control
//   render data          beams()/bridges()/funnels() read by BeamRenderer (src/render/beams.*)
#include "core/math.h"
#include "game/collision.h"
#include "game/elements/bridges.h"
#include "game/elements/catapults.h"
#include "game/elements/funnels.h"
#include "game/elements/lasers.h"
#include <functional>
#include <string>
#include <vector>

namespace rf {

class Sim;
class Game;
struct SimObject;

// Extra trace-mask bit (unused by BSP contents): skip light bridges in Sim::trace (lasers/portal shots pass through).
constexpr uint32_t MASK_RF_NOBRIDGE = 0x80000000u;

// One straight piece of a beam-like element. Beams passing through portals produce several segments.
struct BeamSegment {
    Vec3 a, b;            // start/end (world)
    Vec3 dir;             // normalized b - a
    Vec3 up;              // element "up" through portals (bridge surface normal / funnel reference)
    float length = 0;
    bool viaPortal = false;   // segment starts at a portal exit
    bool endsInPortal = false;
};

class Elements {
public:
    void load(Sim& sim);
    void unload();
    void tick(float dt);
    // Sim::trace hook: merge bridge collisions into `best` (Minkowski box sweep of mins/maxs).
    void traceSolids(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask, Trace& best) const;
    // Game::move hook. Returns true if an excursion funnel moves the player this tick: then `velocity` was replaced
    // and Game just slides. Otherwise may scale `wishSpeed` (air-control suppression after a faith plate launch).
    bool playerMove(Game& g, Vec3 wishVel, float dt, float& wishSpeed);
    // Scripted test commands: "state", "setobj <name> x y z [yaw]", "portal <0|1> x y z pitch yaw", "fired <name> <output>"
    void script(const std::string& line);

    // ---- render data
    const std::vector<Laser>& lasers() const { return lasers_; }
    const std::vector<Bridge>& bridges() const { return bridges_; }
    const std::vector<Funnel>& funnels() const { return funnels_; }
    int loadId() const { return loadId_; }
    float time() const { return time_; }

    // ---- state (tests / HUD)
    float playerHealth = 100.f;
    float playerHurtAt = -100.f;      // time() of the last damage from outside the lasers (turrets): regeneration waits
    int playerLaserHits = 0;          // ticks the player spent in a beam
    bool playerInFunnel() const { return playerFunnel_ >= 0; }

    // ---- shared beam tracing through the game's portal pair
    // Follow a ray from `start` along `dir` through the placed portal pair (max `depth` hops). Fills `out`.
    // hit(s, e) returns the fraction of the first blocker along s..e (1 = none).
    void traceBeam(Vec3 start, Vec3 dir, Vec3 up, int depth, float maxLen, const std::function<float(Vec3, Vec3)>& hit,
                   std::vector<BeamSegment>& out) const;
    // World + solid brush entities + closed chamber doors along a line (lasers, bridges, funnels); returns fraction.
    float lineScene(Vec3 s, Vec3 e) const;

private:
    void spawn();
    void registerInputs();
    // lasers.cpp
    void tickLasers(float dt);
    float laserHitObjects(const Laser& L, Vec3 s, Vec3 e, int ignoreObj, int& hitObj, int& hitCatcher) const;
    // bridges.cpp
    void tickBridges(float dt);
    // funnels.cpp
    void tickFunnels(float dt);
    // catapults.cpp
    void tickCatapults(float dt);
    Vec3 catapultVelocity(const Catapult& c, Vec3 from, bool player, bool& ok, float* flightTime) const;

    int objIndex(int entity) const;
    bool portalPair() const;

    Sim* sim_ = nullptr;
    Game* game_ = nullptr;
    std::vector<Laser> lasers_;
    std::vector<LaserTarget> targets_;    // catchers + relays
    std::vector<Bridge> bridges_;
    std::vector<Funnel> funnels_;
    std::vector<Catapult> catapults_;
    std::vector<int> funnelObjs_;         // SimObject entity ids currently floated by a funnel
    int playerFunnel_ = -1, playerFunnelSeg_ = -1;
    float airSuppress_ = 0;               // seconds of suppressed air control left (faith plate flight)
    float time_ = 0;
    int loadId_ = 0;
};

} // namespace rf
