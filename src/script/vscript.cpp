// Refract VScript host (clean-room, MIT). Embeds Squirrel 3 and implements the Portal 2-era map scripting API on
// top of Refract's EntitySystem. Behaviour is defined from the public API names/descriptions only.
#include "script/vscript.h"
#include "core/log.h"
#include "core/vfs.h"
#include "game/entities.h"
#include "game/transform.h"
#include <squirrel.h>
#include <sqstdaux.h>
#include <sqstdblob.h>
#include <sqstdmath.h>
#include <sqstdstring.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <sstream>
#include <unordered_map>

namespace rf {

std::function<void(const std::string&)>& scriptConsoleHook() {
    static std::function<void(const std::string&)> h;
    return h;
}

namespace {

int kEntityTag = 0;   // address used as the CBaseEntity type tag

std::string lowerS(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
bool ieq(const std::string& a, const std::string& b) { return lowerS(a) == lowerS(b); }
// Source-style name match: case-insensitive, trailing '*' wildcard.
bool nameMatch(const std::string& name, const std::string& pat) {
    if (pat.empty()) return false;
    if (pat.back() == '*') {
        std::string pre = pat.substr(0, pat.size() - 1);
        return name.size() >= pre.size() && ieq(name.substr(0, pre.size()), pre);
    }
    return ieq(name, pat);
}
std::string fmtFloat(float f) { char b[32]; std::snprintf(b, sizeof b, "%g", f); return b; }

// Our own bootstrap script: the Vector class (x/y/z, arithmetic, Length, Dot, Cross, Norm, ToKVString).
const char* kBootstrap = R"SQ(
class Vector {
    x = 0.0; y = 0.0; z = 0.0;
    constructor(_x = 0.0, _y = 0.0, _z = 0.0) { x = _x.tofloat(); y = _y.tofloat(); z = _z.tofloat(); }
    function _add(o) { return Vector(x + o.x, y + o.y, z + o.z); }
    function _sub(o) { return Vector(x - o.x, y - o.y, z - o.z); }
    function _mul(s) {
        if (typeof s == "Vector") return Vector(x * s.x, y * s.y, z * s.z);
        return Vector(x * s, y * s, z * s);
    }
    function _div(s) { return Vector(x / s, y / s, z / s); }
    function _unm() { return Vector(-x, -y, -z); }
    function _typeof() { return "Vector"; }
    function _tostring() { return "(vector : (" + x + ", " + y + ", " + z + "))"; }
    function Length() { return sqrt(x * x + y * y + z * z); }
    function LengthSqr() { return x * x + y * y + z * z; }
    function Length2D() { return sqrt(x * x + y * y); }
    function Length2DSqr() { return x * x + y * y; }
    function Dot(o) { return x * o.x + y * o.y + z * o.z; }
    function Cross(o) { return Vector(y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x); }
    function Norm() { local l = Length(); if (l > 0.0) { x /= l; y /= l; z /= l; } return l; }
    function Scale(f) { return Vector(x * f, y * f, z * f); }
    function ToKVString() { return format("%g %g %g", x, y, z); }
}
)SQ";

} // namespace

// ============================================================================ Impl
struct ScriptSystem::Impl {
    ScriptSystem* owner = nullptr;
    HSQUIRRELVM v = nullptr;
    EntitySystem* ents = nullptr;
    Vfs* vfs = nullptr;
    ScriptHost host;
    HSQOBJECT entClass{}, vecClass{}, entitiesTable{};
    std::unordered_map<int, HSQOBJECT> handles;   // entity id -> cached instance (so handles compare equal)
    std::unordered_map<int, HSQOBJECT> scopes;    // entity id -> script scope table
    struct Think { std::string fn; float next = 0; };
    std::unordered_map<int, Think> thinks;
    std::set<std::string> missing, ignoredConsole;
    std::unordered_map<std::string, int> errorSeen;
    int errors = 0;
    std::string lastError, printBuf;
    float frameTime = 0;
    int unique = 0, consoleDepth = 0;
    std::mt19937 rng{20110419u};
    std::shared_ptr<Impl*> alive = std::make_shared<Impl*>(this);

    ~Impl() { *alive = nullptr; close(); }
    void close() {
        if (!v) return;
        handles.clear(); scopes.clear(); thinks.clear();
        sq_close(v);   // releases every object, including the refs held above
        v = nullptr;
    }

    // ---- logging
    void emitLine(const std::string& s) {
        RF_LOG("vscript: %s", s.c_str());
        if (owner->onPrint) owner->onPrint(s);
    }
    void printText(const std::string& s) {
        printBuf += s;
        size_t nl;
        while ((nl = printBuf.find('\n')) != std::string::npos) { emitLine(printBuf.substr(0, nl)); printBuf.erase(0, nl + 1); }
    }
    void flushPrint() { if (!printBuf.empty()) { emitLine(printBuf); printBuf.clear(); } }
    void reportError(const std::string& msg) {
        errors++; lastError = msg;
        int n = ++errorSeen[msg];
        if (n <= 3) RF_LOG("vscript error: %s", msg.c_str());
        else if (n == 4) RF_LOG("vscript error (repeating, further copies suppressed): %s", msg.c_str());
    }

    // ---- entities
    Entity* entById(int id) { return ents ? ents->byId(id) : nullptr; }
    Vec3 originOf(Entity& e) { Vec3 o = e.origin; if (host.getOrigin && host.getOrigin(e, o)) return o; return e.origin; }
    Vec3 anglesOf(Entity& e) { Vec3 a = e.angles; if (host.getAngles && host.getAngles(e, a)) return a; return e.angles; }
    Vec3 velocityOf(Entity& e) {
        Vec3 vel; if (host.getVelocity && host.getVelocity(e, vel)) return vel;
        return {e.state.count("vx") ? e.state["vx"] : 0.f, e.state.count("vy") ? e.state["vy"] : 0.f, e.state.count("vz") ? e.state["vz"] : 0.f};
    }
    void boundsOf(Entity& e, Vec3& mn, Vec3& mx) {
        mn = mx = {};
        if (host.getBounds && host.getBounds(e, mn, mx)) return;
        if (e.state.count("minx")) { mn = {e.state["minx"], e.state["miny"], e.state["minz"]}; mx = {e.state["maxx"], e.state["maxy"], e.state["maxz"]}; }
    }
    Entity* player() { if (!ents) return nullptr; auto p = ents->findByClass("player"); return p.empty() ? nullptr : p[0]; }
    Entity* findNamed(const std::string& name) {
        if (!ents || name.empty()) return nullptr;
        for (auto& e : ents->all()) if (!e.removed && nameMatch(e.targetname, name)) return &e;
        return nullptr;
    }

    // ---- stack helpers
    SQInteger abs(SQInteger idx) { return idx < 0 ? sq_gettop(v) + idx + 1 : idx; }
    void pushEnt(Entity* e) {
        if (!e) { sq_pushnull(v); return; }
        auto it = handles.find(e->id);
        if (it != handles.end()) { sq_pushobject(v, it->second); return; }
        sq_pushobject(v, entClass);
        sq_createinstance(v, -1);
        sq_setinstanceup(v, -1, (SQUserPointer)(intptr_t)e->id);
        sq_remove(v, -2);
        HSQOBJECT o; sq_resetobject(&o); sq_getstackobj(v, -1, &o); sq_addref(v, &o);
        handles[e->id] = o;
    }
    int handleId(SQInteger idx) {
        if (sq_gettype(v, idx) != OT_INSTANCE) return 0;
        SQUserPointer up = nullptr;
        if (SQ_FAILED(sq_getinstanceup(v, idx, &up, (SQUserPointer)&kEntityTag, SQFalse))) return 0;
        return (int)(intptr_t)up;
    }
    Entity* argEnt(SQInteger idx) { int id = handleId(idx); return id ? entById(id) : nullptr; }
    void pushVec(Vec3 p) {
        sq_pushobject(v, vecClass);
        sq_pushroottable(v);
        sq_pushfloat(v, p.x); sq_pushfloat(v, p.y); sq_pushfloat(v, p.z);
        if (SQ_FAILED(sq_call(v, 4, SQTrue, SQFalse))) { sq_pop(v, 1); sq_pushnull(v); return; }
        sq_remove(v, -2);
    }
    bool slotFloat(SQInteger idx, const char* k, float& out) {
        sq_pushstring(v, k, -1);
        if (SQ_FAILED(sq_get(v, idx))) return false;
        SQFloat f = 0; bool ok = SQ_SUCCEEDED(sq_getfloat(v, -1, &f));
        sq_pop(v, 1); out = (float)f; return ok;
    }
    bool argVec(SQInteger idx, Vec3& out) {
        idx = abs(idx);
        SQObjectType t = sq_gettype(v, idx);
        if (t != OT_INSTANCE && t != OT_TABLE) return false;
        return slotFloat(idx, "x", out.x) && slotFloat(idx, "y", out.y) && slotFloat(idx, "z", out.z);
    }
    float argFloat(SQInteger idx, float def = 0) {
        if (idx > sq_gettop(v)) return def;
        switch (sq_gettype(v, idx)) {
            case OT_INTEGER: { SQInteger i; sq_getinteger(v, idx, &i); return (float)i; }
            case OT_FLOAT: { SQFloat f; sq_getfloat(v, idx, &f); return (float)f; }
            case OT_BOOL: { SQBool b; sq_getbool(v, idx, &b); return b ? 1.f : 0.f; }
            case OT_STRING: { const SQChar* s; sq_getstring(v, idx, &s); return (float)std::atof(s); }
            default: return def;
        }
    }
    int argInt(SQInteger idx, int def = 0) {
        if (idx <= sq_gettop(v) && sq_gettype(v, idx) == OT_INTEGER) { SQInteger i; sq_getinteger(v, idx, &i); return (int)i; }
        return (int)std::lround(argFloat(idx, (float)def));
    }
    std::string argStr(SQInteger idx, const std::string& def = "") {
        if (idx > sq_gettop(v)) return def;
        SQObjectType t = sq_gettype(v, idx);
        if (t == OT_NULL) return def;
        if (t == OT_STRING) { const SQChar* s; sq_getstring(v, idx, &s); return s; }
        if (SQ_FAILED(sq_tostring(v, idx))) return def;
        const SQChar* s = ""; sq_getstring(v, -1, &s);
        std::string r = s; sq_pop(v, 1);
        return r;
    }
    // The calling scope's `self` (an entity handle in an entity scope), used as the caller of EntFire.
    Entity* callerEnt() {
        if (sq_gettype(v, 1) != OT_TABLE) return nullptr;
        sq_pushstring(v, "self", -1);
        if (SQ_FAILED(sq_rawget(v, 1))) return nullptr;
        Entity* e = argEnt(-1);
        sq_pop(v, 1);
        return e;
    }

    // ---- running code
    bool callTop(SQInteger nargs, bool retval) { return SQ_SUCCEEDED(sq_call(v, nargs, retval ? SQTrue : SQFalse, SQTrue)); }
    bool runChunk(const std::string& code, const std::string& name, const HSQOBJECT* env) {
        if (!v) return false;
        SQInteger top = sq_gettop(v);
        bool ok = false;
        if (SQ_SUCCEEDED(sq_compilebuffer(v, code.c_str(), (SQInteger)code.size(), name.c_str(), SQTrue))) {
            if (env) sq_pushobject(v, *env); else sq_pushroottable(v);
            ok = callTop(1, false);
        }
        sq_settop(v, top);
        flushPrint();
        return ok;
    }
    std::string scriptPath(std::string f) {
        for (auto& c : f) if (c == '\\') c = '/';
        std::string lf = lowerS(f);
        if (lf.rfind("scripts/vscripts/", 0) == 0) f = f.substr(17);
        if (lf.size() < 4 || lf.substr(lf.size() - 4) != ".nut") f += ".nut";
        return "scripts/vscripts/" + f;
    }
    bool runFile(const std::string& file, const HSQOBJECT* env, bool quietIfMissing = false) {
        if (!v || !vfs || file.empty()) return false;
        std::string path = scriptPath(file);
        auto text = vfs->readText(path);
        if (!text) {
            if (missing.insert(lowerS(path)).second) {
                if (quietIfMissing) RF_LOG("vscript: %s not present", path.c_str());
                else RF_LOG("vscript error: missing script %s", path.c_str());
            }
            return false;
        }
        std::string code = std::move(*text);
        if (code.size() >= 3 && (unsigned char)code[0] == 0xEF && (unsigned char)code[1] == 0xBB && (unsigned char)code[2] == 0xBF) code.erase(0, 3);
        return runChunk(code, path.substr(17), env);
    }
    HSQOBJECT* scopeOf(Entity& e, bool create) {
        auto it = scopes.find(e.id);
        if (it != scopes.end()) return &it->second;
        if (!create || !v) return nullptr;
        sq_newtable(v);
        sq_pushstring(v, "self", -1); pushEnt(&e); sq_newslot(v, -3, SQFalse);
        sq_pushstring(v, "__vname", -1); sq_pushstring(v, scriptId(e).c_str(), -1); sq_newslot(v, -3, SQFalse);
        HSQOBJECT o; sq_resetobject(&o); sq_getstackobj(v, -1, &o); sq_addref(v, &o);
        sq_pop(v, 1);
        return &(scopes[e.id] = o);
    }
    std::string scriptId(Entity& e) {
        std::string n = e.targetname.empty() || e.targetname[0] == '!' ? e.classname : e.targetname;
        return "_" + std::to_string(e.id) + "_" + n;
    }
    void setScopeVar(const HSQOBJECT& scope, const char* k, Entity* e) {
        sq_pushobject(v, scope); sq_pushstring(v, k, -1); pushEnt(e); sq_newslot(v, -3, SQFalse); sq_pop(v, 1);
    }
    // Call scope[fn](); `ret` receives a numeric return value if there is one.
    bool callScopeFn(const HSQOBJECT& scope, const std::string& fn, Entity* act, Entity* cal, bool setVars,
                     bool* found = nullptr, float* ret = nullptr, bool* hasRet = nullptr) {
        SQInteger top = sq_gettop(v);
        if (found) *found = false;
        if (hasRet) *hasRet = false;
        sq_pushobject(v, scope);
        sq_pushstring(v, fn.c_str(), -1);
        if (SQ_FAILED(sq_get(v, -2)) || (sq_gettype(v, -1) != OT_CLOSURE && sq_gettype(v, -1) != OT_NATIVECLOSURE)) {
            sq_settop(v, top); return false;
        }
        if (found) *found = true;
        if (setVars) { setScopeVar(scope, "activator", act); setScopeVar(scope, "caller", cal); }
        sq_pushobject(v, scope);
        bool ok = callTop(1, true);
        if (ok && ret && hasRet) {
            SQObjectType t = sq_gettype(v, -1);
            if (t == OT_INTEGER || t == OT_FLOAT) { *ret = argFloat(sq_gettop(v)); *hasRet = true; }
        }
        sq_settop(v, top);
        flushPrint();
        return ok;
    }

    // ---- console (SendToConsole safe subset)
    void sendToConsole(const std::string& line) {
        static const std::set<std::string> allowed = {"setpos", "setpos_exact", "setang", "setang_exact", "getpos", "map",
                                                      "noclip", "echo", "script", "script_execute", "changelevel"};
        size_t st = 0;
        while (st <= line.size()) {
            size_t e = line.find(';', st); if (e == std::string::npos) e = line.size();
            std::string cmd = line.substr(st, e - st); st = e + 1;
            size_t a = cmd.find_first_not_of(" \t"); if (a == std::string::npos) continue;
            cmd = cmd.substr(a);
            std::string word = lowerS(cmd.substr(0, cmd.find_first_of(" \t")));
            if (!allowed.count(word)) {
                if (ignoredConsole.insert(word).second) RF_LOG("vscript: SendToConsole ignores '%s' (not in the safe subset)", word.c_str());
                continue;
            }
            if (word == "echo") { emitLine(cmd.size() > 5 ? cmd.substr(5) : ""); continue; }
            if (word == "changelevel") cmd = "map" + cmd.substr(11);
            if (consoleDepth > 4) { reportError("SendToConsole: recursion limit"); continue; }
            consoleDepth++;
            if (host.console) host.console(cmd);
            else if (scriptConsoleHook()) scriptConsoleHook()(cmd);
            else RF_LOG("vscript: SendToConsole(%s): no console", cmd.c_str());
            consoleDepth--;
        }
    }

    void registerApi();
    void registerInputs();
};

namespace {
ScriptSystem::Impl* g_impl = nullptr;   // the live VM's host (fallback for coroutine threads without a foreign ptr)
ScriptSystem::Impl* I(HSQUIRRELVM v) {
    auto* p = static_cast<ScriptSystem::Impl*>(sq_getforeignptr(v));
    return p ? p : g_impl;
}
SQInteger nargs(HSQUIRRELVM v) { return sq_gettop(v) - 1; }   // excluding `this`

// ---- VM callbacks
void printFn(HSQUIRRELVM v, const SQChar* fmt, ...) {
    char buf[4096]; va_list ap; va_start(ap, fmt); std::vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (auto* d = I(v)) d->printText(buf);
}
void errFn(HSQUIRRELVM v, const SQChar* fmt, ...) {
    char buf[4096]; va_list ap; va_start(ap, fmt); std::vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    RF_LOG("vscript: %s", buf);
}
void compileErr(HSQUIRRELVM v, const SQChar* desc, const SQChar* src, SQInteger line, SQInteger col) {
    char b[1024]; std::snprintf(b, sizeof b, "%s:%lld:%lld: compile error: %s", src, (long long)line, (long long)col, desc);
    if (auto* d = I(v)) d->reportError(b);
}
SQInteger runtimeErr(HSQUIRRELVM v) {
    auto* d = I(v);
    std::string msg = "(unknown)";
    if (sq_gettop(v) >= 2) { if (SQ_SUCCEEDED(sq_tostring(v, 2))) { const SQChar* s; sq_getstring(v, -1, &s); msg = s; sq_pop(v, 1); } }
    std::string where, trace;
    SQStackInfos si;
    for (SQInteger lvl = 1; SQ_SUCCEEDED(sq_stackinfos(v, lvl, &si)) && lvl < 12; lvl++) {
        std::string src = si.source ? si.source : "?";
        std::string fn = si.funcname ? si.funcname : "?";
        if (src == "NATIVE" || si.line < 0) continue;
        std::string loc = src + ":" + std::to_string((long long)si.line);
        if (where.empty()) where = loc + " (in " + fn + ")";
        else trace += " <- " + fn + " " + loc;
    }
    if (d) d->reportError((where.empty() ? std::string("?") : where) + ": " + msg + trace);
    return 0;
}

void fn(HSQUIRRELVM v, const char* name, SQFUNCTION f) {
    sq_pushstring(v, name, -1);
    sq_newclosure(v, f, 0);
    sq_setnativeclosurename(v, -1, name);
    sq_newslot(v, -3, SQFalse);
}

#define D auto* d = I(v); if (!d) return 0
#define SELF D; Entity* e = d->argEnt(1); if (!e) return sq_throwerror(v, "invalid or removed entity handle")

// ============================================================================ globals
SQInteger g_print(HSQUIRRELVM v) { D; d->printText(d->argStr(2, "null")); return 0; }
SQInteger g_printl(HSQUIRRELVM v) { D; d->printText(d->argStr(2, "null") + "\n"); return 0; }
SQInteger g_time(HSQUIRRELVM v) { D; sq_pushfloat(v, d->ents ? d->ents->time() : 0.f); return 1; }
SQInteger g_frameTime(HSQUIRRELVM v) { D; sq_pushfloat(v, d->frameTime); return 1; }
SQInteger g_randomInt(HSQUIRRELVM v) {
    D; int lo = d->argInt(2, 0), hi = d->argInt(3, 0x7fff); if (hi < lo) std::swap(lo, hi);
    sq_pushinteger(v, std::uniform_int_distribution<int>(lo, hi)(d->rng)); return 1;
}
SQInteger g_randomFloat(HSQUIRRELVM v) {
    D; float lo = d->argFloat(2, 0), hi = d->argFloat(3, 1); if (hi < lo) std::swap(lo, hi);
    sq_pushfloat(v, hi > lo ? std::uniform_real_distribution<float>(lo, hi)(d->rng) : lo); return 1;
}
// EntFire(target, input, param = "", delay = 0, activator = null)
SQInteger g_entFire(HSQUIRRELVM v) {
    D; if (!d->ents) return 0;
    std::string target = d->argStr(2), input = d->argStr(3), param = d->argStr(4);
    if (target.empty() || input.empty()) return sq_throwerror(v, "EntFire: target and input are required");
    d->ents->sendInput(target, input, param, d->argFloat(5, 0), d->argEnt(6), d->callerEnt());
    return 0;
}
// DoEntFire(target, input, param, delay, activator, caller)
SQInteger g_doEntFire(HSQUIRRELVM v) {
    D; if (!d->ents) return 0;
    std::string target = d->argStr(2), input = d->argStr(3);
    if (target.empty() || input.empty()) return sq_throwerror(v, "DoEntFire: target and input are required");
    d->ents->sendInput(target, input, d->argStr(4), d->argFloat(5, 0), d->argEnt(6), d->argEnt(7));
    return 0;
}
// EntFireByHandle(entity, input, param, delay, activator, caller)
SQInteger g_entFireByHandle(HSQUIRRELVM v) {
    D; if (!d->ents) return 0;
    Entity* t = d->argEnt(2);
    if (!t) return sq_throwerror(v, "EntFireByHandle: invalid entity");
    Entity* cal = nargs(v) >= 6 ? d->argEnt(7) : d->callerEnt();
    d->ents->sendInput("!entid:" + std::to_string(t->id), d->argStr(3), d->argStr(4), d->argFloat(5, 0), d->argEnt(6), cal);
    return 0;
}
bool envArg(ScriptSystem::Impl* d, HSQUIRRELVM v, SQInteger idx, HSQOBJECT& env) {
    if (idx > sq_gettop(v) || sq_gettype(v, idx) != OT_TABLE) return false;
    sq_resetobject(&env); sq_getstackobj(v, idx, &env); return true;
}
// IncludeScript(file, scope = <calling scope>)
SQInteger g_includeScript(HSQUIRRELVM v) {
    D; HSQOBJECT env;
    bool has = envArg(d, v, 3, env) || envArg(d, v, 1, env);
    sq_pushbool(v, d->runFile(d->argStr(2), has ? &env : nullptr)); return 1;
}
// DoIncludeScript(file, scope = root table)
SQInteger g_doIncludeScript(HSQUIRRELVM v) {
    D; HSQOBJECT env; bool has = envArg(d, v, 3, env);
    sq_pushbool(v, d->runFile(d->argStr(2), has ? &env : nullptr)); return 1;
}
SQInteger g_sendToConsole(HSQUIRRELVM v) { D; d->sendToConsole(d->argStr(2)); return 0; }
SQInteger g_getMapName(HSQUIRRELVM v) { D; sq_pushstring(v, d->host.mapName.c_str(), -1); return 1; }
SQInteger g_centerPrint(HSQUIRRELVM v) {
    D; std::string s = d->argStr(2);
    RF_LOG("vscript: [center] %s", s.c_str());
    if (d->host.centerPrint) d->host.centerPrint(s);
    return 0;
}
SQInteger g_chatPrint(HSQUIRRELVM v) { D; d->emitLine("[chat] " + d->argStr(2)); return 0; }
SQInteger g_getPlayer(HSQUIRRELVM v) { D; d->pushEnt(d->player()); return 1; }
SQInteger g_playerFromIndex(HSQUIRRELVM v) { D; d->pushEnt(d->argInt(2) == 1 ? d->player() : nullptr); return 1; }
SQInteger g_isMultiplayer(HSQUIRRELVM v) { D; sq_pushbool(v, d->host.multiplayer); return 1; }
SQInteger g_blueIndex(HSQUIRRELVM v) { sq_pushinteger(v, 1); return 1; }
SQInteger g_orangeIndex(HSQUIRRELVM v) { sq_pushinteger(v, 2); return 1; }
SQInteger g_false(HSQUIRRELVM v) { sq_pushbool(v, SQFalse); return 1; }
SQInteger g_zero(HSQUIRRELVM v) { sq_pushinteger(v, 0); return 1; }
SQInteger g_noop(HSQUIRRELVM) { return 0; }
SQInteger g_uniqueString(HSQUIRRELVM v) {
    D; std::string s = "_rf" + std::to_string(++d->unique) + "_" + d->argStr(2);
    sq_pushstring(v, s.c_str(), -1); return 1;
}
SQInteger g_assert(HSQUIRRELVM v) {
    D; SQBool b = SQTrue;
    if (sq_gettype(v, 2) == OT_BOOL) sq_getbool(v, 2, &b); else b = d->argFloat(2, 1) != 0 && sq_gettype(v, 2) != OT_NULL;
    if (!b) { std::string m = "Assertion failed: " + d->argStr(3, ""); return sq_throwerror(v, m.c_str()); }
    return 0;
}
// CreateProp(classname, origin, model, activity)
SQInteger g_createProp(HSQUIRRELVM v) {
    D; if (!d->ents) return 0;
    Entity* e = d->ents->spawn(d->argStr(2, "prop_dynamic"));
    if (!e) { sq_pushnull(v); return 1; }
    Vec3 o; if (d->argVec(3, o)) { e->origin = o; e->kv["origin"] = fmtFloat(o.x) + " " + fmtFloat(o.y) + " " + fmtFloat(o.z); }
    e->kv["model"] = d->argStr(4);
    if (nargs(v) >= 4) e->kv["defaultanim"] = d->argStr(5);
    if (d->host.propCreated) d->host.propCreated(*e);
    d->pushEnt(e); return 1;
}
// DispatchParticleEffect("system", Vector origin, Vector angles)
SQInteger g_dispatchParticle(HSQUIRRELVM v) {
    D; Vec3 o, a; d->argVec(3, o); d->argVec(4, a);
    if (d->host.dispatchParticle) d->host.dispatchParticle(d->argStr(2), o, a);
    return 0;
}
// AddThinkToEnt(entity, "FunctionName" | null)
SQInteger g_addThink(HSQUIRRELVM v) {
    D; Entity* e = d->argEnt(2);
    if (!e) return sq_throwerror(v, "AddThinkToEnt: invalid entity");
    std::string f = d->argStr(3);
    if (f.empty()) d->thinks.erase(e->id);
    else { d->scopeOf(*e, true); d->thinks[e->id] = {f, d->ents ? d->ents->time() : 0.f}; }
    return 0;
}

// ============================================================================ Entities
// Iterate entities after `prev` (null = from the start) and return the first that `pred` accepts.
template <class P> SQInteger findNext(HSQUIRRELVM v, ScriptSystem::Impl* d, SQInteger prevIdx, P pred) {
    int start = prevIdx > 0 && prevIdx <= sq_gettop(v) ? d->handleId(prevIdx) : 0;   // slot after prev (ids are 1-based)
    if (d->ents) {
        auto& all = d->ents->all();
        for (size_t i = (size_t)start; i < all.size(); i++) if (!all[i].removed && pred(all[i])) { d->pushEnt(&all[i]); return 1; }
    }
    sq_pushnull(v); return 1;
}
template <class P> SQInteger findNearest(HSQUIRRELVM v, ScriptSystem::Impl* d, Vec3 o, float radius, P pred) {
    Entity* best = nullptr; float bd = radius > 0 ? radius : 1e30f;
    if (d->ents) for (auto& e : d->ents->all()) {
        if (e.removed || !pred(e)) continue;
        float dist = length(d->originOf(e) - o);
        if (dist <= bd) { bd = dist; best = &e; }
    }
    d->pushEnt(best); return 1;
}
bool specialName(const std::string& n) { return !n.empty() && n[0] == '!'; }
bool matchesName(ScriptSystem::Impl* d, Entity& e, const std::string& name) {
    if (specialName(name)) {
        for (Entity* x : d->ents->findByName(name)) if (x == &e) return true;
        return false;
    }
    return nameMatch(e.targetname, name);
}
SQInteger e_first(HSQUIRRELVM v) { D; return findNext(v, d, 0, [](Entity&) { return true; }); }
SQInteger e_next(HSQUIRRELVM v) { D; return findNext(v, d, 2, [](Entity&) { return true; }); }
SQInteger e_findByName(HSQUIRRELVM v) { D; std::string n = d->argStr(3); return findNext(v, d, 2, [&](Entity& e) { return matchesName(d, e, n); }); }
SQInteger e_findByClassname(HSQUIRRELVM v) { D; std::string c = d->argStr(3); return findNext(v, d, 2, [&](Entity& e) { return nameMatch(e.classname, c); }); }
SQInteger e_findByModel(HSQUIRRELVM v) { D; std::string m = d->argStr(3); return findNext(v, d, 2, [&](Entity& e) { return ieq(e.get("model"), m); }); }
SQInteger e_findByTarget(HSQUIRRELVM v) { D; std::string t = d->argStr(3); return findNext(v, d, 2, [&](Entity& e) { return nameMatch(e.get("target"), t); }); }
SQInteger e_findInSphere(HSQUIRRELVM v) {
    D; Vec3 o; d->argVec(3, o); float r = d->argFloat(4);
    return findNext(v, d, 2, [&](Entity& e) { return length(d->originOf(e) - o) <= r; });
}
SQInteger e_findByNameWithin(HSQUIRRELVM v) {
    D; std::string n = d->argStr(3); Vec3 o; d->argVec(4, o); float r = d->argFloat(5);
    return findNext(v, d, 2, [&](Entity& e) { return matchesName(d, e, n) && length(d->originOf(e) - o) <= r; });
}
SQInteger e_findByClassnameWithin(HSQUIRRELVM v) {
    D; std::string c = d->argStr(3); Vec3 o; d->argVec(4, o); float r = d->argFloat(5);
    return findNext(v, d, 2, [&](Entity& e) { return nameMatch(e.classname, c) && length(d->originOf(e) - o) <= r; });
}
SQInteger e_findByNameNearest(HSQUIRRELVM v) {
    D; std::string n = d->argStr(2); Vec3 o; d->argVec(3, o);
    return findNearest(v, d, o, d->argFloat(4), [&](Entity& e) { return matchesName(d, e, n); });
}
SQInteger e_findByClassnameNearest(HSQUIRRELVM v) {
    D; std::string c = d->argStr(2); Vec3 o; d->argVec(3, o);
    return findNearest(v, d, o, d->argFloat(4), [&](Entity& e) { return nameMatch(e.classname, c); });
}

// ============================================================================ CBaseEntity methods
SQInteger m_tostring(HSQUIRRELVM v) {
    D; Entity* e = d->argEnt(1);
    std::string s = e ? "([" + std::to_string(e->id - 1) + "] " + e->classname + (e->targetname.empty() || e->targetname[0] == '!' ? "" : ": " + e->targetname) + ")"
                      : std::string("(removed entity)");
    sq_pushstring(v, s.c_str(), -1); return 1;
}
SQInteger m_isValid(HSQUIRRELVM v) { D; sq_pushbool(v, d->argEnt(1) != nullptr); return 1; }
SQInteger m_getName(HSQUIRRELVM v) { SELF; sq_pushstring(v, e->targetname.empty() || e->targetname[0] == '!' ? "" : e->targetname.c_str(), -1); return 1; }
SQInteger m_getClassname(HSQUIRRELVM v) { SELF; sq_pushstring(v, e->classname.c_str(), -1); return 1; }
SQInteger m_getOrigin(HSQUIRRELVM v) { SELF; d->pushVec(d->originOf(*e)); return 1; }
SQInteger m_setOrigin(HSQUIRRELVM v) {
    SELF; Vec3 p; if (!d->argVec(2, p)) return sq_throwerror(v, "SetOrigin: expected a Vector");
    if (d->host.setOrigin) d->host.setOrigin(*e, p);
    e->origin = p; return 0;
}
SQInteger m_getAngles(HSQUIRRELVM v) { SELF; d->pushVec(d->anglesOf(*e)); return 1; }
SQInteger m_setAngles(HSQUIRRELVM v) {
    SELF; Vec3 a;
    if (!d->argVec(2, a)) a = {d->argFloat(2), d->argFloat(3), d->argFloat(4)};
    if (d->host.setAngles) d->host.setAngles(*e, a);
    e->angles = a; return 0;
}
SQInteger axisVec(HSQUIRRELVM v, int axis, float sign) {
    SELF; Xf x = Xf::fromAngles({}, d->anglesOf(*e)); d->pushVec(x.ax[axis] * sign); return 1;
}
SQInteger m_fwd(HSQUIRRELVM v) { return axisVec(v, 0, 1); }
SQInteger m_left(HSQUIRRELVM v) { return axisVec(v, 1, 1); }
SQInteger m_up(HSQUIRRELVM v) { return axisVec(v, 2, 1); }
SQInteger m_setForward(HSQUIRRELVM v) {
    SELF; Vec3 f; if (!d->argVec(2, f)) return sq_throwerror(v, "SetForwardVector: expected a Vector");
    f = normalize(f);
    Vec3 a{rad2deg(std::atan2(-f.z, std::sqrt(f.x * f.x + f.y * f.y))), rad2deg(std::atan2(f.y, f.x)), 0};
    if (d->host.setAngles) d->host.setAngles(*e, a);
    e->angles = a; return 0;
}
SQInteger m_getVelocity(HSQUIRRELVM v) { SELF; d->pushVec(d->velocityOf(*e)); return 1; }
SQInteger m_setVelocity(HSQUIRRELVM v) {
    SELF; Vec3 p; if (!d->argVec(2, p)) return sq_throwerror(v, "SetVelocity: expected a Vector");
    if (!(d->host.setVelocity && d->host.setVelocity(*e, p))) { e->state["vx"] = p.x; e->state["vy"] = p.y; e->state["vz"] = p.z; }
    return 0;
}
float healthOf(Entity& e, const char* key, float def) {
    auto it = e.state.find(key); if (it != e.state.end()) return it->second;
    return e.getFloat(key, e.classname == "player" ? 100.f : def);
}
SQInteger m_getHealth(HSQUIRRELVM v) { SELF; sq_pushinteger(v, (SQInteger)healthOf(*e, "health", 0)); return 1; }
SQInteger m_setHealth(HSQUIRRELVM v) { SELF; e->state["health"] = d->argFloat(2); return 0; }
SQInteger m_getMaxHealth(HSQUIRRELVM v) { SELF; sq_pushinteger(v, (SQInteger)healthOf(*e, "max_health", healthOf(*e, "health", 0))); return 1; }
SQInteger m_setMaxHealth(HSQUIRRELVM v) { SELF; e->state["max_health"] = d->argFloat(2); return 0; }
SQInteger m_destroy(HSQUIRRELVM v) { SELF; if (d->host.destroyed) d->host.destroyed(*e); e->removed = true; d->thinks.erase(e->id); return 0; }
SQInteger m_getScriptScope(HSQUIRRELVM v) {
    SELF; HSQOBJECT* s = d->scopeOf(*e, false);
    if (s) sq_pushobject(v, *s); else sq_pushnull(v);
    return 1;
}
SQInteger m_validateScriptScope(HSQUIRRELVM v) { SELF; sq_pushbool(v, d->scopeOf(*e, true) != nullptr); return 1; }
SQInteger m_getScriptId(HSQUIRRELVM v) { SELF; sq_pushstring(v, d->scriptId(*e).c_str(), -1); return 1; }
// ConnectOutput("OnPressed", "FunctionName"): the output calls FunctionName in this entity's scope.
SQInteger m_connectOutput(HSQUIRRELVM v) {
    SELF; std::string out = lowerS(d->argStr(2)), f = d->argStr(3);
    if (out.empty() || f.empty()) return sq_throwerror(v, "ConnectOutput(output, function)");
    d->scopeOf(*e, true);
    for (auto& o : e->outputs) if (o.name == out && o.input == "callscriptfunction" && o.target == "!self" && o.param == f) return 0;
    Output o; o.name = out; o.target = "!self"; o.input = "callscriptfunction"; o.param = f; o.delay = 0; o.times = -1;
    e->outputs.push_back(o);
    return 0;
}
SQInteger m_disconnectOutput(HSQUIRRELVM v) {
    SELF; std::string out = lowerS(d->argStr(2)), f = d->argStr(3);
    e->outputs.erase(std::remove_if(e->outputs.begin(), e->outputs.end(), [&](const Output& o) {
        return o.name == out && o.input == "callscriptfunction" && o.target == "!self" && (f.empty() || o.param == f); }), e->outputs.end());
    return 0;
}
SQInteger m_emitSound(HSQUIRRELVM v) {
    SELF; std::string s = d->argStr(2);
    if (d->host.emitSound) d->host.emitSound(e, s, d->originOf(*e));
    else RF_LOG("vscript: EmitSound %s from %s (no audio hooked)", s.c_str(), e->classname.c_str());
    return 0;
}
SQInteger m_getModelName(HSQUIRRELVM v) { SELF; sq_pushstring(v, e->get("model").c_str(), -1); return 1; }
SQInteger m_setModel(HSQUIRRELVM v) { SELF; e->kv["model"] = d->argStr(2); if (d->host.modelChanged) d->host.modelChanged(*e); return 0; }
Entity* parentOf(ScriptSystem::Impl* d, Entity& e) {
    std::string p = e.get("parentname"); size_t c = p.find(','); if (c != std::string::npos) p = p.substr(0, c);
    return p.empty() ? nullptr : d->findNamed(p);
}
SQInteger m_getMoveParent(HSQUIRRELVM v) { SELF; d->pushEnt(parentOf(d, *e)); return 1; }
SQInteger m_getRootMoveParent(HSQUIRRELVM v) {
    SELF; Entity* r = e; for (int i = 0; i < 64; i++) { Entity* p = parentOf(d, *r); if (!p || p == r) break; r = p; }
    d->pushEnt(r); return 1;
}
SQInteger m_firstMoveChild(HSQUIRRELVM v) {
    SELF;
    if (!e->targetname.empty()) for (auto& c : d->ents->all()) if (!c.removed && parentOf(d, c) == e) { d->pushEnt(&c); return 1; }
    sq_pushnull(v); return 1;
}
SQInteger m_nextMovePeer(HSQUIRRELVM v) {
    SELF; Entity* p = parentOf(d, *e);
    if (p) { auto& all = d->ents->all(); for (size_t i = (size_t)e->id; i < all.size(); i++) if (!all[i].removed && parentOf(d, all[i]) == p) { d->pushEnt(&all[i]); return 1; } }
    sq_pushnull(v); return 1;
}
SQInteger m_boundsMins(HSQUIRRELVM v) { SELF; Vec3 mn, mx; d->boundsOf(*e, mn, mx); d->pushVec(mn); return 1; }
SQInteger m_boundsMaxs(HSQUIRRELVM v) { SELF; Vec3 mn, mx; d->boundsOf(*e, mn, mx); d->pushVec(mx); return 1; }
SQInteger m_center(HSQUIRRELVM v) { SELF; Vec3 mn, mx; d->boundsOf(*e, mn, mx); d->pushVec(d->originOf(*e) + (mn + mx) * 0.5f); return 1; }
SQInteger m_setSize(HSQUIRRELVM v) {
    SELF; Vec3 mn, mx; if (!d->argVec(2, mn) || !d->argVec(3, mx)) return sq_throwerror(v, "SetSize(mins, maxs)");
    e->state["minx"] = mn.x; e->state["miny"] = mn.y; e->state["minz"] = mn.z;
    e->state["maxx"] = mx.x; e->state["maxy"] = mx.y; e->state["maxz"] = mx.z; return 0;
}
SQInteger m_eyePosition(HSQUIRRELVM v) { SELF; d->pushVec(d->originOf(*e) + Vec3{0, 0, e->classname == "player" ? 64.f : 0.f}); return 1; }
SQInteger m_entindex(HSQUIRRELVM v) { SELF; sq_pushinteger(v, e->id - 1); return 1; }
SQInteger m_isPlayer(HSQUIRRELVM v) { SELF; sq_pushbool(v, e->classname == "player"); return 1; }
SQInteger m_getTeam(HSQUIRRELVM v) { SELF; sq_pushinteger(v, e->getInt("teamnum")); return 1; }
SQInteger m_setTeam(HSQUIRRELVM v) { SELF; e->kv["teamnum"] = std::to_string(d->argInt(2)); return 0; }
SQInteger m_getOwner(HSQUIRRELVM v) { SELF; auto it = e->state.find("owner"); d->pushEnt(it == e->state.end() ? nullptr : d->entById((int)it->second)); return 1; }
SQInteger m_setOwner(HSQUIRRELVM v) { SELF; Entity* o = d->argEnt(2); if (o) e->state["owner"] = (float)o->id; else e->state.erase("owner"); return 0; }
SQInteger m_preTemplateName(HSQUIRRELVM v) { SELF; sq_pushstring(v, e->targetname.c_str(), -1); return 1; }
SQInteger keyValue(HSQUIRRELVM v, const std::string& val) {
    SELF; std::string k = lowerS(d->argStr(2));
    if (k.empty()) { sq_pushbool(v, SQFalse); return 1; }
    e->kv[k] = val;
    Vec3 p; bool vec = std::sscanf(val.c_str(), "%f %f %f", &p.x, &p.y, &p.z) == 3;
    if (k == "targetname") e->targetname = val;
    else if (k == "origin" && vec) { e->origin = p; if (d->host.setOrigin) d->host.setOrigin(*e, p); }
    else if (k == "angles" && vec) { e->angles = p; if (d->host.setAngles) d->host.setAngles(*e, p); }
    else if (k == "health") e->state["health"] = (float)std::atof(val.c_str());
    else if (k == "model" && d->host.modelChanged) d->host.modelChanged(*e);
    sq_pushbool(v, SQTrue); return 1;
}
SQInteger m_kvString(HSQUIRRELVM v) { D; return keyValue(v, d->argStr(3)); }
SQInteger m_kvInt(HSQUIRRELVM v) { D; return keyValue(v, std::to_string(d->argInt(3))); }
SQInteger m_kvFloat(HSQUIRRELVM v) { D; return keyValue(v, fmtFloat(d->argFloat(3))); }
SQInteger m_kvVector(HSQUIRRELVM v) {
    D; Vec3 p; d->argVec(3, p);
    return keyValue(v, fmtFloat(p.x) + " " + fmtFloat(p.y) + " " + fmtFloat(p.z));
}
SQInteger m_stopSound(HSQUIRRELVM v) { SELF; if (d->host.stopSound) d->host.stopSound(*e, d->argStr(2)); return 0; }
} // namespace

void ScriptSystem::Impl::registerApi() {
    sq_pushroottable(v);
    sqstd_register_bloblib(v);
    sqstd_register_mathlib(v);
    sqstd_register_stringlib(v);
    struct G { const char* n; SQFUNCTION f; };
    static const G globals[] = {
        {"print", g_print}, {"printl", g_printl}, {"Msg", g_print}, {"Time", g_time}, {"FrameTime", g_frameTime},
        {"RandomInt", g_randomInt}, {"RandomFloat", g_randomFloat}, {"EntFire", g_entFire}, {"DoEntFire", g_doEntFire},
        {"EntFireByHandle", g_entFireByHandle}, {"IncludeScript", g_includeScript}, {"DoIncludeScript", g_doIncludeScript},
        {"SendToConsole", g_sendToConsole}, {"GetMapName", g_getMapName},
        {"ScriptPrintMessageCenterAll", g_centerPrint}, {"ScriptPrintMessageChatAll", g_chatPrint},
        {"GetPlayer", g_getPlayer}, {"PlayerInstanceFromIndex", g_playerFromIndex}, {"IsMultiplayer", g_isMultiplayer},
        {"GetBluePlayerIndex", g_blueIndex}, {"GetOrangePlayerIndex", g_orangeIndex}, {"CreateProp", g_createProp},
        {"DispatchParticleEffect", g_dispatchParticle},
        {"AddThinkToEnt", g_addThink}, {"UniqueString", g_uniqueString}, {"Assert", g_assert},
        {"developer", g_zero}, {"GetDeveloperLevel", g_zero}, {"IsDedicatedServer", g_false},
        {"DebugDrawLine", g_noop}, {"DebugDrawBox", g_noop},
    };
    for (auto& g : globals) fn(v, g.n, g.f);

    // Entities
    sq_pushstring(v, "Entities", -1);
    sq_newtable(v);
    static const G finders[] = {
        {"First", e_first}, {"Next", e_next}, {"FindByName", e_findByName}, {"FindByClassname", e_findByClassname},
        {"FindByNameNearest", e_findByNameNearest}, {"FindByClassnameNearest", e_findByClassnameNearest},
        {"FindInSphere", e_findInSphere}, {"FindByClassnameWithin", e_findByClassnameWithin},
        {"FindByNameWithin", e_findByNameWithin}, {"FindByModel", e_findByModel}, {"FindByTarget", e_findByTarget},
    };
    for (auto& g : finders) fn(v, g.n, g.f);
    sq_resetobject(&entitiesTable); sq_getstackobj(v, -1, &entitiesTable); sq_addref(v, &entitiesTable);
    sq_newslot(v, -3, SQFalse);

    // CBaseEntity handle class
    sq_pushstring(v, "CBaseEntity", -1);
    sq_newclass(v, SQFalse);
    sq_settypetag(v, -1, (SQUserPointer)&kEntityTag);
    static const G methods[] = {
        {"_tostring", m_tostring}, {"IsValid", m_isValid}, {"GetName", m_getName}, {"GetClassname", m_getClassname},
        {"GetOrigin", m_getOrigin}, {"SetOrigin", m_setOrigin}, {"GetAbsOrigin", m_getOrigin}, {"SetAbsOrigin", m_setOrigin},
        {"GetAngles", m_getAngles}, {"SetAngles", m_setAngles}, {"GetForwardVector", m_fwd}, {"GetLeftVector", m_left},
        {"GetUpVector", m_up}, {"SetForwardVector", m_setForward}, {"GetVelocity", m_getVelocity}, {"SetVelocity", m_setVelocity},
        {"GetHealth", m_getHealth}, {"SetHealth", m_setHealth}, {"GetMaxHealth", m_getMaxHealth}, {"SetMaxHealth", m_setMaxHealth},
        {"Destroy", m_destroy}, {"GetScriptScope", m_getScriptScope}, {"ValidateScriptScope", m_validateScriptScope},
        {"GetScriptId", m_getScriptId}, {"ConnectOutput", m_connectOutput}, {"DisconnectOutput", m_disconnectOutput},
        {"EmitSound", m_emitSound}, {"StopSound", m_stopSound}, {"PrecacheSoundScript", g_noop},
        {"GetModelName", m_getModelName}, {"SetModel", m_setModel},
        {"GetMoveParent", m_getMoveParent}, {"GetRootMoveParent", m_getRootMoveParent}, {"FirstMoveChild", m_firstMoveChild},
        {"NextMovePeer", m_nextMovePeer}, {"GetBoundingMins", m_boundsMins}, {"GetBoundingMaxs", m_boundsMaxs},
        {"GetCenter", m_center}, {"SetSize", m_setSize}, {"EyePosition", m_eyePosition}, {"entindex", m_entindex},
        {"IsPlayer", m_isPlayer}, {"GetTeam", m_getTeam}, {"SetTeam", m_setTeam}, {"GetOwner", m_getOwner},
        {"SetOwner", m_setOwner}, {"GetPreTemplateName", m_preTemplateName},
        {"__KeyValueFromString", m_kvString}, {"__KeyValueFromInt", m_kvInt}, {"__KeyValueFromFloat", m_kvFloat},
        {"__KeyValueFromVector", m_kvVector},
    };
    for (auto& g : methods) fn(v, g.n, g.f);
    sq_resetobject(&entClass); sq_getstackobj(v, -1, &entClass); sq_addref(v, &entClass);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);   // root

    // Vector (script-defined)
    runChunk(kBootstrap, "<refract bootstrap>", nullptr);
    sq_pushroottable(v);
    sq_pushstring(v, "Vector", -1);
    if (SQ_SUCCEEDED(sq_get(v, -2))) { sq_resetobject(&vecClass); sq_getstackobj(v, -1, &vecClass); sq_addref(v, &vecClass); sq_pop(v, 1); }
    else RF_LOG("vscript error: bootstrap failed (no Vector class)");
    sq_pop(v, 1);
}

void ScriptSystem::Impl::registerInputs() {
    auto cell = alive;
    auto codeOf = [](std::string p) { for (auto& c : p) if (c == '`') c = '"'; return p; };
    ents->onInput("*", "runscriptcode", [cell, codeOf](EntitySystem&, Entity& e, const std::string& p, Entity* a, Entity* c) {
        Impl* d = *cell; if (!d || !d->v) return false;
        HSQOBJECT* s = d->scopeOf(e, true);
        d->setScopeVar(*s, "activator", a); d->setScopeVar(*s, "caller", c);
        d->runChunk(codeOf(p), "RunScriptCode(" + (e.targetname.empty() ? e.classname : e.targetname) + ")", s);
        return true;
    });
    ents->onInput("*", "runscriptfile", [cell](EntitySystem&, Entity& e, const std::string& p, Entity* a, Entity* c) {
        Impl* d = *cell; if (!d || !d->v) return false;
        HSQOBJECT* s = d->scopeOf(e, true);
        d->setScopeVar(*s, "activator", a); d->setScopeVar(*s, "caller", c);
        d->runFile(p, s);
        return true;
    });
    ents->onInput("*", "callscriptfunction", [cell](EntitySystem&, Entity& e, const std::string& p, Entity* a, Entity* c) {
        Impl* d = *cell; if (!d || !d->v) return false;
        HSQOBJECT* s = d->scopeOf(e, false);
        bool found = false;
        if (s) d->callScopeFn(*s, p, a, c, true, &found);
        if (!found) d->reportError("CallScriptFunction: " + p + " not found in the scope of " + (e.targetname.empty() ? e.classname : e.targetname));
        return true;
    });
}

// ============================================================================ ScriptSystem
ScriptSystem::ScriptSystem() : d_(std::make_unique<Impl>()) { d_->owner = this; }
ScriptSystem::~ScriptSystem() { shutdown(); if (g_impl == d_.get()) g_impl = nullptr; }

void ScriptSystem::init(EntitySystem& ents, Vfs& vfs, ScriptHost host) {
    shutdown();
    Impl& d = *d_;
    d.ents = &ents; d.vfs = &vfs; d.host = std::move(host);
    d.missing.clear(); d.ignoredConsole.clear(); d.errorSeen.clear(); d.errors = 0; d.lastError.clear(); d.unique = 0;
    d.v = sq_open(1024);
    g_impl = &d;
    sq_setforeignptr(d.v, &d);
    sq_setprintfunc(d.v, printFn, errFn);
    sq_setcompilererrorhandler(d.v, compileErr);
    sq_newclosure(d.v, runtimeErr, 0);
    sq_seterrorhandler(d.v);
    sq_enabledebuginfo(d.v, SQTrue);   // line numbers in error reports
    d.registerApi();
    d.registerInputs();
}

void ScriptSystem::shutdown() {
    d_->flushPrint();
    d_->close();
}

bool ScriptSystem::active() const { return d_->v != nullptr; }

void ScriptSystem::mapSpawn() {
    Impl& d = *d_;
    if (!d.v) return;
    d.runFile("mapspawn", nullptr, true);
    if (!d.host.mapName.empty()) d.runFile("maps/" + d.host.mapName, nullptr, true);   // per-map script (optional)
    auto& all = d.ents->all();
    std::vector<int> spawned;
    for (size_t i = 0; i < all.size(); i++) {
        Entity& e = all[i];
        if (e.removed) continue;
        std::string files = e.get("vscripts"), think = e.get("thinkfunction");
        bool isScript = e.classname == "logic_script";
        if (files.empty() && think.empty() && !isScript) continue;
        HSQOBJECT* s = d.scopeOf(e, true);
        if (isScript) {   // EntityGroup[0..15] from Group00..Group15
            sq_pushobject(d.v, *s);
            sq_pushstring(d.v, "EntityGroup", -1);
            sq_newarray(d.v, 0);
            for (int g = 0; g < 16; g++) {
                char k[16]; std::snprintf(k, sizeof k, "group%02d", g);
                std::string n = e.get(k);
                d.pushEnt(n.empty() ? nullptr : d.findNamed(n));
                sq_arrayappend(d.v, -2);
            }
            sq_newslot(d.v, -3, SQFalse);
            sq_pop(d.v, 1);
        }
        std::istringstream ss(files); std::string f;
        while (ss >> f) d.runFile(f, s);
        if (!think.empty()) d.thinks[e.id] = {think, d.ents->time()};
        spawned.push_back(e.id);
    }
    for (int id : spawned) {
        HSQOBJECT* s = d.scopes.count(id) ? &d.scopes[id] : nullptr;
        if (!s) continue;
        d.callScopeFn(*s, "Precache", nullptr, nullptr, false);
        d.callScopeFn(*s, "OnPostSpawn", nullptr, nullptr, false);
    }
    RF_LOG("vscript: map spawn done (%zu scripted entities, %d errors)", spawned.size(), d.errors);
}

void ScriptSystem::tick(float dt) {
    Impl& d = *d_;
    if (!d.v) return;
    d.frameTime = dt;
    float now = d.ents->time();
    std::vector<int> due;
    for (auto& [id, t] : d.thinks) if (t.next <= now + 1e-4f) due.push_back(id);
    std::sort(due.begin(), due.end());
    for (int id : due) {
        auto it = d.thinks.find(id);
        if (it == d.thinks.end()) continue;
        Entity* e = d.entById(id);
        HSQOBJECT* s = e ? d.scopeOf(*e, false) : nullptr;
        if (!e || !s) { d.thinks.erase(it); continue; }
        std::string f = it->second.fn;
        it->second.next = now + 0.1f;   // default interval (also after an error)
        bool found = false, hasRet = false; float ret = 0;
        d.callScopeFn(*s, f, nullptr, nullptr, false, &found, &ret, &hasRet);
        if (!found) { d.reportError("think function " + f + " not found in the scope of " + (e->targetname.empty() ? e->classname : e->targetname)); d.thinks.erase(id); continue; }
        auto it2 = d.thinks.find(id);
        if (it2 != d.thinks.end() && it2->second.fn == f && hasRet) it2->second.next = now + std::max(0.f, ret);
    }
}

bool ScriptSystem::run(const std::string& code, const std::string& chunkName, Entity* self) {
    if (!d_->v) return false;
    HSQOBJECT* s = self ? d_->scopeOf(*self, true) : nullptr;
    return d_->runChunk(code, chunkName, s);
}

bool ScriptSystem::runFile(const std::string& file, Entity* self) {
    if (!d_->v) return false;
    HSQOBJECT* s = self ? d_->scopeOf(*self, true) : nullptr;
    return d_->runFile(file, s);
}

bool ScriptSystem::callFunction(Entity& self, const std::string& f, Entity* activator, Entity* caller) {
    if (!d_->v) return false;
    HSQOBJECT* s = d_->scopeOf(self, false);
    bool found = false;
    bool ok = s && d_->callScopeFn(*s, f, activator, caller, true, &found);
    if (!found) d_->reportError("function " + f + " not found in the scope of " + (self.targetname.empty() ? self.classname : self.targetname));
    return ok && found;
}

std::string ScriptSystem::eval(const std::string& expr) {
    Impl& d = *d_;
    if (!d.v) return "<error>";
    SQInteger top = sq_gettop(d.v);
    std::string code = "return (" + expr + ");", r = "<error>";
    if (SQ_SUCCEEDED(sq_compilebuffer(d.v, code.c_str(), (SQInteger)code.size(), "eval", SQTrue))) {
        sq_pushroottable(d.v);
        if (d.callTop(1, true)) r = d.argStr(sq_gettop(d.v), "null");
    }
    sq_settop(d.v, top);
    d.flushPrint();
    return r;
}

int ScriptSystem::errorCount() const { return d_->errors; }
const std::string& ScriptSystem::lastError() const { return d_->lastError; }

} // namespace rf
