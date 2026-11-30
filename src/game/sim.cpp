// Refract gameplay simulation (clean-room, MIT): brush movers, triggers, buttons, cubes, chamber doors,
// map-placed portals and fizzlers, driven by the entity I/O system and Jolt physics.
#include "game/sim.h"
#include "game/game.h"
#include "game/elements/elements.h"
#include "formats/bsp_extra.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rf {

namespace {
std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
bool boxOverlap(Vec3 amn, Vec3 amx, Vec3 bmn, Vec3 bmx) {
    return !(amx.x < bmn.x || amn.x > bmx.x || amx.y < bmn.y || amn.y > bmx.y || amx.z < bmn.z || amn.z > bmx.z);
}
Vec3 parseVec(const std::string& s, Vec3 def = {}) {
    Vec3 v; return std::sscanf(s.c_str(), "%f %f %f", &v.x, &v.y, &v.z) == 3 ? v : def;
}
constexpr float kCubeHalf = 18.f;     // weighted cube collision half-size (inches)
constexpr float kCubeMass = 40.f;
}

// ------------------------------------------------------------------ internal component types
struct Sim::Mover {
    int ent = 0, model = 0;
    enum Kind { Door, Linear, Rotating, Static } kind = Static;
    Xf base;                      // closed transform
    Vec3 moveDir;                 // linear: direction * distance
    Vec3 axis{0, 0, 1};           // rotating: axis
    float degrees = 90;           // rotating: open angle
    float speed = 100;            // in/s or deg/s
    float pos = 0, target = 0;    // 0 closed .. 1 open
    bool locked = false, solid = true, visible = true, firedFull = true;
    int body = -1;
    std::vector<int> brushes;
    Xf current() const {
        if (kind == Linear || kind == Door) { Xf x = base; x.o = base.o + moveDir * pos; return x; }
        if (kind == Rotating) { Xf r = Xf::axisAngle(axis, degrees * pos); Xf x = base * r; return x; }
        return base;
    }
    float travel() const { return kind == Rotating ? std::fabs(degrees) : length(moveDir); }
};

struct Sim::Trig {
    int ent = 0, model = 0;
    Vec3 mins, maxs;
    bool once = false, fired = false, playerInside = false, playerInside2 = false;
    std::vector<int> objsInside;   // entity ids
    bool cleanser = false, teleport = false;
};

struct Sim::Button {
    int obj = -1;          // objs_ index
    bool floor = true;     // floor button (weight) vs pedestal (use)
    bool pressed = false;
    float resetTimer = 0, delay = 1.f;
    bool cubeOnly = false, ballOnly = false;
};

Sim::Sim() : elements_(std::make_unique<Elements>()) {}
Sim::~Sim() = default;

// ------------------------------------------------------------------ load
Xf Sim::entityXf(const Entity& e) const {
    return Xf::fromAngles(parseVec(e.get("origin")), parseVec(e.get("angles")));
}

void Sim::unload() {
    elements_->unload();
    movers_.clear(); trigs_.clear(); buttons_.clear(); objs_.clear(); ost_.clear(); anim_.clear();
    brushOut_.clear(); portals_.clear(); fizzOut_.clear(); modelToMover_.clear();
    ents.clear(); phys_.reset(); carried_ = -1; carried1_ = -1; remote = NetPlayer{}; playerPortalBase_ = 0; bsp_ = nullptr; game_ = nullptr; time_ = 0;
    pendingLevelChange.clear();
}

void Sim::load(const Bsp& bsp, const BspExtra* extra, Game& game) {
    unload();
    bsp_ = &bsp; game_ = &game;
    phys_ = std::make_unique<Physics>();
    phys_->buildWorld(bsp);
    ents.log = [](const std::string& s) { RF_LOG("io: %s", s.c_str()); };
    ents.load(bsp.entities);
    Entity* pl = ents.spawn("player", "!player");
    playerEnt_ = pl ? pl->id : 0;
    modelToMover_.assign(bsp.models.size(), -1);
    registerInputs();
    spawnAll();
    RF_LOG("sim: %zu movers, %zu triggers, %zu buttons, %zu objects, %zu map portals", movers_.size(), trigs_.size(),
           buttons_.size(), objs_.size(), portals_.size());
    elements_->load(*this);
    (void)extra;
}

void Sim::spawnAll() {
    bool hasGunPickup = false;
    for (Entity& e : ents.all()) {
        const std::string& c = e.classname;
        std::string mdl = e.get("model");
        int model = (mdl.size() > 1 && mdl[0] == '*') ? std::atoi(mdl.c_str() + 1) : -1;
        if (model > 0 && model < (int)bsp_->models.size()) {
            Xf xf = entityXf(e);
            bool isTrigger = c.rfind("trigger_", 0) == 0 || c == "func_noportal_volume" || c == "func_portal_bumper"
                          || c == "func_portal_detector" || c == "func_clip_vphysics" || c == "func_areaportal" || c == "func_occluder";
            if (isTrigger) {
                auto t = std::make_unique<Trig>();
                t->ent = e.id; t->model = model;
                t->mins = bsp_->models[model].mins + xf.o; t->maxs = bsp_->models[model].maxs + xf.o;
                t->once = c == "trigger_once";
                t->cleanser = c == "trigger_portal_cleanser";
                t->teleport = c == "trigger_teleport";
                e.enabled = e.getInt("startdisabled", 0) == 0;
                if (t->cleanser) fizzOut_.push_back({e.id, e.targetname, t->mins, t->maxs, e.enabled});
                trigs_.push_back(std::move(t));
                brushOut_.push_back({model, e.id, c, e.targetname, xf, xf.toMat4(), false, false});
                continue;
            }
            auto m = std::make_unique<Mover>();
            m->ent = e.id; m->model = model; m->base = xf;
            for (int i = 0; i < (int)bsp_->brushModel.size(); i++) if (bsp_->brushModel[i] == model) m->brushes.push_back(i);
            Vec3 size = bsp_->models[model].maxs - bsp_->models[model].mins;
            if (c == "func_door" || c == "func_movelinear" || c == "func_water_analog") {
                m->kind = c == "func_door" ? Mover::Door : Mover::Linear;
                Vec3 md = parseVec(e.get("movedir"));
                Vec3 f, l, u; angleVectors(md.x, md.y, f, l, u);
                if (c == "func_door") {
                    float lip = e.getFloat("lip", 0);
                    float dist = std::fabs(f.x) * size.x + std::fabs(f.y) * size.y + std::fabs(f.z) * size.z - lip;
                    m->moveDir = f * dist;
                } else m->moveDir = f * e.getFloat("movedistance", 100);
                m->speed = e.getFloat("speed", 100);
                bool startOpen = c == "func_door" ? (e.spawnflags() & 1) != 0 : e.getFloat("startposition", 0) > 0.5f;
                m->pos = m->target = startOpen ? 1.f : 0.f;
                if (c == "func_movelinear") m->pos = m->target = e.getFloat("startposition", 0);
            } else if (c == "func_door_rotating" || c == "func_rotating") {
                m->kind = Mover::Rotating;
                int sf = e.spawnflags();
                m->axis = (sf & 64) ? Vec3{1, 0, 0} : (sf & 128) ? Vec3{0, 1, 0} : Vec3{0, 0, 1};
                m->degrees = e.getFloat("distance", 90) * ((sf & 2) ? -1.f : 1.f);
                m->speed = e.getFloat("speed", 100);
            } else m->kind = Mover::Static;
            m->visible = !(c == "func_brush" && e.getInt("startdisabled", 0));
            m->solid = m->visible && e.getInt("solidity", 0) != 1 && c != "func_illusionary";
            m->body = phys_->addBrushModel(*bsp_, model, m->current());
            if (m->body >= 0 && !m->solid) phys_->setEnabled(m->body, false);
            modelToMover_[model] = (int)movers_.size();
            e.userdata = m.get();
            brushOut_.push_back({model, e.id, c, e.targetname, m->current(), m->current().toMat4(), m->visible, m->solid});
            movers_.push_back(std::move(m));
            continue;
        }

        // ---- model-based entities
        auto addObj = [&](const char* defModel, bool dynamic) -> int {
            SimObject o; ObjState st;
            o.entity = e.id; o.classname = c; o.targetname = e.targetname;
            o.model = lower(e.get("model", defModel));
            o.xf = entityXf(e); o.mat = o.xf.toMat4();
            o.skin = e.getInt("skin", 0); o.dynamic = dynamic;
            objs_.push_back(o); ost_.push_back(st);
            return (int)objs_.size() - 1;
        };
        if (c == "prop_weighted_cube" || c == "prop_physics" || c == "prop_physics_override" || c == "prop_physics_multiplayer") {
            int i = addObj(c == "prop_weighted_cube" ? "models/props/metal_box.mdl" : "", true);
            SimObject& o = objs_[i];
            o.halfExtents = {kCubeHalf, kCubeHalf, kCubeHalf};
            Xf bx = o.xf; bx.o = o.xf.o + o.xf.ax[2] * kCubeHalf;   // entity origin sits at the cube's base
            ost_[i].body = phys_->addBox(bx, o.halfExtents, kCubeMass);
            ost_[i].cubeType = e.getInt("cubetype", 0);
            ost_[i].baseSkin = o.skin;
        } else if (c == "npc_portal_turret_floor") {   // AI lives in src/game/turrets; here: physics body, carry, fizzling
            int i = addObj("models/npcs/turret/turret.mdl", true);
            SimObject& o = objs_[i];
            o.halfExtents = {12, 12, 30};
            Xf bx = o.xf; bx.o = o.xf.o + o.xf.ax[2] * o.halfExtents.z;
            ost_[i].body = phys_->addBox(bx, o.halfExtents, 30.f);
        } else if (c == "prop_floor_button" || c == "prop_under_floor_button" || c == "prop_floor_cube_button" || c == "prop_floor_ball_button") {
            int i = addObj(c == "prop_floor_button" ? "models/props/portal_button.mdl" : "", false);
            auto b = std::make_unique<Button>(); b->obj = i; b->floor = true;
            b->cubeOnly = c == "prop_floor_cube_button"; b->ballOnly = c == "prop_floor_ball_button";
            ost_[i].buttonIdx = (int)buttons_.size();
            buttons_.push_back(std::move(b));
        } else if (c == "prop_button" || c == "prop_under_button") {
            int i = addObj(c == "prop_button" ? "models/props/switch001.mdl" : "", false);
            auto b = std::make_unique<Button>(); b->obj = i; b->floor = false; b->delay = e.getFloat("delay", 1.f);
            ost_[i].buttonIdx = (int)buttons_.size();
            buttons_.push_back(std::move(b));
        } else if (c == "prop_testchamber_door") {
            int i = addObj("models/props/portal_door_combined.mdl", false);
            SimObject& o = objs_[i];
            o.halfExtents = {4, 64, 64};
            Xf bx = o.xf; bx.o = o.xf.o + o.xf.ax[2] * 64.f;
            ost_[i].staticBody = phys_->addStaticBox(bx, o.halfExtents);
            ost_[i].openTarget = 0;
        } else if (c == "prop_dynamic" || c == "prop_dynamic_override" || c == "prop_static_override") {
            addObj("", false);
        } else if (c == "prop_portal") {
            SimPortal p; p.entity = e.id; p.targetname = e.targetname;
            p.linkage = e.getInt("linkagegroupid", 0); p.which = e.getInt("portaltwo", 0) ? 1 : 0;
            Xf x = entityXf(e); p.o = x.o; p.f = x.ax[0]; p.l = x.ax[1]; p.u = x.ax[2];
            p.active = e.getInt("activated", 0) != 0;
            portals_.push_back(p);
        } else if (c == "weapon_portalgun") {
            hasGunPickup = true;
            canFire[0] = e.getInt("canfireportal1", 1) != 0; canFire[1] = e.getInt("canfireportal2", 1) != 0;
            addObj("models/weapons/w_portalgun.mdl", false);
        }
    }
    // A map that contains a portal gun pickup starts without one.
    hasPortalGun = !hasGunPickup;
    portalGunPickup_ = hasGunPickup;
    syncPortals();
}

// ------------------------------------------------------------------ inputs
void Sim::registerInputs() {
    auto moverOf = [](Entity& e) { return static_cast<Mover*>(e.userdata); };
    auto setTarget = [this, moverOf](Entity& e, float t, Entity* act) {
        Mover* m = moverOf(e); if (!m || m->locked) return;
        if (m->target == t) return;
        m->target = t; m->firedFull = false;
        ents.fireOutput(e, t > m->pos ? "onopen" : "onclose", act);
    };
    for (const char* cls : {"func_door", "func_door_rotating", "func_movelinear"}) {
        ents.onInput(cls, "open", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) { setTarget(e, 1, a); return true; });
        ents.onInput(cls, "close", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) { setTarget(e, 0, a); return true; });
        ents.onInput(cls, "toggle", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) {
            if (Mover* m = moverOf(e)) setTarget(e, m->target > 0.5f ? 0.f : 1.f, a); return true; });
        ents.onInput(cls, "lock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Mover* m = moverOf(e)) m->locked = true; return true; });
        ents.onInput(cls, "unlock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { if (Mover* m = moverOf(e)) m->locked = false; return true; });
        ents.onInput(cls, "setposition", [=](EntitySystem&, Entity& e, const std::string& p, Entity* a, Entity*) { setTarget(e, std::clamp((float)std::atof(p.c_str()), 0.f, 1.f), a); return true; });
        ents.onInput(cls, "setspeed", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) { if (Mover* m = moverOf(e)) m->speed = (float)std::atof(p.c_str()); return true; });
    }
    auto brushToggle = [this, moverOf](Entity& e, bool on) {
        Mover* m = moverOf(e); if (!m) return;
        m->visible = on; m->solid = on && e.getInt("solidity", 0) != 1;
        if (m->body >= 0) phys_->setEnabled(m->body, m->solid);
    };
    ents.onInput("func_brush", "enable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { brushToggle(e, true); return true; });
    ents.onInput("func_brush", "disable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { brushToggle(e, false); return true; });
    ents.onInput("func_brush", "toggle", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Mover* m = moverOf(e)) brushToggle(e, !m->visible); return true; });

    // chamber doors
    auto doorObj = [this](Entity& e) { return objIndexByEntity(e.id); };
    ents.onInput("prop_testchamber_door", "open", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) {
        int i = doorObj(e); if (i >= 0 && ost_[i].openTarget < 1) { ost_[i].openTarget = 1; ents.fireOutput(e, "onopen", a); } return true; });
    ents.onInput("prop_testchamber_door", "close", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) {
        int i = doorObj(e); if (i >= 0 && ost_[i].openTarget > 0) { ost_[i].openTarget = 0; ents.fireOutput(e, "onclose", a); } return true; });
    ents.onInput("prop_testchamber_door", "lock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = doorObj(e); if (i >= 0) ost_[i].locked = true; return true; });
    ents.onInput("prop_testchamber_door", "unlock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = doorObj(e); if (i >= 0) ost_[i].locked = false; return true; });

    // cubes
    for (const char* cls : {"prop_weighted_cube", "prop_physics", "prop_physics_override"}) {
        ents.onInput(cls, "dissolve", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = objIndexByEntity(e.id); if (i >= 0) dissolve(i, false); return true; });
        ents.onInput(cls, "silentdissolve", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = objIndexByEntity(e.id); if (i >= 0) dissolve(i, true); return true; });
        ents.onInput(cls, "wake", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = objIndexByEntity(e.id); if (i >= 0 && ost_[i].body >= 0) phys_->wake(ost_[i].body); return true; });
    }
    // buttons
    ents.onInput("prop_button", "press", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) {
        int i = objIndexByEntity(e.id); if (i < 0 || ost_[i].locked) return true;
        Button& b = *buttons_[ost_[i].buttonIdx];
        if (!b.pressed) { b.pressed = true; b.resetTimer = b.delay; objs_[i].activated = true; ents.fireOutput(e, "onpressed", a); }
        return true; });
    ents.onInput("prop_button", "lock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = objIndexByEntity(e.id); if (i >= 0) ost_[i].locked = true; return true; });
    ents.onInput("prop_button", "unlock", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = objIndexByEntity(e.id); if (i >= 0) ost_[i].locked = false; return true; });

    // map-placed portals
    auto portalIdx = [this](Entity& e) { for (size_t i = 0; i < portals_.size(); i++) if (portals_[i].entity == e.id) return (int)i; return -1; };
    ents.onInput("prop_portal", "setactivatedstate", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) { int i = portalIdx(e); if (i >= 0) setPortalState(i, std::atoi(p.c_str()) != 0); return true; });
    ents.onInput("prop_portal", "open", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = portalIdx(e); if (i >= 0) setPortalState(i, true); return true; });
    ents.onInput("prop_portal", "fizzle", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { int i = portalIdx(e); if (i >= 0) setPortalState(i, false); return true; });

    // fizzlers
    auto fizz = [this](Entity& e, bool on) { e.enabled = on; for (auto& f : fizzOut_) if (f.entity == e.id) f.enabled = on; };
    ents.onInput("trigger_portal_cleanser", "enable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { fizz(e, true); return true; });
    ents.onInput("trigger_portal_cleanser", "disable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { fizz(e, false); return true; });

    // teleport + level change
    ents.onInput("point_teleport", "teleport", [=](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity* c) {
        for (Entity* t : ents.findByName(e.get("target"), a, c, &e)) teleportEntity(*t, parseVec(e.get("origin")), nullptr, false);
        return true; });
    ents.onInput("point_changelevel", "changelevel", [=](EntitySystem&, Entity&, const std::string& p, Entity*, Entity*) {
        pendingLevelChange = p; return true; });
    ents.onInput("trigger_changelevel", "changelevel", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        pendingLevelChange = e.get("map"); return true; });
    // portal gun permissions
    ents.onInput("weapon_portalgun", "enableportal1", [=](EntitySystem&, Entity&, const std::string&, Entity*, Entity*) { canFire[0] = true; return true; });
    ents.onInput("weapon_portalgun", "enableportal2", [=](EntitySystem&, Entity&, const std::string&, Entity*, Entity*) { canFire[1] = true; return true; });
    registerAnimInputs();
}

// ------------------------------------------------------------------ helpers
int Sim::objIndexByEntity(int id) const { for (size_t i = 0; i < objs_.size(); i++) if (objs_[i].entity == id) return (int)i; return -1; }
int Sim::moverIndexByEntity(int id) const { for (size_t i = 0; i < movers_.size(); i++) if (movers_[i]->ent == id) return (int)i; return -1; }
int Sim::objectBody(int id) const { int i = objIndexByEntity(id); return i >= 0 ? ost_[i].body : -1; }
SimObject* Sim::objectByEntity(int id) { int i = objIndexByEntity(id); return i >= 0 ? &objs_[i] : nullptr; }
const SimObject* Sim::findObject(const std::string& tn) const { for (auto& o : objs_) if (lower(o.targetname) == lower(tn)) return &o; return nullptr; }
Mat4 Sim::brushModelTransform(int model) const {
    if (model > 0 && model < (int)modelToMover_.size() && modelToMover_[model] >= 0) return movers_[modelToMover_[model]]->current().toMat4();
    return Mat4{};
}
bool Sim::moverPosition(const std::string& tn, float& pos) const {
    for (auto& m : movers_) { const Entity* e = const_cast<EntitySystem&>(ents).byId(m->ent); if (e && lower(e->targetname) == lower(tn)) { pos = m->pos; return true; } }
    return false;
}
void Sim::input(const std::string& t, const std::string& in, const std::string& p, float d) { ents.sendInput(t, in, p, d, nullptr, nullptr); }

void Sim::setPortalState(int idx, bool active) {
    SimPortal& p = portals_[idx];
    p.active = active;
    if (Entity* e = ents.byId(p.entity)) ents.fireOutput(*e, active ? "onplacedsuccessfully" : "onfizzled", nullptr);
    syncPortals();
}

// Linkage group 0 map portals drive the game's portal pair.
void Sim::syncPortals() {
    if (!game_) return;
    for (auto& p : portals_) {
        if (p.linkage != 0) continue;
        Portal& g = game_->portals[p.which];
        if (p.active) { g.placed = true; g.o = p.o; g.f = p.f; g.l = p.l; g.u = p.u; g.open = std::max(g.open, 0.01f); }
        else if (g.placed && length(g.o - p.o) < 1.f) g.placed = false;
    }
}

void Sim::teleportEntity(Entity& t, Vec3 pos, const Vec3* ang, bool keepVel) {
    if (t.id == playerEnt_ && game_) {
        game_->origin = pos; if (!keepVel) game_->velocity = {};
        if (ang) { game_->pitch = ang->x; game_->yaw = ang->y; }
        return;
    }
    int i = objIndexByEntity(t.id);
    if (i >= 0) setObject(objs_[i].targetname, &pos, keepVel ? nullptr : &pos /*placeholder*/);
}

bool Sim::setObject(const std::string& tn, const Vec3* pos, const Vec3* vel) {
    for (size_t i = 0; i < objs_.size(); i++) {
        if (lower(objs_[i].targetname) != lower(tn)) continue;
        if (pos) { objs_[i].xf.o = *pos; if (ost_[i].body >= 0) { Xf x = objs_[i].xf; x.o = *pos + x.ax[2] * kCubeHalf; phys_->setTransform(ost_[i].body, x); } }
        if (vel && vel != pos && ost_[i].body >= 0) phys_->setVelocity(ost_[i].body, *vel, {});
        return true;
    }
    return false;
}
Vec3 Sim::objectVelocity(const std::string& tn) const {
    for (size_t i = 0; i < objs_.size(); i++) if (lower(objs_[i].targetname) == lower(tn) && ost_[i].body >= 0) return phys_->velocity(ost_[i].body);
    return {};
}

void Sim::dissolve(int i, bool silent) {
    if (ost_[i].dissolveT >= 0) return;
    if (carried_ == i) dropCarried(false);
    ost_[i].dissolveT = 0;
    if (!silent) if (Entity* e = ents.byId(objs_[i].entity)) ents.fireOutput(*e, "onfizzled", nullptr);
}

bool Sim::passesFilter(const Entity& t, Entity* activator) {
    int sf = t.spawnflags();
    bool isPlayer = activator && activator->id == playerEnt_;
    if (isPlayer) return (sf & 1) != 0 || sf == 0;      // "clients"
    return (sf & 8) != 0;                                // "physics objects"
}

bool Sim::overlapsTrigger(const Trig& t, Vec3 mn, Vec3 mx) const { return boxOverlap(mn, mx, t.mins, t.maxs); }

// ------------------------------------------------------------------ queries for Game
Trace Sim::traceModel(int mi, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask) const {
    const Mover& m = *movers_[mi];
    Xf x = m.current();
    // brushes are stored at the model's compile position; brush-entity models are relative to the entity origin
    Vec3 ls = x.invApply(s), le = x.invApply(e);
    Trace t = game_->collision().traceBrushes(m.brushes, ls, le, mins, maxs, mask);
    t.end = s + (e - s) * t.fraction;
    if (t.fraction < 1) t.normal = normalize(x.rotate(t.normal));
    return t;
}

Trace Sim::trace(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask, int ignore) const {
    Trace best; best.end = e;
    for (size_t i = 0; i < movers_.size(); i++) {
        const Mover& m = *movers_[i];
        if (!m.solid || m.ent == ignore) continue;
        Trace t = traceModel((int)i, s, e, mins, maxs, mask);
        if (t.startSolid && !t.allSolid) t.startSolid = false;   // grazing start: let the world trace decide
        if (t.allSolid || t.fraction < best.fraction) { best = t; best.brush = -2 - (int)i; }
    }
    // solid objects as boxes (cubes, closed chamber doors)
    for (size_t i = 0; i < objs_.size(); i++) {
        const SimObject& o = objs_[i];
        if (o.entity == ignore || !o.visible || (int)i == carried_) continue;
        if (o.halfExtents.x <= 0) continue;
        if (o.classname == "prop_testchamber_door" && o.open > 0.6f) continue;
        Vec3 c = o.dynamic && ost_[i].body >= 0 ? phys_->center(ost_[i].body) : o.xf.o + o.xf.ax[2] * o.halfExtents.z;
        Vec3 he = o.classname == "prop_testchamber_door"
                ? Vec3{std::fabs(o.xf.ax[0].x) * 4 + std::fabs(o.xf.ax[1].x) * 64, std::fabs(o.xf.ax[0].y) * 4 + std::fabs(o.xf.ax[1].y) * 64, 64}
                : o.halfExtents;
        Vec3 bmn = c - he - maxs, bmx = c + he - mins;   // Minkowski-expanded box
        // slab test along s->e
        float t0 = 0, t1 = 1; Vec3 d = e - s; int axis = -1; float sign = 0;
        bool hit = true;
        for (int a = 0; a < 3 && hit; a++) {
            if (std::fabs(d[a]) < 1e-6f) { if (s[a] < bmn[a] || s[a] > bmx[a]) hit = false; continue; }
            float ta = (bmn[a] - s[a]) / d[a], tb = (bmx[a] - s[a]) / d[a];
            float sgn = -1; if (ta > tb) { std::swap(ta, tb); sgn = 1; }
            if (ta > t0) { t0 = ta; axis = a; sign = sgn; }
            t1 = std::min(t1, tb);
            if (t0 > t1) hit = false;
        }
        if (!hit || axis < 0) continue;
        float f = std::max(0.f, t0 - 0.001f);
        if (f < best.fraction) {
            best = Trace{}; best.fraction = f; best.end = s + d * f;
            best.normal = {}; best.normal[axis] = sign; best.brush = -1000 - (int)i;
        }
    }
    elements_->traceSolids(s, e, mins, maxs, mask, best);   // hard light bridges
    return best;
}

bool Sim::blocksPortal(Vec3 pos, Vec3 normal) const {
    for (auto& t : trigs_) {
        const Entity* e = const_cast<EntitySystem&>(ents).byId(t->ent);
        if (!e || !e->enabled) continue;
        if (e->classname != "func_noportal_volume" && e->classname != "func_portal_bumper") continue;
        if (boxOverlap(pos - Vec3{1, 1, 1}, pos + Vec3{1, 1, 1}, t->mins, t->maxs)) return true;
    }
    (void)normal;
    return false;
}

// ------------------------------------------------------------------ use / carry
bool Sim::use(Vec3 eye, Vec3 dir) {
    if (carried_ >= 0) { dropCarried(); return true; }
    // nearest usable object along the view ray within reach
    int best = -1; float bestT = 96.f;
    for (size_t i = 0; i < objs_.size(); i++) {
        const SimObject& o = objs_[i];
        bool cube = o.dynamic && ost_[i].body >= 0 && ost_[i].dissolveT < 0;
        bool button = ost_[i].buttonIdx >= 0 && !buttons_[ost_[i].buttonIdx]->floor;
        if (!cube && !button) continue;
        Vec3 c = cube ? phys_->center(ost_[i].body) : o.xf.o + o.xf.ax[2] * 40.f;
        float t = dot(c - eye, dir);
        if (t < 0 || t > bestT) continue;
        float miss = length(eye + dir * t - c);
        if (miss > (cube ? 28.f : 24.f)) continue;
        // line of sight against the world
        if (game_->collision().line(eye, c, MASK_PLAYERSOLID).fraction < 0.95f) continue;
        best = (int)i; bestT = t;
    }
    if (best < 0) return false;
    if (ost_[best].buttonIdx >= 0) { input(objs_[best].targetname.empty() ? "" : objs_[best].targetname, "press", "");
        if (objs_[best].targetname.empty()) if (Entity* e = ents.byId(objs_[best].entity)) { Button& b = *buttons_[ost_[best].buttonIdx];
            if (!b.pressed) { b.pressed = true; b.resetTimer = b.delay; objs_[best].activated = true; ents.fireOutput(*e, "onpressed", ents.byId(playerEnt_)); } }
        return true; }
    carried_ = best;
    objs_[best].carried = true;
    phys_->setGravityFactor(ost_[best].body, 0);
    if (Entity* e = ents.byId(objs_[best].entity)) ents.fireOutput(*e, "onplayerpickup", ents.byId(playerEnt_));
    return true;
}

void Sim::dropCarried(bool fire) {
    if (carried_ < 0) return;
    int i = carried_; carried_ = -1;
    objs_[i].carried = false;
    if (ost_[i].body >= 0) phys_->setGravityFactor(ost_[i].body, 1);
    if (fire) if (Entity* e = ents.byId(objs_[i].entity)) ents.fireOutput(*e, "onphysgundrop", ents.byId(playerEnt_));
}

void Sim::onPlayerTeleported(int) {}

void Sim::updateCarry(float dt) {
    if (carried_ < 0) return;
    int i = carried_;
    Vec3 f, l, u; angleVectors(game_->pitch, game_->yaw, f, l, u);
    Vec3 eye = game_->eye();
    Vec3 target = eye + f * 64.f;
    Trace t = game_->collision().line(eye, target, MASK_PLAYERSOLID);
    if (t.fraction < 1) target = eye + f * std::max(24.f, 64.f * t.fraction - kCubeHalf);
    Vec3 c = phys_->center(ost_[i].body);
    if (length(c - eye) > 160.f) { dropCarried(); return; }   // snagged on something
    Vec3 v = (target - c) * std::min(1.f / std::max(dt, 1e-3f), 15.f);
    if (objs_[i].classname == "npc_portal_turret_floor") {   // a carried turret stays upright (keeps its heading)
        Vec3 fw = phys_->transform(ost_[i].body).ax[0];
        Xf up = Xf::fromAngles(c, Vec3{0, rad2deg(std::atan2(fw.y, fw.x)), 0});
        phys_->setTransform(ost_[i].body, up);
    }
    phys_->setVelocity(ost_[i].body, v + game_->velocity * 0.5f, {});
    phys_->wake(ost_[i].body);
}

// ------------------------------------------------------------------ per-tick updates
void Sim::updateMovers(float dt) {
    for (auto& mp : movers_) {
        Mover& m = *mp;
        if (m.kind == Mover::Static) continue;
        if (m.pos != m.target) {
            float step = m.speed * dt / std::max(1.f, m.travel());
            if (m.pos < m.target) m.pos = std::min(m.target, m.pos + step); else m.pos = std::max(m.target, m.pos - step);
        }
        if (m.pos == m.target && !m.firedFull) {
            m.firedFull = true;
            if (Entity* e = ents.byId(m.ent)) ents.fireOutput(*e, m.pos >= 0.999f ? "onfullyopen" : "onfullyclosed", nullptr);
        }
        if (m.body >= 0) phys_->moveKinematic(m.body, m.current(), dt);
    }
    for (auto& b : brushOut_) {
        int mi = b.model < (int)modelToMover_.size() ? modelToMover_[b.model] : -1;
        if (mi < 0) continue;
        b.xf = movers_[mi]->current(); b.mat = b.xf.toMat4();
        b.visible = movers_[mi]->visible; b.solid = movers_[mi]->solid;
    }
}

void Sim::pushPlayerByMovers() {
    // ride platforms / get pushed out of closing movers
    Vec3 mn = game_->hullMins(), mx = game_->hullMaxs();
    for (size_t i = 0; i < movers_.size(); i++) {
        if (!movers_[i]->solid || movers_[i]->kind == Mover::Static) continue;
        Trace t = traceModel((int)i, game_->origin, game_->origin, mn, mx, MASK_PLAYERSOLID);
        if (!t.startSolid && !t.allSolid) continue;
        for (int k = 1; k <= 24; k++) {
            Vec3 tryp = game_->origin + Vec3{0, 0, 2.f * k};
            if (!traceModel((int)i, tryp, tryp, mn, mx, MASK_PLAYERSOLID).startSolid) { game_->origin = tryp; break; }
        }
    }
}

void Sim::updatePhysics(float dt) {
    std::vector<PhysPortalPair> pairs;
    for (int k = 0; k < 4; k += 2) {   // one pair per player (co-op: portals[2], [3] belong to player 1)
        if (!(game_->portals[k].placed && game_->portals[k + 1].placed)) continue;
        const Portal& a = game_->portals[k]; const Portal& b = game_->portals[k + 1];
        pairs.push_back({{a.o, a.f, a.l, a.u}, {b.o, b.f, b.l, b.u}});
    }
    phys_->setPortals(pairs);
    phys_->step(dt);
}

void Sim::updateObjects(float dt) {
    for (size_t i = 0; i < objs_.size(); i++) {
        SimObject& o = objs_[i]; ObjState& st = ost_[i];
        if (st.body >= 0) {
            Vec3 c = phys_->center(st.body);
            // physics body is centered; the model origin is at the cube's base
            o.xf = Xf::fromAngles({}, {});
            Vec3 mn, mx; phys_->bounds(st.body, mn, mx);
            o.xf.o = c - Vec3{0, 0, kCubeHalf};
            o.mat = o.xf.toMat4();
            if (o.classname == "npc_portal_turret_floor") {   // turrets keep their physics orientation (tipping over)
                o.xf = phys_->transform(st.body); o.xf.o = c - o.xf.ax[2] * o.halfExtents.z; o.mat = o.xf.toMat4();
            }
        }
        if (st.dissolveT >= 0) {
            st.dissolveT += dt;
            o.fade = std::max(0.f, 1.f - st.dissolveT);
            if (st.dissolveT >= 1.f && o.visible) {
                o.visible = false;
                if (st.body >= 0) { phys_->removeBody(st.body); st.body = -1; }
                if (Entity* e = ents.byId(o.entity)) e->removed = true;
            }
        }
        if (o.classname == "prop_testchamber_door") {
            float prev = o.open;
            if (o.open < st.openTarget) o.open = std::min(st.openTarget, o.open + dt * 1.5f);
            else if (o.open > st.openTarget) o.open = std::max(st.openTarget, o.open - dt * 1.5f);
            if (st.staticBody >= 0) phys_->setEnabled(st.staticBody, o.open < 0.6f);
            if (prev < 1 && o.open >= 1) if (Entity* e = ents.byId(o.entity)) ents.fireOutput(*e, "onfullyopen", nullptr);
            if (prev > 0 && o.open <= 0) if (Entity* e = ents.byId(o.entity)) ents.fireOutput(*e, "onfullyclosed", nullptr);
            o.sequence = st.openTarget > 0.5f ? "open" : "close";
        }
    }
}

void Sim::updateButtons(float dt) {
    Entity* player = ents.byId(playerEnt_);
    for (auto& bp : buttons_) {
        Button& b = *bp;
        SimObject& o = objs_[b.obj];
        Entity* e = ents.byId(o.entity);
        if (!e) continue;
        if (b.floor) {
            Vec3 c = o.xf.o;
            bool down = false;
            Entity* who = nullptr;
            if (!b.cubeOnly && !b.ballOnly) {
                Vec3 p = game_->origin;
                if (std::hypot(p.x - c.x, p.y - c.y) < 40.f && p.z > c.z - 8 && p.z < c.z + 24 && game_->onGround) { down = true; who = player; }
                if (!down && remote.active) { Vec3 q = remote.origin; if (std::hypot(q.x - c.x, q.y - c.y) < 40.f && q.z > c.z - 8 && q.z < c.z + 24 && remote.onGround) { down = true; who = ents.byId(remote.entity); } }
            }
            for (size_t k = 0; k < objs_.size() && !down; k++) {
                if (!objs_[k].dynamic || ost_[k].body < 0 || objs_[k].carried) continue;
                Vec3 cc = phys_->center(ost_[k].body);
                if (std::hypot(cc.x - c.x, cc.y - c.y) < 40.f && cc.z > c.z && cc.z < c.z + 48) { down = true; who = ents.byId(objs_[k].entity); objs_[k].activated = true; }
            }
            if (down != b.pressed) {
                b.pressed = down; o.activated = down;
                ents.fireOutput(*e, down ? "onpressed" : "onunpressed", who);
            }
            o.open += ((down ? 1.f : 0.f) - o.open) * std::min(1.f, dt * 10.f);
        } else if (b.pressed) {
            b.resetTimer -= dt;
            if (b.resetTimer <= 0) { b.pressed = false; o.activated = false; ents.fireOutput(*e, "onbuttonreset", nullptr); }
        }
    }
}

void Sim::updateTriggers(float dt) {
    Entity* player = ents.byId(playerEnt_);
    Vec3 pmn = game_->origin + game_->hullMins(), pmx = game_->origin + game_->hullMaxs();
    for (auto& tp : trigs_) {
        Trig& t = *tp;
        Entity* e = ents.byId(t.ent);
        if (!e || e->removed) continue;
        for (auto& f : fizzOut_) if (f.entity == t.ent) f.enabled = e->enabled;
        if (!e->enabled || e->classname == "func_noportal_volume" || e->classname == "func_portal_bumper") { t.playerInside = false; continue; }
        // player
        bool in = overlapsTrigger(t, pmn, pmx);
        if (in && !t.playerInside) {
            if (t.cleanser) {
                const int pb = playerPortalBase_;
                bool any = game_->portals[pb].placed || game_->portals[pb + 1].placed;
                game_->portals[pb].placed = game_->portals[pb + 1].placed = false;
                if (any) ents.fireOutput(*e, "onfizzle", player);
                if (carried_ >= 0) dissolve(carried_, false);
            }
            if (passesFilter(*e, player) && !(t.once && t.fired)) {
                ents.fireOutput(*e, "onstarttouch", player);
                ents.fireOutput(*e, "ontrigger", player);
                if (t.teleport) {
                    for (Entity* d : ents.findByName(e->get("target"), player, e, e)) teleportEntity(*player, parseVec(d->get("origin")), nullptr, false);
                }
                // touch-based trigger_changelevel is handled by Game (it arms the trigger so maps don't ping-pong)
                if (t.once) { t.fired = true; e->enabled = false; }
            }
        } else if (!in && t.playerInside && passesFilter(*e, player)) ents.fireOutput(*e, "onendtouch", player);
        t.playerInside = in;
        // physics objects
        std::vector<int> nowInside;
        for (size_t k = 0; k < objs_.size(); k++) {
            if (!objs_[k].dynamic || ost_[k].body < 0 || !objs_[k].visible) continue;
            Vec3 mn, mx; phys_->bounds(ost_[k].body, mn, mx);
            if (!overlapsTrigger(t, mn, mx)) continue;
            nowInside.push_back(objs_[k].entity);
            if (t.cleanser) { dissolve((int)k, false); continue; }
            if (std::find(t.objsInside.begin(), t.objsInside.end(), objs_[k].entity) == t.objsInside.end()) {
                Entity* oe = ents.byId(objs_[k].entity);
                if (passesFilter(*e, oe)) { ents.fireOutput(*e, "onstarttouch", oe); if (!(t.once && t.fired)) ents.fireOutput(*e, "ontrigger", oe); if (t.once) t.fired = true; }
            }
        }
        t.objsInside = nowInside;
    }
}

void Sim::tick(float dt) {
    if (!phys_ || !game_) return;
    if (netClient) { netClientTick(dt); return; }   // co-op client: state comes from snapshots (sim_net.inc)
    time_ += dt;
    // portal gun pickup: walking over a weapon_portalgun gives the gun
    if (portalGunPickup_ && !hasPortalGun) {
        for (auto& o : objs_) if (o.classname == "weapon_portalgun" && o.visible && length(o.xf.o - game_->origin) < 48.f) {
            hasPortalGun = true; o.visible = false;
            if (Entity* e = ents.byId(o.entity)) ents.fireOutput(*e, "onplayerpickup", ents.byId(playerEnt_));
        }
    }
    updateMovers(dt);
    pushPlayerByMovers();
    updateCarry(dt);
    netRemotePre(dt);      // co-op: the remote player's mover push + carry (sim_net.inc)
    elements_->tick(dt);   // lasers, light bridges, funnels, faith plates (set body velocities before the step)
    updatePhysics(dt);
    updateObjects(dt);
    updateButtons(dt);
    animTick(dt);
    updateTriggers(dt);
    netRemotePost(dt);     // co-op: the remote player's triggers
    ents.update(dt);
    syncPortals();
}

// --- scripting hooks (VScript, src/script/vscript_game.cpp)
bool Sim::scriptSetOrigin(int entity, Vec3 pos) {
    int i = objIndexByEntity(entity);
    if (i >= 0) {
        objs_[i].xf.o = pos; objs_[i].mat = objs_[i].xf.toMat4();
        if (ost_[i].body >= 0) { Xf x = objs_[i].xf; x.o = pos + x.ax[2] * kCubeHalf; phys_->setTransform(ost_[i].body, x); phys_->wake(ost_[i].body); }
        return true;
    }
    int m = moverIndexByEntity(entity);
    if (m >= 0) { movers_[m]->base.o = pos; return true; }
    return false;
}
bool Sim::scriptSetAngles(int entity, Vec3 ang) {
    int i = objIndexByEntity(entity);
    if (i >= 0) {
        objs_[i].xf = Xf::fromAngles(objs_[i].xf.o, ang); objs_[i].mat = objs_[i].xf.toMat4();
        if (ost_[i].body >= 0) { Xf x = objs_[i].xf; x.o = objs_[i].xf.o + x.ax[2] * kCubeHalf; phys_->setTransform(ost_[i].body, x); }
        return true;
    }
    int m = moverIndexByEntity(entity);
    if (m >= 0) { movers_[m]->base = Xf::fromAngles(movers_[m]->base.o, ang); return true; }
    return false;
}
bool Sim::scriptSetVelocity(int entity, Vec3 vel) {
    int i = objIndexByEntity(entity);
    if (i < 0 || ost_[i].body < 0) return false;
    phys_->setVelocity(ost_[i].body, vel, {}); phys_->wake(ost_[i].body);
    return true;
}
bool Sim::scriptGetVelocity(int entity, Vec3& vel) const {
    int i = objIndexByEntity(entity);
    if (i < 0 || ost_[i].body < 0) return false;
    vel = phys_->velocity(ost_[i].body);
    return true;
}
bool Sim::scriptAddObject(int entity) {
    Entity* e = ents.byId(entity);
    if (!e || objIndexByEntity(entity) >= 0) return false;
    SimObject o; o.entity = e->id; o.classname = e->classname; o.targetname = e->targetname;
    o.model = lower(e->get("model"));
    o.xf = Xf::fromAngles(e->origin, e->angles); o.mat = o.xf.toMat4();
    o.skin = e->getInt("skin", 0);
    objs_.push_back(o); ost_.push_back(ObjState{});
    return true;
}
bool Sim::scriptSetModel(int entity, const std::string& model) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    objs_[i].model = lower(model);
    return true;
}
bool Sim::scriptRemove(int entity) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    if (carried_ == i) dropCarried(false);
    objs_[i].visible = false;
    if (ost_[i].body >= 0) { phys_->removeBody(ost_[i].body); ost_[i].body = -1; }
    if (ost_[i].staticBody >= 0) phys_->setEnabled(ost_[i].staticBody, false);
    return true;
}

// --- animation hooks
Sim::AnimState& Sim::animOf(int i) {
    if (anim_.size() < objs_.size()) anim_.resize(objs_.size());
    AnimState& a = anim_[(size_t)i];
    if (!a.init) {
        a.init = true;
        SimObject& o = objs_[(size_t)i];
        if (Entity* e = ents.byId(o.entity)) {
            o.body = e->getInt("body", o.body);
            if (o.defaultAnim.empty()) o.defaultAnim = e->get("defaultanim", "");
        }
        if (o.sequence.empty()) o.sequence = o.defaultAnim;
    }
    return a;
}

static bool isFloorButtonClass(const std::string& c) {
    return c == "prop_floor_button" || c == "prop_under_floor_button" || c == "prop_floor_cube_button" || c == "prop_floor_ball_button";
}

void Sim::animTick(float dt) {
    for (size_t i = 0; i < objs_.size(); i++) {
        SimObject& o = objs_[i];
        AnimState& a = animOf((int)i);
        bool door = o.classname == "prop_testchamber_door", btn = isFloorButtonClass(o.classname);
        if (btn) o.sequence = o.activated ? "down" : "up";
        if (o.sequence != a.last) {
            a.last = o.sequence;
            o.sequenceTime = (a.fresh && (door || btn)) ? 1e6f : 0.f;   // doors/buttons start at rest, not mid-animation
        }
        a.fresh = false;
        o.sequenceTime += dt;
        if (!o.defaultAnim.empty() && o.sequence != o.defaultAnim && animInfo) {
            float dur = 0; bool loop = false;
            if (animInfo(o, o.sequence, dur, loop) && !loop && o.sequenceTime >= dur) {
                o.sequence = o.defaultAnim; a.last = o.sequence; o.sequenceTime = 0;
            }
        }
    }
}

bool Sim::setAnimation(int entity, const std::string& seq) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    animOf(i);
    objs_[(size_t)i].sequence = seq;
    anim_[(size_t)i].last = seq; objs_[(size_t)i].sequenceTime = 0;   // restart even when the name is unchanged
    return true;
}
bool Sim::setDefaultAnimation(int entity, const std::string& seq) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    animOf(i);
    SimObject& o = objs_[(size_t)i];
    bool wasDefault = o.sequence == o.defaultAnim;
    o.defaultAnim = seq;
    if (wasDefault) { o.sequence = seq; anim_[(size_t)i].last = seq; o.sequenceTime = 0; }
    return true;
}
bool Sim::setBodyValue(int entity, int body) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    animOf(i);
    objs_[(size_t)i].body = body; objs_[(size_t)i].bodyGroups.clear();
    return true;
}
bool Sim::setBodygroup(int entity, int group, int value) {
    int i = objIndexByEntity(entity);
    if (i < 0) return false;
    animOf(i);
    auto& v = objs_[(size_t)i].bodyGroups;
    for (auto& p : v) if (p.first == group) { p.second = value; return true; }
    v.emplace_back(group, value);
    return true;
}

void Sim::registerAnimInputs() {
    for (const char* cls : {"prop_dynamic", "prop_dynamic_override", "prop_static_override", "prop_testchamber_door", "prop_physics",
                            "prop_physics_override", "prop_floor_button", "prop_button", "prop_under_button", "prop_under_floor_button",
                            "prop_weighted_cube"}) {
        ents.onInput(cls, "setanimation", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) { setAnimation(e.id, p); return true; });
        ents.onInput(cls, "setdefaultanimation", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) { setDefaultAnimation(e.id, p); return true; });
        ents.onInput(cls, "setbodygroup", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) { setBodyValue(e.id, std::atoi(p.c_str())); return true; });
    }
}

} // namespace rf

#include "game/sim_net.inc"   // co-op support (src/net)
