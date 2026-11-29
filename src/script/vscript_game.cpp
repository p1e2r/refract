// VScript <-> Game glue (clean-room, MIT): feeds the ScriptSystem live positions from the Sim / player and routes
// HUD text, CreateProp and SetModel back into the game.
#include "script/vscript.h"
#include "core/log.h"
#include "game/game.h"
#include "audio/audio.h"

namespace rf {

void startGameScripts(Game& game, Vfs& vfs, ScriptSystem& s) {
    Game* g = &game;
    auto isPlayer = [g](const Entity& e) { return e.id == g->sim().playerEntity(); };
    ScriptHost h;
    h.getOrigin = [g, isPlayer](Entity& e, Vec3& o) {
        if (isPlayer(e)) { o = g->origin; return true; }
        for (const SimObject& ob : g->sim().objects()) if (ob.entity == e.id) { o = ob.xf.o; return true; }
        for (const SimBrushModel& b : g->sim().brushModels()) if (b.entity == e.id) { o = b.xf.o; return true; }
        return false;
    };
    h.getAngles = [g, isPlayer](Entity& e, Vec3& a) {
        if (isPlayer(e)) { a = {g->pitch, g->yaw, g->roll}; return true; }
        for (const SimObject& ob : g->sim().objects()) if (ob.entity == e.id) { if (ob.dynamic) return false; a = ob.xf.toAngles(); return true; }
        for (const SimBrushModel& b : g->sim().brushModels()) if (b.entity == e.id) { a = b.xf.toAngles(); return true; }
        return false;
    };
    h.getVelocity = [g, isPlayer](Entity& e, Vec3& v) {
        if (isPlayer(e)) { v = g->velocity; return true; }
        return g->sim().scriptGetVelocity(e.id, v);
    };
    h.setOrigin = [g, isPlayer](Entity& e, Vec3 p) {
        if (isPlayer(e)) { g->origin = p; return true; }
        return g->sim().scriptSetOrigin(e.id, p);
    };
    h.setAngles = [g, isPlayer](Entity& e, Vec3 a) {
        if (isPlayer(e)) { g->pitch = a.x; g->yaw = a.y; g->roll = a.z; return true; }
        return g->sim().scriptSetAngles(e.id, a);
    };
    h.setVelocity = [g, isPlayer](Entity& e, Vec3 v) {
        if (isPlayer(e)) { g->velocity = v; return true; }
        return g->sim().scriptSetVelocity(e.id, v);
    };
    h.getBounds = [g, isPlayer](Entity& e, Vec3& mn, Vec3& mx) {
        if (isPlayer(e)) { mn = g->hullMins(); mx = g->hullMaxs(); return true; }
        for (const SimObject& ob : g->sim().objects())
            if (ob.entity == e.id && ob.halfExtents.x > 0) {
                mn = {-ob.halfExtents.x, -ob.halfExtents.y, 0}; mx = {ob.halfExtents.x, ob.halfExtents.y, ob.halfExtents.z * 2}; return true;
            }
        for (const SimBrushModel& b : g->sim().brushModels())
            if (b.entity == e.id && b.model > 0 && b.model < (int)g->bsp().models.size()) {
                mn = g->bsp().models[b.model].mins; mx = g->bsp().models[b.model].maxs; return true;
            }
        return false;
    };
    h.centerPrint = [g](const std::string& t) { g->lastMessage = t; g->messageTime = 3.f; };
    h.propCreated = [g](Entity& e) { g->sim().scriptAddObject(e.id); };
    h.modelChanged = [g](Entity& e) { g->sim().scriptSetModel(e.id, e.get("model")); };
    h.destroyed = [g](Entity& e) { g->sim().scriptRemove(e.id); };
    h.stopSound = [g](Entity& e, const std::string& sound) { if (Audio* a = g->audio()) a->stopEntity(e.id, sound); };
    h.emitSound = [g](Entity* e, const std::string& sound, Vec3 pos) {
        Audio* a = g->audio();
        if (!a || sound.empty()) return;
        SoundParams p;
        bool isPlayer = e && e->id == g->sim().playerEntity();
        p.positional = e && !isPlayer; p.pos = pos; p.entity = e ? e->id : -1;
        if (!a->play(sound, p)) RF_LOG("vscript: EmitSound: unknown sound %s", sound.c_str());
    };
    h.dispatchParticle = [g](const std::string& n, Vec3 o, Vec3 a) { g->particles().spawn(n, o, a); };
    h.mapName = game.mapName;
    h.multiplayer = game.mapName.rfind("mp_coop", 0) == 0;
    s.init(game.sim().ents, vfs, std::move(h));
    s.mapSpawn();
}

} // namespace rf
