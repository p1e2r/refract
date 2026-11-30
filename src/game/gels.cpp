// Player health / damage / respawn model, conversion-gel portal upkeep and the "gel" test-script command (clean-room,
// MIT). Gels: src/game/paint, turrets: src/game/turrets. Lasers (Elements) share Elements::playerHealth.
#include "game/game.h"
#include "game/elements/elements.h"
#include "core/log.h"
#include <cmath>
#include <sstream>

namespace rf {

float Game::health() { return sim_.elements().playerHealth; }

void Game::damagePlayer(float amount, Vec3) {
    if (dead || noclip || amount <= 0.f) return;
    Elements& el = sim_.elements();
    el.playerHealth = std::max(0.f, el.playerHealth - amount);
    el.playerHurtAt = el.time();          // regeneration pauses for a few seconds after any damage
}

void Game::respawn() {
    origin = spawnOrigin_; yaw = spawnYaw_; pitch = spawnPitch_;
    velocity = {}; onGround = false; ducked = false;
    for (int k = 0; k < 32; k++) { if (!traceHull(origin, origin).startSolid) break; origin.z += 2; }
    sim_.elements().playerHealth = 100.f;
    dead = false; deadTime = 0;
    lastMessage = "Respawned"; messageTime = 1.5f;
}

// A portal that sits on conversion gel is fizzled when the gel is cleansed (the surface no longer takes portals).
void Game::paintCheckPortals() {
    for (Portal& p : portals) {
        if (!p.placed) continue;
        Trace t = col_.line(p.o + p.f * 4.f, p.o - p.f * 4.f, MASK_PORTALSHOT);
        if (t.fraction >= 1.f || !surfacePortalable(t)) p.placed = false;
    }
}

// "gel ..." script commands (tests): stats / resetstats / splat <type> x y z nx ny nz [r] / query x y z nx ny nz /
// sprayer <name> start|stop / turret <name> [tip] / vel x y z / hurt <n> / blobs / clear
void Game::gelScript(const std::string& line) {
    std::istringstream ss(line);
    std::string c; ss >> c;
    auto type = [](const std::string& s) {
        if (s == "bounce" || s == "repulsion" || s == "blue") return PaintType::Bounce;
        if (s == "speed" || s == "propulsion" || s == "orange") return PaintType::Speed;
        if (s == "portal" || s == "conversion" || s == "white") return PaintType::Portal;
        if (s == "erase" || s == "cleansing" || s == "water") return PaintType::Erase;
        return PaintType::None;
    };
    if (c == "stats") {
        RF_LOG("GEL pos %.1f %.1f %.1f vel %.1f %.1f %.1f ground %d health %.1f dead %d deaths %d maxz %.1f minz %.1f maxspeed %.1f maxhspeed %.1f "
               "bounces %d lastbounce %.1f splats %d blobs %zu spawned %d teleported %d fizzled %d washed %d paintable %d",
               origin.x, origin.y, origin.z, velocity.x, velocity.y, velocity.z, onGround, health(), dead, deaths, stats.maxZ, stats.minZ,
               stats.maxSpeed, stats.maxHSpeed, paint_.playerBounces, paint_.lastBounceSpeed, paint_.splats, paint_.blobs().size(),
               paint_.blobsSpawned, paint_.blobsTeleported, paint_.blobsFizzled, paint_.blobsWashed, paint_.enabled());
    } else if (c == "resetstats") {
        stats = MoveStats{}; stats.maxZ = origin.z; stats.minZ = origin.z;
    } else if (c == "splat") {
        std::string t; Vec3 p, n; float r = 40.f; ss >> t >> p.x >> p.y >> p.z >> n.x >> n.y >> n.z;
        if (!(ss >> r)) r = 40.f;
        int ch = paint_.splat(p, n, r, type(t), 1234);
        RF_LOG("GEL splat %s changed %d", t.c_str(), ch);
    } else if (c == "query") {
        Vec3 p, n; ss >> p.x >> p.y >> p.z >> n.x >> n.y >> n.z;
        RF_LOG("GEL query %s", paintTypeName(paint_.at(p, n)));
    } else if (c == "sprayer") {
        std::string n, a; ss >> n >> a;
        sim_.input(n, a == "stop" ? "StopPaint" : "StartPaint", "");
    } else if (c == "turret") {
        std::string n, a; ss >> n >> a;
        if (a == "tip") { if (!turrets_.tip(n, *this)) RF_LOG("GEL turret %s: not found", n.c_str()); }
        else if (Turret* t = turrets_.find(n)) RF_LOG("GEL turret %s state %s shots %d hits %d health %.1f dead %d",
                                                      n.c_str(), TurretSystem::stateName(t->state), t->shots, t->hits, health(), dead);
        else RF_LOG("GEL turret %s: not found", n.c_str());
    } else if (c == "vel") {
        ss >> velocity.x >> velocity.y >> velocity.z;
    } else if (c == "hurt") {
        float a = 10; ss >> a; damagePlayer(a);
    } else if (c == "blobs") {
        RF_LOG("GEL blobs %zu spawned %d splats %d", paint_.blobs().size(), paint_.blobsSpawned, paint_.splats);
    } else if (c == "clear") {
        paint_.clearAll(); paintCheckPortals();
    } else RF_LOG("GEL unknown command '%s'", c.c_str());
}

} // namespace rf
