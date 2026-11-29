// Aerial faith plates (clean-room, MIT): trigger_catapult launches the player (playerSpeed) and physics objects
// (physicsSpeed) when they enter it. With a launchTarget the launch velocity is the ballistic solution that lands on
// the target under Portal 2 gravity (600 in/s^2), using the speed as the horizontal speed; without one it launches
// along launchDirection. useThresholdCheck only launches when the entry speed is within
// [1 - lowerThreshold, 1 + upperThreshold] of the launch speed (used to "correct" flings). Fires OnCatapulted.
#include "game/elements/elements.h"
#include "game/game.h"
#include "game/sim.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rf {

namespace {
bool overlap(Vec3 amn, Vec3 amx, Vec3 bmn, Vec3 bmx) {
    return !(amx.x < bmn.x || amn.x > bmx.x || amx.y < bmn.y || amn.y > bmx.y || amx.z < bmn.z || amn.z > bmx.z);
}
}

Vec3 Elements::catapultVelocity(const Catapult& k, Vec3 from, bool player, bool& ok, float* flightTime) const {
    ok = true;
    if (flightTime) *flightTime = 0.5f;
    float speed = player ? k.playerSpeed : k.physicsSpeed;
    if (k.launchTarget.empty()) return k.launchDir * speed;
    auto tgts = sim_->ents.findByName(k.launchTarget);
    if (tgts.empty()) return k.launchDir * speed;
    Vec3 to; std::sscanf(tgts[0]->get("origin").c_str(), "%f %f %f", &to.x, &to.y, &to.z);
    if (!player) to.z += 18.f;   // a cube's centre lands one half-size above the target
    Vec3 d = to - from;
    float h = std::hypot(d.x, d.y);
    const float g = catapult::kGravity;
    if (h < 1.f) {   // straight up: reach the target height (apex)
        float vz = d.z > 0 ? std::sqrt(2.f * g * d.z) : speed;
        if (flightTime) *flightTime = vz / g;
        return {0, 0, vz};
    }
    float T = h / std::max(speed, 1.f);
    Vec3 v{d.x / T, d.y / T, d.z / T + 0.5f * g * T};
    if (!std::isfinite(v.z)) ok = false;
    if (flightTime) *flightTime = T;
    return v;
}

void Elements::tickCatapults(float dt) {
    Sim& S = *sim_; Game& G = *game_;
    Entity* player = S.ents.byId(S.playerEnt_);
    Vec3 pmn = G.origin + G.hullMins(), pmx = G.origin + G.hullMaxs();
    for (Catapult& k : catapults_) {
        Entity* e = S.ents.byId(k.entity);
        if (!e || e->removed) continue;
        k.cooldown = std::max(0.f, k.cooldown - dt);
        int sf = e->spawnflags();
        bool forPlayer = sf == 0 || (sf & 1), forPhys = (sf & 8) != 0;
        auto thresholdOk = [&](Vec3 vel, Vec3 launch) {
            if (!k.useThreshold) return true;
            float want = length(launch), have = length(vel);
            if (want < 1.f) return true;
            float r = have / want;
            return r >= 1.f - k.lowerThreshold && r <= 1.f + k.upperThreshold;
        };
        // player
        bool in = !G.noclip && overlap(pmn, pmx, k.mins, k.maxs);
        if (in && !k.playerInside && e->enabled && forPlayer && k.cooldown <= 0) {
            bool ok; float T = 0;
            Vec3 v = catapultVelocity(k, G.origin, true, ok, &T);
            if (ok && thresholdOk(G.velocity, v)) {
                G.velocity = v; G.onGround = false;
                G.origin.z += 1.f;   // unstick from the plate so the next categorize does not snap back
                // suppress air control for the flight (or the mapper's AirCtrlSupressionTime)
                airSuppress_ = k.airCtrlSuppression > 0 ? k.airCtrlSuppression : T;
                k.cooldown = catapult::kRetouchDelay;
                S.ents.fireOutput(*e, "oncatapulted", player);
            }
        }
        k.playerInside = in;
        // physics objects
        std::vector<int> nowIn;
        for (size_t i = 0; i < S.objs_.size(); i++) {
            const SimObject& o = S.objs_[i];
            int body = S.ost_[i].body;
            if (!o.dynamic || body < 0 || !o.visible || o.carried) continue;
            Vec3 mn, mx; S.phys_->bounds(body, mn, mx);
            if (!overlap(mn, mx, k.mins, k.maxs)) continue;
            nowIn.push_back(o.entity);
            if (std::find(k.objsInside.begin(), k.objsInside.end(), o.entity) != k.objsInside.end()) continue;
            if (!e->enabled || !forPhys) continue;
            bool ok;
            Vec3 c = S.phys_->center(body);
            Vec3 v = catapultVelocity(k, c, false, ok, nullptr);
            if (!ok || !thresholdOk(S.phys_->velocity(body), v)) continue;
            S.phys_->setVelocity(body, v, {});
            S.phys_->wake(body);
            S.ents.fireOutput(*e, "oncatapulted", S.ents.byId(o.entity));
        }
        k.objsInside = nowIn;
    }
}

} // namespace rf
