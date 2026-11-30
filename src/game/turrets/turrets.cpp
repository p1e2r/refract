// Refract floor turret AI (npc_portal_turret_floor), clean-room (MIT).
#include "game/turrets/turrets.h"
#include "game/game.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>

namespace rf {

namespace {
std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
const Vec3 kEyeLocal{12.f, 0.f, 38.f};     // laser / muzzle origin in the turret's model space (base at origin)
constexpr uint32_t kShotMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE | CONTENTS_GRATE;
// Sound names (soundscripts in the user's game files; unknown names are silently skipped by the audio system).
// One table: edit here to change what a turret event plays.
struct { const char* deploy; const char* retire; const char* shoot; const char* empty; const char* ping; const char* die;
         const char* talkDeploy; const char* talkSearch; const char* talkRetire; const char* talkPickup; const char* talkTipped;
         const char* talkDisabled; } constexpr kSnd = {
    "NPC_FloorTurret.Deploy", "NPC_FloorTurret.Retire", "NPC_FloorTurret.Shoot", "NPC_FloorTurret.DryFire", "NPC_FloorTurret.Ping",
    "NPC_FloorTurret.Die", "NPC_FloorTurret.TalkDeploy", "NPC_FloorTurret.TalkSearch", "NPC_FloorTurret.TalkRetire",
    "NPC_FloorTurret.TalkPickup", "NPC_FloorTurret.TalkTipped", "NPC_FloorTurret.TalkDisabled"};

// segment vs AABB, returns entry fraction or -1
float segBox(Vec3 s, Vec3 e, Vec3 mn, Vec3 mx) {
    float t0 = 0, t1 = 1; Vec3 d = e - s;
    for (int a = 0; a < 3; a++) {
        if (std::fabs(d[a]) < 1e-6f) { if (s[a] < mn[a] || s[a] > mx[a]) return -1; continue; }
        float ta = (mn[a] - s[a]) / d[a], tb = (mx[a] - s[a]) / d[a];
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta); t1 = std::min(t1, tb);
        if (t0 > t1) return -1;
    }
    return t0;
}
}

float TurretSystem::rnd() { rng_ = rng_ * 1664525u + 1013904223u; return (rng_ >> 8) / 16777216.f; }

const char* TurretSystem::stateName(Turret::State s) {
    static const char* n[] = {"idle", "deploy", "firing", "search", "retire", "carried", "tipped", "dead"};
    return n[(int)s];
}

Turret* TurretSystem::find(const std::string& name) {
    for (auto& t : turrets_) if (lower(t.name) == lower(name)) return &t;
    return nullptr;
}

void TurretSystem::load(Game& g) {
    unload();
    Sim& sim = g.sim();
    for (const SimObject& o : sim.objects()) {
        if (o.classname != "npc_portal_turret_floor") continue;
        Turret t;
        t.entity = o.entity; t.name = o.targetname;
        Entity* e = sim.ents.byId(o.entity);
        std::string mdl = lower(o.model);
        // defective ("I'm different") turrets: skeleton model, or ModelIndex 1 (assumption, see report)
        t.defective = mdl.find("skeleton") != std::string::npos || mdl.find("defect") != std::string::npos ||
                      (e && e->getInt("modelindex", 0) == 1);
        if (e) {
            t.range = e->getFloat("turretrange", 1024.f);
            t.gagged = e->getInt("gagged", 0) != 0;
        }
        t.aim = o.xf.ax[0];
        turrets_.push_back(t);
    }
    if (turrets_.empty()) return;
    auto byEnt = [this](Entity& e) -> Turret* { for (auto& t : turrets_) if (t.entity == e.id) return &t; return nullptr; };
    EntitySystem& es = sim.ents;
    es.onInput("npc_portal_turret_floor", "depleteammo", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Turret* t = byEnt(e)) t->ammo = false; return true; });
    es.onInput("npc_portal_turret_floor", "restoreammo", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Turret* t = byEnt(e)) t->ammo = true; return true; });
    es.onInput("npc_portal_turret_floor", "enablegagging", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Turret* t = byEnt(e)) t->gagged = true; return true; });
    es.onInput("npc_portal_turret_floor", "disablegagging", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Turret* t = byEnt(e)) t->gagged = false; return true; });
    es.onInput("npc_portal_turret_floor", "selfdestruct", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Turret* t = byEnt(e)) { t->state = Turret::Dead; t->stateT = 0; if (!t->firedDeath) { t->firedDeath = true; e.state["killed"] = 1; } }
        return true; });
    RF_LOG("turrets: %zu floor turrets", turrets_.size());
}

void TurretSystem::sound(Turret& t, const char* name, Game& g) {
    Audio* au = g.audio();
    if (!au) return;
    if (t.gagged && std::string(name).find(".Talk") != std::string::npos) return;
    const SimObject* o = g.sim().objectByEntity(t.entity);
    SoundParams p; p.positional = true; p.pos = o ? o->xf.apply(kEyeLocal) : t.eye; p.entity = t.entity;
    au->play(name, p);
}

void TurretSystem::setState(Turret& t, Turret::State s, Game& g) {
    if (t.state == s) return;
    Turret::State prev = t.state;
    t.state = s; t.stateT = 0;
    const char* anim = nullptr;
    switch (s) {
        case Turret::Deploy: sound(t, kSnd.deploy, g); sound(t, kSnd.talkDeploy, g); anim = "deploy"; break;
        case Turret::Search: sound(t, kSnd.talkSearch, g); break;
        case Turret::Retire: sound(t, kSnd.retire, g); sound(t, kSnd.talkRetire, g); anim = "retract"; break;
        case Turret::Idle: anim = "idle"; break;
        case Turret::Carried: sound(t, kSnd.talkPickup, g); break;
        case Turret::Tipped: sound(t, kSnd.talkTipped, g); break;
        case Turret::Dead: if (prev != Turret::Dead) { sound(t, kSnd.die, g); sound(t, kSnd.talkDisabled, g); } break;
        default: break;
    }
    if (anim) g.sim().setAnimation(t.entity, anim);   // model sequences by name when the model has them (else sequence 0)
}

void TurretSystem::shoot(Turret& t, Vec3 dir, Game& g) {
    t.shots++;
    if (t.defective || !t.ammo) { sound(t, kSnd.empty, g); return; }
    // spread
    Vec3 a = std::fabs(dir.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
    Vec3 r1 = normalize(cross(dir, a)), r2 = cross(r1, dir);
    float sp = std::tan(deg2rad(tune.spreadDeg));
    Vec3 d = normalize(dir + r1 * ((rnd() * 2 - 1) * sp) + r2 * ((rnd() * 2 - 1) * sp));
    const SimObject* o = g.sim().objectByEntity(t.entity);
    Vec3 muzzle = t.eye + (o ? o->xf.ax[1] : Vec3{}) * (t.barrel ? 7.f : -7.f) - Vec3{0, 0, 4};
    t.barrel ^= 1;
    Vec3 end = muzzle + d * 4096.f;
    Trace w = g.collision().line(muzzle, end, kShotMask);
    float best = w.fraction;
    Trace m = g.sim().trace(muzzle, end, {}, {}, kShotMask, t.entity);
    if (m.fraction < best) best = m.fraction;
    bool hitPlayer = false;
    if (!g.dead) {
        float pf = segBox(muzzle, end, g.origin + g.hullMins(), g.origin + g.hullMaxs());
        if (pf >= 0 && pf < best) { best = pf; hitPlayer = true; }
    }
    Vec3 hit = lerp(muzzle, end, best);
    if (hitPlayer) { t.hits++; g.damagePlayer(tune.damage, d); }
    tracers_.push_back({muzzle + d * 10.f, hit, {1.f, 0.85f, 0.5f}, 1.2f, 0.9f, 1});
    tracerLife_.push_back(0.06f);
    sound(t, kSnd.shoot, g);
}

bool TurretSystem::tip(const std::string& name, Game& g) {
    Turret* t = find(name);
    Physics* ph = g.sim().physics();
    int body = t ? g.sim().objectBody(t->entity) : -1;
    if (!t || !ph || body < 0) return false;
    ph->setVelocity(body, ph->velocity(body) + Vec3{0, 0, 40}, Vec3{0, 6.f, 0});   // pitch it over (rad/s)
    ph->wake(body);
    return true;
}

void TurretSystem::think(Turret& t, float dt, Game& g) {
    Sim& sim = g.sim();
    SimObject* o = sim.objectByEntity(t.entity);
    Entity* e = sim.ents.byId(t.entity);
    t.stateT += dt;
    auto die = [&]() {
        if (t.state != Turret::Dead) setState(t, Turret::Dead, g);
        if (!t.firedDeath && e) { t.firedDeath = true; sim.ents.fireOutput(*e, "ondeath", nullptr); }
    };
    if (!o || !o->visible || !e || e->removed) { t.state = Turret::Dead; return; }
    if (o->fade < 1.f) { die(); return; }            // fizzled
    if (e->state.count("killed") && !t.firedDeath) { t.firedDeath = true; sim.ents.fireOutput(*e, "ondeath", nullptr); }
    const Xf& x = o->xf;
    Vec3 fwd = x.ax[0], up = x.ax[2];
    t.eye = x.apply(kEyeLocal);
    Entity* player = sim.ents.byId(sim.playerEntity());

    // pickup (the Sim fires OnPhysGunDrop itself)
    if (o->carried && !t.wasCarried) sim.ents.fireOutput(*e, "onphysgunpickup", player);
    t.wasCarried = o->carried;

    bool tipped = up.z < tune.tipCos && !o->carried;
    if (tipped && t.state != Turret::Tipped && t.state != Turret::Dead) {
        setState(t, Turret::Tipped, g);
        if (!t.firedTipped) { t.firedTipped = true; sim.ents.fireOutput(*e, "ontipped", nullptr); }
    }
    if (t.state == Turret::Dead) return;
    if (t.state == Turret::Tipped) {
        // knocked over: no more shooting; the gun flails about, then the turret shuts down
        float s = t.stateT * 9.f;
        t.aim = normalize(fwd + x.ax[1] * (0.6f * std::sin(s)) + up * (0.35f * std::sin(s * 1.7f)));
        if (t.stateT >= tune.shutdownTime) die();
        return;
    }
    if (o->carried) {
        setState(t, Turret::Carried, g);
        t.aim = normalize(lerp(t.aim, fwd, std::min(1.f, dt * 6.f)));
        return;
    }
    if (t.state == Turret::Carried) setState(t, Turret::Idle, g);

    // --- senses: player inside the forward cone, in range, with line of sight
    bool sees = false;
    Vec3 target = g.origin + Vec3{0, 0, g.ducked ? 24.f : 40.f};
    if (e->enabled && !g.dead && !g.noclip) {
        Vec3 d = target - t.eye;
        float dist = length(d);
        if (dist > 1 && dist <= t.range && dot(d / dist, fwd) >= tune.coneCos) {
            Trace w = g.collision().line(t.eye, target, kShotMask);
            Trace m = sim.trace(t.eye, target, {}, {}, kShotMask, t.entity);
            sees = w.fraction >= 0.999f && m.fraction >= 0.999f;
        }
    }
    if (sees) { t.seenT += dt; t.lostT = 0; } else { t.lostT += dt; t.seenT = 0; }
    Vec3 l = x.ax[1];
    Vec3 desired = fwd;
    switch (t.state) {
        case Turret::Idle:   // scan: sweep the view cone slowly left and right
            desired = normalize(fwd + l * (0.45f * std::sin(t.stateT * 0.9f)));
            if (sees) setState(t, Turret::Deploy, g);
            break;
        case Turret::Deploy:
            desired = sees ? normalize(target - t.eye) : fwd;
            if (t.stateT >= tune.deployTime) { setState(t, sees ? Turret::Firing : Turret::Search, g); t.fireT = 0; }
            break;
        case Turret::Firing:
            desired = normalize(target - t.eye);
            if (t.lostT > tune.loseTime) { setState(t, Turret::Search, g); break; }
            t.fireT -= dt;
            while (t.fireT <= 0) { t.fireT += tune.fireInterval; shoot(t, t.aim, g); }
            break;
        case Turret::Search:
            desired = normalize(fwd + l * (0.6f * std::sin(t.stateT * 2.2f)) + up * (0.1f * std::sin(t.stateT * 3.1f)));
            if (sees) { setState(t, Turret::Firing, g); t.fireT = 0; }
            else if (t.stateT > tune.searchTime) setState(t, Turret::Retire, g);
            break;
        case Turret::Retire:
            if (sees) setState(t, Turret::Deploy, g);
            else if (t.stateT > 0.6f) setState(t, Turret::Idle, g);
            break;
        default: break;
    }
    float k = std::min(1.f, tune.aimRate * dt);
    t.aim = normalize(lerp(t.aim, desired, k));
}

void TurretSystem::tick(float dt, Game& g) {
    beams_.clear();
    for (size_t i = 0; i < tracers_.size();) {
        tracerLife_[i] -= dt;
        if (tracerLife_[i] <= 0) { tracers_.erase(tracers_.begin() + i); tracerLife_.erase(tracerLife_.begin() + i); } else i++;
    }
    for (Turret& t : turrets_) {
        think(t, dt, g);
        if (t.state == Turret::Dead) continue;
        // laser sight (dim while scanning, flickers when tipped)
        Vec3 end = t.eye + t.aim * 2048.f;
        Trace w = g.collision().line(t.eye, end, kShotMask);
        float f = w.fraction;
        Trace m = g.sim().trace(t.eye, end, {}, {}, kShotMask, t.entity);
        if (m.fraction < f) f = m.fraction;
        if (!g.dead) { float pf = segBox(t.eye, end, g.origin + g.hullMins(), g.origin + g.hullMaxs()); if (pf >= 0 && pf < f) f = pf; }
        t.laserEnd = lerp(t.eye, end, f);
        float alpha = t.state == Turret::Idle ? 0.35f : t.state == Turret::Tipped ? (std::fmod(t.stateT * 7.f, 1.f) < 0.5f ? 0.7f : 0.1f) : 0.85f;
        beams_.push_back({t.eye + t.aim * 2.f, t.laserEnd, {1.f, 0.05f, 0.02f}, 0.7f, alpha, 0});
    }
    beams_.insert(beams_.end(), tracers_.begin(), tracers_.end());
}

} // namespace rf
