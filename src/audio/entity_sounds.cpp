// Entity sounds (clean-room, MIT). See entity_sounds.h.
#include "audio/entity_sounds.h"
#include "audio/audio.h"
#include "audio/default_sounds.h"
#include "audio/mixer.h"
#include "audio/soundscripts.h"
#include "core/log.h"
#include "formats/keyvalues.h"
#include "game/game.h"
#include "game/sim.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <unordered_map>

namespace rf {

namespace {

using audio::lowerStr;

// ambient_generic spawnflags
constexpr int kAmbEverywhere = 1, kAmbStartSilent = 16, kAmbNotLooped = 32;

struct Ambient {
    int ent = 0;
    std::string sound;
    float volume = 1, pitch = 1, soundlevel = 0;
    bool everywhere = false, autoStart = false;
    float fadeIn = 0, fadeOut = 0;
    std::string sourceEntity;   // SourceEntityName: follow this entity
    SoundHandle h = 0;
};

struct Scape {
    int ent = 0;
    std::string name;
    Vec3 pos;
    float radius = 128;
    bool triggerable = false;
    std::string positionNames[8];
};

struct SurfaceProp { std::string base, stepLeft, stepRight; };

struct ObjState { bool init = false, activated = false, carried = false, visible = true; float open = 0, fade = 1; int dir = 0; };
struct MoverState { bool init = false; Vec3 o, ax0; bool moving = false; SoundHandle loop = 0; float still = 0; };

struct State {
    Audio* audio = nullptr;
    Sim* sim = nullptr;
    bool first = true;
    std::vector<Ambient> ambients;
    std::unordered_map<int, size_t> ambByEnt;
    std::vector<Scape> scapes;
    int currentScape = -1;
    int triggeredScape = -1;   // env_soundscape_triggerable activated by a trigger_soundscape
    float scapeTimer = 0;
    std::unordered_map<int, ObjState> objs;
    std::unordered_map<int, MoverState> movers;
    // player
    bool prevGround = true; float prevVz = 0; float stepDist = 0; bool stepLeft = false; int teleports = 0;
    // portals
    bool portalPlaced[2] = {false, false}; Vec3 portalPos[2]; SoundHandle portalLoop[2] = {0, 0};
    std::unordered_map<int, bool> mapPortals;
    // footstep materials
    std::unordered_map<std::string, SurfaceProp> surfaceProps; bool surfacePropsLoaded = false;
    std::unordered_map<int, std::pair<std::string, std::string>> stepByTexinfo;
};

std::unordered_map<Game*, std::unique_ptr<State>>& states() { static auto* m = new std::unordered_map<Game*, std::unique_ptr<State>>(); return *m; }
State* stateOf(Game& g) { auto it = states().find(&g); return it == states().end() ? nullptr : it->second.get(); }

Vec3 entityPos(Sim& sim, Entity& e) {
    for (const SimObject& o : sim.objects()) if (o.entity == e.id) return o.xf.o;
    for (const SimBrushModel& b : sim.brushModels()) if (b.entity == e.id) return b.xf.apply({0, 0, 0});
    return e.origin;
}
Vec3 namedPos(Sim& sim, const std::string& name, bool& found) {
    found = false;
    if (name.empty()) return {};
    auto v = sim.ents.findByName(name);
    if (v.empty()) return {};
    found = true;
    return entityPos(sim, *v[0]);
}

// ------------------------------------------------------------------ ambient_generic
void ambientPlay(State& s, Ambient& a, float fadeIn) {
    if (a.sound.empty()) return;
    if (a.h) { s.audio->stop(a.h); a.h = 0; }
    SoundParams p;
    p.volume = a.volume;
    p.pitch = a.pitch;
    p.entity = a.ent;
    p.fadeIn = fadeIn;
    if (!a.everywhere) {
        p.positional = true;
        p.soundlevel = a.soundlevel;
        Entity* e = s.sim->ents.byId(a.ent);
        bool f = false;
        Vec3 src = namedPos(*s.sim, a.sourceEntity, f);
        p.pos = f ? src : (e ? entityPos(*s.sim, *e) : Vec3{});
    } else p.soundlevel = 0;
    a.h = s.audio->play(a.sound, p);
}
void ambientStop(State& s, Ambient& a, float fadeOut) {
    if (!a.h) return;
    if (fadeOut > 0) s.audio->fadeTo(a.h, 0.f, fadeOut, true);
    else s.audio->stop(a.h);
    a.h = 0;
}

Ambient* ambientOf(Entity& e) {
    for (auto& [g, st] : states()) {
        auto it = st->ambByEnt.find(e.id);
        if (it != st->ambByEnt.end()) return &st->ambients[it->second];
    }
    return nullptr;
}
State* stateOfEntity(Entity& e) {
    for (auto& [g, st] : states()) if (st->ambByEnt.count(e.id)) return st.get();
    return nullptr;
}

// ------------------------------------------------------------------ footsteps (material -> $surfaceprop -> step sounds)
void loadSurfaceProps(State& s, Vfs& vfs) {
    s.surfacePropsLoaded = true;
    std::vector<std::string> files;
    if (auto t = vfs.readText("scripts/surfaceproperties_manifest.txt")) {
        KV root = parseKeyValues(*t);
        for (const KV& top : root.children) for (const KV& c : top.children) if (lowerStr(c.key) == "file") files.push_back(c.value);
    } else files.push_back("scripts/surfaceproperties.txt");
    for (auto& f : files) {
        auto t = vfs.readText(f);
        if (!t) continue;
        KV root = parseKeyValues(*t);
        for (const KV& e : root.children) {
            if (!e.isBlock) continue;
            SurfaceProp sp;
            sp.base = lowerStr(e.get("base")); sp.stepLeft = e.get("stepleft"); sp.stepRight = e.get("stepright");
            s.surfaceProps[lowerStr(e.key)] = sp;
        }
    }
}
std::pair<std::string, std::string> stepSoundsFor(State& s, const std::string& prop) {
    std::string cur = lowerStr(prop.empty() ? "default" : prop);
    std::string l, r;
    for (int depth = 0; depth < 8 && (l.empty() || r.empty()); depth++) {
        auto it = s.surfaceProps.find(cur);
        if (it == s.surfaceProps.end()) { if (cur == "default") break; cur = "default"; continue; }
        if (l.empty()) l = it->second.stepLeft;
        if (r.empty()) r = it->second.stepRight;
        if (it->second.base.empty() || it->second.base == cur) { if (cur == "default") break; cur = "default"; }
        else cur = it->second.base;
    }
    return {l, r};
}
std::string materialSurfaceProp(Vfs& vfs, std::string name, int depth = 0) {
    if (depth > 4) return "";
    name = normalizePath(name);
    if (name.rfind("materials/", 0) != 0) name = "materials/" + name;
    if (name.size() < 4 || name.substr(name.size() - 4) != ".vmt") name += ".vmt";
    auto t = vfs.readText(name);
    if (!t) return "";
    KV root = parseKeyValues(*t);
    if (root.children.empty()) return "";
    const KV& m = root.children[0];
    std::string sp = m.get("$surfaceprop");
    if (!sp.empty()) return sp;
    if (lowerStr(m.key) == "patch") {
        for (const char* blk : {"replace", "insert"})
            if (const KV* b = m.find(blk)) { std::string v = b->get("$surfaceprop"); if (!v.empty()) return v; }
        std::string inc = m.get("include");
        if (!inc.empty()) return materialSurfaceProp(vfs, inc, depth + 1);
    }
    return "";
}

void footstep(State& s, Game& g, Vfs* vfs, float volume) {
    std::string snd;
    if (vfs) {
        Trace t = g.collision().line(g.origin + Vec3{0, 0, 2}, g.origin - Vec3{0, 0, 24}, MASK_PLAYERSOLID);
        if (t.fraction < 1 && t.texinfo >= 0) {
            auto it = s.stepByTexinfo.find(t.texinfo);
            if (it == s.stepByTexinfo.end()) {
                if (!s.surfacePropsLoaded) loadSurfaceProps(s, *vfs);
                std::string prop = materialSurfaceProp(*vfs, g.bsp().texName(t.texinfo));
                it = s.stepByTexinfo.emplace(t.texinfo, stepSoundsFor(s, prop)).first;
            }
            snd = s.stepLeft ? it->second.first : it->second.second;
        }
    }
    Vec3 feet = g.origin;
    if (!snd.empty() && s.audio->hasSound(snd)) {
        SoundParams p; p.positional = true; p.pos = feet; p.volume = volume;
        s.audio->play(snd, p);
    } else playDefaultSound(*s.audio, s.stepLeft ? DefaultSound::FootstepLeft : DefaultSound::FootstepRight, &feet, -1, volume);
    s.stepLeft = !s.stepLeft;
}

bool isFloorButton(const std::string& c) {
    return c == "prop_floor_button" || c == "prop_floor_cube_button" || c == "prop_floor_ball_button" || c == "prop_under_floor_button";
}

} // namespace


void clearEntitySounds(Game& game) { states().erase(&game); }

void registerEntitySounds(Sim& sim, Audio& audio, Game& game) {
    auto st = std::make_unique<State>();
    State& s = *st;
    s.audio = &audio; s.sim = &sim;
    static bool overridesLoaded = false;   // <data folder>/default_sounds.txt (optional, see default_sounds.h)
    if (!overridesLoaded) {
        overridesLoaded = true;
        if (char* pp = SDL_GetPrefPath("p1e2r", "Refract")) { loadDefaultSoundOverrides(std::string(pp) + "default_sounds.txt"); SDL_free(pp); }
    }
    resetDefaultSounds();
    for (Entity& e : sim.ents.all()) {
        if (e.removed) continue;
        if (e.classname == "ambient_generic") {
            Ambient a;
            a.ent = e.id;
            a.sound = e.get("message");
            int sf = e.spawnflags();
            float health = e.kv.count("health") ? e.getFloat("health", 10) : 10.f;
            a.volume = std::clamp(health / 10.f, 0.f, 1.f);
            a.pitch = std::clamp(e.getFloat("pitch", 100) / 100.f, 0.05f, 2.55f);
            a.everywhere = (sf & kAmbEverywhere) != 0;
            float radius = e.getFloat("radius", 1250);
            a.soundlevel = audio::soundlevelForRadius(radius > 0 ? radius : 1250);
            a.autoStart = !(sf & kAmbStartSilent) && !(sf & kAmbNotLooped);
            a.fadeIn = e.getFloat("fadeinsecs", 0);
            a.fadeOut = e.getFloat("fadeoutsecs", 0);
            a.sourceEntity = e.get("sourceentityname");
            s.ambByEnt[e.id] = s.ambients.size();
            s.ambients.push_back(a);
        } else if (e.classname == "env_soundscape" || e.classname == "env_soundscape_triggerable") {
            Scape sc;
            sc.ent = e.id;
            sc.name = e.get("soundscape");
            sc.pos = e.origin;
            sc.radius = e.kv.count("radius") ? e.getFloat("radius", 128) : 128.f;
            sc.triggerable = e.classname == "env_soundscape_triggerable";
            for (int i = 0; i < 8; i++) sc.positionNames[i] = e.get("position" + std::to_string(i));
            s.scapes.push_back(sc);
        }
    }
    // ambient_generic inputs (handlers are keyed by class+input, so re-registering per map replaces them)
    auto amb = [](Entity& e, auto fn) { State* st = stateOfEntity(e); Ambient* a = ambientOf(e); if (st && a) fn(*st, *a); return true; };
    sim.ents.onInput("ambient_generic", "playsound", [amb](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        return amb(e, [](State& st, Ambient& a) { ambientPlay(st, a, a.fadeIn); }); });
    sim.ents.onInput("ambient_generic", "stopsound", [amb](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        return amb(e, [](State& st, Ambient& a) { ambientStop(st, a, a.fadeOut); }); });
    sim.ents.onInput("ambient_generic", "togglesound", [amb](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        return amb(e, [](State& st, Ambient& a) { if (a.h && st.audio->playing(a.h)) ambientStop(st, a, a.fadeOut); else ambientPlay(st, a, a.fadeIn); }); });
    sim.ents.onInput("ambient_generic", "volume", [amb](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
        float v = std::clamp((float)std::atof(p.c_str()) / 10.f, 0.f, 1.f);
        return amb(e, [v](State& st, Ambient& a) {
            a.volume = v;
            if (!a.h) return;
            if (v <= 0) ambientStop(st, a, 0); else st.audio->setVolume(a.h, v);
        }); });
    sim.ents.onInput("ambient_generic", "pitch", [amb](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
        float v = std::clamp((float)std::atof(p.c_str()) / 100.f, 0.05f, 2.55f);
        return amb(e, [v](State& st, Ambient& a) { a.pitch = v; if (a.h) st.audio->setPitch(a.h, v); }); });
    sim.ents.onInput("ambient_generic", "fadein", [amb](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
        float t = std::max(0.f, (float)std::atof(p.c_str()));
        return amb(e, [t](State& st, Ambient& a) { ambientPlay(st, a, std::max(t, 0.01f)); }); });
    sim.ents.onInput("ambient_generic", "fadeout", [amb](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
        float t = std::max(0.f, (float)std::atof(p.c_str()));
        return amb(e, [t](State& st, Ambient& a) { ambientStop(st, a, std::max(t, 0.01f)); }); });

    // env_soundscape_triggerable is activated by trigger_soundscape ("soundscape" = its targetname) touch.
    audio.occluded = [&game](Vec3 a, Vec3 b) { return game.collision().line(a, b, CONTENTS_SOLID).fraction < 0.98f; };
    audio.setSoundscape("");
    for (int i = 0; i < 8; i++) audio.setSoundscapePosition(i, nullptr);
    s.teleports = game.teleports;
    s.prevGround = true;
    int namb = (int)s.ambients.size(), nsc = (int)s.scapes.size();
    states()[&game] = std::move(st);
    if (namb || nsc) RF_LOG("audio: %d ambient_generic, %d env_soundscape", namb, nsc);
}

void entitySoundsPortalShot(Game& game, int which, bool placed) {
    State* s = stateOf(game);
    if (!s) return;
    if (!game.sim().hasPortalGun || !game.sim().canFire[which & 1]) return;
    playDefaultSound(*s->audio, which ? DefaultSound::PortalGunFireOrange : DefaultSound::PortalGunFireBlue);
    if (!placed) playDefaultSound(*s->audio, DefaultSound::PortalInvalidSurface, nullptr, -1, 0.8f);
}

void entitySoundsUseDenied(Game& game) {
    if (State* s = stateOf(game)) playDefaultSound(*s->audio, DefaultSound::UseDenied);
}

void updateEntitySounds(Game& g, float dt) {
    State* sp = stateOf(g);
    if (!sp) return;
    State& s = *sp;
    Audio& au = *s.audio;
    Sim& sim = *s.sim;
    // listener = camera
    {
        Vec3 f, l, u; angleVectors(g.pitch, g.yaw, f, l, u);
        au.setListener(g.eye(), f, u);
    }
    // ---- ambient_generic: autostart on the first tick, follow moving sources, stop when killed
    for (Ambient& a : s.ambients) {
        Entity* e = sim.ents.byId(a.ent);
        if (!e || e->removed) { if (a.h) ambientStop(s, a, 0); continue; }
        if (s.first && a.autoStart) ambientPlay(s, a, a.fadeIn);
        if (a.h && !a.everywhere) {
            if (!au.playing(a.h)) { a.h = 0; continue; }
            bool f = false;
            Vec3 p = namedPos(sim, a.sourceEntity, f);
            au.setPosition(a.h, f ? p : entityPos(sim, *e));
        }
    }
    s.first = false;

    // ---- soundscapes
    s.scapeTimer -= dt;
    if (!s.scapes.empty() && s.scapeTimer <= 0) {
        s.scapeTimer = 0.25f;
        Vec3 eye = g.eye();
        // trigger_soundscape: player inside -> its env_soundscape_triggerable becomes active
        for (const SimBrushModel& b : sim.brushModels()) {
            if (b.classname != "trigger_soundscape") continue;
            Entity* te = sim.ents.byId(b.entity);
            if (!te || !te->enabled || b.model <= 0 || b.model >= (int)g.bsp().models.size()) continue;
            const BspModel& m = g.bsp().models[b.model];
            Vec3 lo = b.xf.apply(m.mins), hi = b.xf.apply(m.maxs);
            Vec3 mn = vmin(lo, hi), mx = vmax(lo, hi);
            Vec3 o = g.origin;
            if (o.x < mn.x || o.y < mn.y || o.z + 36 < mn.z || o.x > mx.x || o.y > mx.y || o.z > mx.z) continue;
            std::string target = lowerStr(te->get("soundscape"));
            for (int i = 0; i < (int)s.scapes.size(); i++) {
                Entity* se = sim.ents.byId(s.scapes[i].ent);
                if (s.scapes[i].triggerable && se && lowerStr(se->targetname) == target) s.triggeredScape = i;
            }
        }
        int best = -1; float bestD = 1e30f;
        for (int i = 0; i < (int)s.scapes.size(); i++) {
            const Scape& sc = s.scapes[i];
            Entity* e = sim.ents.byId(sc.ent);
            if (!e || e->removed || !e->enabled) continue;
            if (sc.triggerable && i != s.triggeredScape) continue;
            float d = length(sc.pos - eye);
            if (sc.radius >= 0 && d > sc.radius) continue;
            if (g.collision().line(eye, sc.pos, CONTENTS_SOLID).fraction < 0.99f && i != s.triggeredScape) continue;
            if (i == s.triggeredScape) d = -1;   // a touched trigger wins
            if (d < bestD) { bestD = d; best = i; }
        }
        if (best >= 0 && best != s.currentScape) {
            s.currentScape = best;
            const Scape& sc = s.scapes[best];
            for (int i = 0; i < 8; i++) {
                bool f = false;
                Vec3 p = namedPos(sim, sc.positionNames[i], f);
                au.setSoundscapePosition(i, f ? &p : nullptr);
            }
            au.setSoundscape(sc.name);
        }
    }

    // ---- test-chamber objects: buttons, doors, cubes
    for (const SimObject& o : sim.objects()) {
        ObjState& os = s.objs[o.entity];
        Vec3 pos = o.xf.o;
        if (!os.init) { os.init = true; os.activated = o.activated; os.carried = o.carried; os.open = o.open; os.fade = o.fade; os.visible = o.visible; continue; }
        const std::string& c = o.classname;
        if (o.activated != os.activated) {
            if (isFloorButton(c)) playDefaultSound(au, o.activated ? DefaultSound::FloorButtonDown : DefaultSound::FloorButtonUp, &pos, o.entity);
            else if (c == "prop_button" || c == "prop_under_button")
                playDefaultSound(au, o.activated ? DefaultSound::PedestalButtonPress : DefaultSound::PedestalButtonRelease, &pos, o.entity);
        }
        if (c == "prop_testchamber_door") {
            int dir = o.open > os.open + 1e-4f ? 1 : (o.open < os.open - 1e-4f ? -1 : 0);
            if (dir != 0 && dir != os.dir) playDefaultSound(au, dir > 0 ? DefaultSound::DoorOpen : DefaultSound::DoorClose, &pos, o.entity);
            if (dir != 0 || o.open <= 0 || o.open >= 1) os.dir = dir;
        }
        if (o.dynamic) {
            if (o.carried && !os.carried) playDefaultSound(au, DefaultSound::CubePickup, nullptr, o.entity);
            if (!o.carried && os.carried) playDefaultSound(au, DefaultSound::CubeDrop, nullptr, o.entity);
        }
        if (o.fade < 1.f && os.fade >= 1.f) playDefaultSound(au, DefaultSound::CubeFizzle, &pos, o.entity);
        os.activated = o.activated; os.carried = o.carried; os.open = o.open; os.fade = o.fade; os.visible = o.visible;
    }

    // ---- brush movers: start/stop sounds from the entity's own keys
    for (const SimBrushModel& b : sim.brushModels()) {
        const std::string& c = b.classname;
        bool door = c == "func_door" || c == "func_door_rotating", lin = c == "func_movelinear";
        if (!door && !lin) continue;
        MoverState& ms = s.movers[b.entity];
        if (!ms.init) { ms.init = true; ms.o = b.xf.o; ms.ax0 = b.xf.ax[0]; continue; }
        bool moved = length(b.xf.o - ms.o) > 0.01f || length(b.xf.ax[0] - ms.ax0) > 1e-4f;
        ms.o = b.xf.o; ms.ax0 = b.xf.ax[0];
        Entity* e = sim.ents.byId(b.entity);
        if (!e) continue;
        Vec3 center = b.xf.o;
        if (b.model > 0 && b.model < (int)g.bsp().models.size()) {
            const BspModel& m = g.bsp().models[b.model];
            center = b.xf.apply((m.mins + m.maxs) * 0.5f);
        }
        if (moved) {
            ms.still = 0;
            if (!ms.moving) {
                ms.moving = true;
                std::string snd = e->get(door ? "noise1" : "startsound");
                if (!snd.empty()) { SoundParams p; p.positional = true; p.pos = center; p.entity = b.entity; ms.loop = au.play(snd, p); }
            } else if (ms.loop) au.setPosition(ms.loop, center);
        } else if (ms.moving && (ms.still += dt) > 0.05f) {
            ms.moving = false;
            if (ms.loop) { au.stop(ms.loop); ms.loop = 0; }
            std::string snd = e->get(door ? "noise2" : "stopsound");
            if (!snd.empty()) { SoundParams p; p.positional = true; p.pos = center; p.entity = b.entity; au.play(snd, p); }
        }
    }

    // ---- player portals (Game::portals mirrors map portal group 0)
    for (int i = 0; i < 2; i++) {
        const Portal& p = g.portals[i];
        bool moved = p.placed && s.portalPlaced[i] && length(p.o - s.portalPos[i]) > 1.f;
        if (p.placed && (!s.portalPlaced[i] || moved)) {
            Vec3 at = p.o;
            if (moved) playDefaultSound(au, DefaultSound::PortalFizzle, &s.portalPos[i]);
            playDefaultSound(au, i ? DefaultSound::PortalOpenOrange : DefaultSound::PortalOpenBlue, &at);
            if (s.portalLoop[i]) au.stop(s.portalLoop[i]);
            s.portalLoop[i] = playDefaultSound(au, DefaultSound::PortalAmbientLoop, &at, -1, 1.f, true);
        } else if (!p.placed && s.portalPlaced[i]) {
            playDefaultSound(au, DefaultSound::PortalFizzle, &s.portalPos[i]);
            if (s.portalLoop[i]) { au.stop(s.portalLoop[i]); s.portalLoop[i] = 0; }
        }
        s.portalPlaced[i] = p.placed; s.portalPos[i] = p.o;
    }
    for (const SimPortal& mp : sim.portals()) {
        if (mp.linkage == 0) continue;   // mirrored into Game::portals (handled above)
        auto it = s.mapPortals.find(mp.entity);
        if (it == s.mapPortals.end()) { s.mapPortals[mp.entity] = mp.active; continue; }
        if (mp.active != it->second) {
            Vec3 at = mp.o;
            playDefaultSound(au, mp.active ? (mp.which ? DefaultSound::PortalOpenOrange : DefaultSound::PortalOpenBlue) : DefaultSound::PortalFizzle, &at);
            it->second = mp.active;
        }
    }
    if (g.teleports != s.teleports) { s.teleports = g.teleports; playDefaultSound(au, DefaultSound::PortalEnter); }

    // ---- player: landing + footsteps
    if (!g.noclip) {
        if (g.onGround && !s.prevGround && s.prevVz < -300.f)
            playDefaultSound(au, DefaultSound::PlayerLand, nullptr, -1, std::clamp(-s.prevVz / 600.f, 0.3f, 1.f));
        float speed = std::sqrt(g.velocity.x * g.velocity.x + g.velocity.y * g.velocity.y);
        if (g.onGround && speed > 60.f) {
            s.stepDist += speed * dt;
            float stride = g.ducked ? 40.f : 64.f;
            if (s.stepDist >= stride) { s.stepDist = 0; footstep(s, g, &g.vfs(), g.ducked ? 0.35f : (speed > 150 ? 0.8f : 0.55f)); }
        } else s.stepDist = std::min(s.stepDist, 32.f);
    }
    s.prevGround = g.onGround;
    s.prevVz = g.velocity.z;
}

} // namespace rf
