// Entity system + Source-style entity I/O. Clean-room implementation (MIT) written from observed game behaviour.
#include "game/entities.h"
#include "core/log.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace rf {

static std::mt19937& rng() { static std::mt19937 r(1234567u); return r; }
static float frand(float a, float b) { return std::uniform_real_distribution<float>(a, std::max(a, b))(rng()); }

std::string EntitySystem::lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
static bool ieq(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
}
static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}
static Vec3 parseVec(const std::string& s) { Vec3 v; std::sscanf(s.c_str(), "%f %f %f", &v.x, &v.y, &v.z); return v; }
static std::string fmtNum(float v) {
    char b[32];
    if (std::fabs(v - std::round(v)) < 1e-5f) std::snprintf(b, sizeof b, "%d", (int)std::lround(v));
    else std::snprintf(b, sizeof b, "%g", v);
    return b;
}

std::string Entity::get(const std::string& k, const std::string& def) const {
    auto it = kv.find(k); return it == kv.end() ? def : it->second;
}
float Entity::getFloat(const std::string& k, float def) const {
    auto it = kv.find(k); if (it == kv.end() || it->second.empty()) return def;
    return (float)std::atof(it->second.c_str());
}
int Entity::getInt(const std::string& k, int def) const {
    auto it = kv.find(k); if (it == kv.end() || it->second.empty()) return def;
    return std::atoi(it->second.c_str());
}

// Split an output value into fields. Portal 2 uses ESC (0x1B); older maps use ','.
static bool parseOutputValue(const std::string& v, char sepHint, Output& o) {
    char sep = v.find('\x1b') != std::string::npos ? '\x1b' : sepHint;
    std::vector<std::string> f;
    size_t st = 0;
    for (size_t i = 0; i <= v.size(); i++)
        if (i == v.size() || v[i] == sep) { f.push_back(v.substr(st, i - st)); st = i + 1; }
    if (f.size() < 5) return false;
    if (f.size() > 5) {   // parameter contained the separator: re-join the middle
        std::string p = f[2];
        for (size_t i = 3; i + 2 < f.size(); i++) p += sep + f[i];
        f = {f[0], f[1], p, f[f.size() - 2], f[f.size() - 1]};
    }
    o.target = trim(f[0]);
    o.input = EntitySystem::lower(trim(f[1]));
    o.param = f[2];
    o.delay = (float)std::atof(f[3].c_str());
    o.times = f[4].empty() ? -1 : std::atoi(f[4].c_str());
    if (o.times == 0) o.times = -1;
    return !o.target.empty() && !o.input.empty();
}

static bool looksLikeOutputKey(const std::string& k) {
    return k.rfind("on", 0) == 0 || k.rfind("out", 0) == 0 || k == "pressed" || k == "unpressed";
}

void EntitySystem::clear() {
    ents_.clear(); queue_.clear(); fired_.clear(); inputsSeen_.clear();
    time_ = 0; seq_ = 0; spawned_ = false;
}

void EntitySystem::load(const std::vector<BspEntity>& src) {
    clear();
    ents_.reserve(src.size() + 512);
    for (const BspEntity& be : src) {
        Entity e;
        e.id = (int)ents_.size() + 1;
        e.kv = be.kv;
        e.classname = lower(be.get("classname"));
        e.targetname = be.get("targetname");
        e.origin = be.vec("origin");
        e.angles = be.vec("angles");
        for (const auto& [k, v] : be.all) {
            bool esc = v.find('\x1b') != std::string::npos;
            if (!esc && !looksLikeOutputKey(k)) continue;
            Output o;
            if (!parseOutputValue(v, ',', o)) continue;
            o.name = k;
            e.outputs.push_back(std::move(o));
        }
        if (e.getInt("startdisabled") != 0) e.enabled = false;
        ents_.push_back(std::move(e));
    }
}

Entity* EntitySystem::spawn(const std::string& classname, const std::string& targetname) {
    if (ents_.size() >= ents_.capacity()) { if (log) log("entity reserve exhausted"); return nullptr; }
    Entity e;
    e.id = (int)ents_.size() + 1;
    e.classname = lower(classname);
    e.targetname = targetname;
    e.kv["classname"] = e.classname;
    if (!targetname.empty()) e.kv["targetname"] = targetname;
    ents_.push_back(std::move(e));
    return &ents_.back();
}

Entity* EntitySystem::byId(int id) {
    if (id <= 0 || id > (int)ents_.size()) return nullptr;
    Entity& e = ents_[id - 1];
    return e.removed ? nullptr : &e;
}

std::vector<Entity*> EntitySystem::findByClass(const std::string& cls) {
    std::vector<Entity*> r;
    std::string lc = lower(cls);
    bool wild = !lc.empty() && lc.back() == '*';
    if (wild) lc.pop_back();
    for (auto& e : ents_) {
        if (e.removed) continue;
        if (wild ? e.classname.compare(0, lc.size(), lc) == 0 : e.classname == lc) r.push_back(&e);
    }
    return r;
}

std::vector<Entity*> EntitySystem::findByName(const std::string& name, Entity* activator, Entity* caller, Entity* self) {
    std::vector<Entity*> r;
    if (name.empty()) return r;
    if (name[0] == '!') {
        std::string n = lower(name);
        Entity* x = nullptr;
        if (n == "!activator") x = activator;
        else if (n == "!caller") x = caller;
        else if (n == "!self") x = self;
        else if (n == "!player" || n == "!pvsplayer" || n == "!picker") {
            auto p = findByClass("player"); if (!p.empty()) x = p[0];
        }
        else if (n.rfind("!entid:", 0) == 0) x = byId(std::atoi(n.c_str() + 7));   // by handle (VScript EntFireByHandle)
        if (x && !x->removed) r.push_back(x);
        return r;
    }
    bool wild = name.back() == '*';
    std::string pre = wild ? name.substr(0, name.size() - 1) : name;
    for (auto& e : ents_) {
        if (e.removed || e.targetname.empty()) continue;
        if (wild) {
            if (e.targetname.size() >= pre.size() && ieq(e.targetname.substr(0, pre.size()), pre)) r.push_back(&e);
        } else if (ieq(e.targetname, name)) r.push_back(&e);
    }
    if (r.empty() && !wild) r = findByClass(name);   // the engine falls back to classname when no name matches
    return r;
}

void EntitySystem::onInput(const std::string& cls, const std::string& input, InputHandler h) {
    inputs_[lower(cls)][lower(input)] = std::move(h);
}
void EntitySystem::onThink(const std::string& cls, ThinkFn f) { thinks_[lower(cls)].push_back(std::move(f)); }

void EntitySystem::fireOutput(Entity& self, const std::string& name, Entity* activator, const std::string& overrideParam) {
    std::string ln = lower(name);
    fired_[lower(self.targetname) + ":" + ln]++;
    if (log) log("output " + (self.targetname.empty() ? self.classname : self.targetname) + "." + name);
    for (auto& o : self.outputs) {
        if (o.name != ln || o.times == 0) continue;
        std::string param = o.param.empty() ? overrideParam : o.param;
        sendInput(o.target, o.input, param, o.delay, activator, &self);
        if (o.times > 0) o.times--;
    }
    self.outputs.erase(std::remove_if(self.outputs.begin(), self.outputs.end(), [](const Output& o) { return o.times == 0; }),
                       self.outputs.end());
}

void EntitySystem::sendInput(const std::string& target, const std::string& input, const std::string& param, float delay,
                             Entity* activator, Entity* caller) {
    Event ev{time_ + std::max(0.f, delay), seq_++, target, lower(input), param, activator ? activator->id : 0, caller ? caller->id : 0};
    queue_.push_back(std::move(ev));
}

void EntitySystem::cancelPending(int callerId) {
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [&](const Event& e) { return e.caller == callerId; }), queue_.end());
}

int EntitySystem::firedCount(const std::string& tn, const std::string& out) const {
    auto it = fired_.find(lower(tn) + ":" + lower(out)); return it == fired_.end() ? 0 : it->second;
}
int EntitySystem::inputCount(const std::string& tn, const std::string& in) const {
    auto it = inputsSeen_.find(lower(tn) + ":" + lower(in)); return it == inputsSeen_.end() ? 0 : it->second;
}

void EntitySystem::deliver(const Event& ev) {
    Entity* act = byId(ev.activator);
    Entity* cal = byId(ev.caller);
    auto targets = findByName(ev.target, act, cal, cal);
    if (targets.empty() && log) log("input " + ev.input + " -> no target '" + ev.target + "'");
    for (Entity* t : targets) {
        if (t->removed) continue;
        inputsSeen_[lower(t->targetname) + ":" + ev.input]++;
        if (log) log("input " + (t->targetname.empty() ? t->classname : t->targetname) + "." + ev.input + "(" + ev.param + ")");
        bool handled = false;
        auto ci = inputs_.find(t->classname);
        if (ci != inputs_.end()) {
            auto h = ci->second.find(ev.input);
            if (h != ci->second.end()) handled = h->second(*this, *t, ev.param, act, cal);
        }
        if (!handled) handled = builtinInput(*t, ev.input, ev.param, act, cal);
        if (!handled) {
            auto gi = inputs_.find("*");
            if (gi != inputs_.end()) {
                auto h = gi->second.find(ev.input);
                if (h != gi->second.end()) handled = h->second(*this, *t, ev.param, act, cal);
            }
        }
        if (!handled && log) log("unhandled input " + t->classname + "." + ev.input);
    }
}

// ---------------------------------------------------------------- built-in inputs
static bool parseAddOutput(const std::string& p, Output& o) {
    // "OutputName target:input:param:delay:times"
    size_t sp = p.find(' ');
    if (sp == std::string::npos) return false;
    std::string rest = trim(p.substr(sp + 1));
    if (std::count(rest.begin(), rest.end(), ':') < 4) return false;
    if (!parseOutputValue(rest, ':', o)) return false;
    o.name = EntitySystem::lower(trim(p.substr(0, sp)));
    return true;
}

bool EntitySystem::builtinInput(Entity& e, const std::string& in, const std::string& param, Entity* act, Entity* cal) {
    auto& st = e.state;
    // ----- generic inputs (every entity)
    if (in == "addoutput") {
        Output o;
        if (parseAddOutput(param, o)) { e.outputs.push_back(o); return true; }
        std::string p = trim(param);
        size_t sp = p.find(' ');
        std::string k = lower(sp == std::string::npos ? p : p.substr(0, sp));
        std::string v = sp == std::string::npos ? "" : trim(p.substr(sp + 1));
        if (k.empty()) return true;
        e.kv[k] = v;
        if (k == "targetname") e.targetname = v;
        else if (k == "origin") e.origin = parseVec(v);
        else if (k == "angles") e.angles = parseVec(v);
        return true;
    }
    if (in == "kill") { fireOutput(e, "OnKilled", act); e.removed = true; return true; }
    if (in == "killhierarchy") {
        std::vector<Entity*> stack{&e};
        while (!stack.empty()) {
            Entity* x = stack.back(); stack.pop_back();
            x->removed = true;
            if (x->targetname.empty()) continue;
            for (auto& c : ents_) if (!c.removed && ieq(c.get("parentname"), x->targetname)) stack.push_back(&c);
        }
        return true;
    }
    if (in.rfind("fireuser", 0) == 0 && in.size() == 9 && in[8] >= '1' && in[8] <= '4') {
        fireOutput(e, std::string("OnUser") + in[8], act, param); return true;
    }

    const std::string& c = e.classname;
    // ----- logic_relay
    if (c == "logic_relay") {
        if (in == "trigger") {
            if (!e.enabled) return true;
            if (st.count("waiting") && st["waiting"] > 0) return true;
            fireOutput(e, "OnTrigger", act);
            if (e.spawnflags() & 1) e.removed = true;                       // only trigger once
            else if (!(e.spawnflags() & 2)) st["waiting"] = 0;                // (fast retrigger is the default here)
            return true;
        }
        if (in == "enable") { e.enabled = true; return true; }
        if (in == "disable") { e.enabled = false; return true; }
        if (in == "toggle") { e.enabled = !e.enabled; return true; }
        if (in == "cancelpending") { cancelPending(e.id); return true; }
        if (in == "enablerefire") { st["waiting"] = 0; return true; }
    }
    // ----- logic_auto has no inputs besides the generic ones
    // ----- logic_timer
    if (c == "logic_timer") {
        auto refire = [&] {
            float t = e.getInt("userandomtime") ? frand(e.getFloat("lowerrandombound"), e.getFloat("upperrandombound"))
                                               : e.getFloat("refiretime", 1.f);
            st["next"] = time_ + std::max(0.01f, t);
        };
        if (in == "enable") { if (!e.enabled) { e.enabled = true; refire(); } return true; }
        if (in == "disable") { e.enabled = false; return true; }
        if (in == "toggle") { e.enabled = !e.enabled; if (e.enabled) refire(); return true; }
        if (in == "refiretime") { e.kv["refiretime"] = param; refire(); return true; }
        if (in == "resettimer") { refire(); return true; }
        if (in == "firetimer") { fireOutput(e, "OnTimer", act); refire(); return true; }
        if (in == "addtotimer") { st["next"] += (float)std::atof(param.c_str()); return true; }
        if (in == "subtractfromtimer") { st["next"] -= (float)std::atof(param.c_str()); return true; }
        if (in == "lowerrandombound") { e.kv["lowerrandombound"] = param; return true; }
        if (in == "upperrandombound") { e.kv["upperrandombound"] = param; return true; }
    }
    // ----- math_counter
    if (c == "math_counter") {
        float mn = e.getFloat("min"), mx = e.getFloat("max");
        if (!st.count("value")) st["value"] = e.getFloat("startvalue");
        auto set = [&](float v, bool fire) {
            float old = st["value"];
            if (mn != 0 || mx != 0) {
                if (v >= mx) { v = mx; if (fire && !st["hitmax"]) { st["hitmax"] = 1; fireOutput(e, "OnHitMax", act); } }
                else st["hitmax"] = 0;
                if (v <= mn) { v = mn; if (fire && !st["hitmin"]) { st["hitmin"] = 1; fireOutput(e, "OnHitMin", act); } }
                else st["hitmin"] = 0;
                if (fire && old == mn && v != mn) fireOutput(e, "OnChangedFromMin", act);
                if (fire && old == mx && v != mx) fireOutput(e, "OnChangedFromMax", act);
            }
            st["value"] = v;
            if (fire) fireOutput(e, "OutValue", act, fmtNum(v));
        };
        float p = (float)std::atof(param.c_str());
        if (!e.enabled && in != "enable") return true;
        if (in == "add") { set(st["value"] + p, true); return true; }
        if (in == "subtract") { set(st["value"] - p, true); return true; }
        if (in == "multiply") { set(st["value"] * p, true); return true; }
        if (in == "divide") { if (p != 0) set(st["value"] / p, true); return true; }
        if (in == "setvalue") { set(p, true); return true; }
        if (in == "setvaluenofire") { set(p, false); return true; }
        if (in == "getvalue") { fireOutput(e, "OnGetValue", act, fmtNum(st["value"])); return true; }
        if (in == "sethitmax" || in == "setmaxvalue") { e.kv["max"] = param; return true; }
        if (in == "sethitmin" || in == "setminvalue") { e.kv["min"] = param; return true; }
        if (in == "enable") { e.enabled = true; return true; }
        if (in == "disable") { e.enabled = false; return true; }
    }
    // ----- logic_compare
    if (c == "logic_compare") {
        if (!st.count("value")) st["value"] = e.getFloat("initialvalue");
        auto compare = [&] {
            float v = st["value"], cv = e.getFloat("comparevalue");
            if (v < cv) fireOutput(e, "OnLessThan", act, fmtNum(v));
            if (v == cv) fireOutput(e, "OnEqualTo", act, fmtNum(v));
            if (v != cv) fireOutput(e, "OnNotEqualTo", act, fmtNum(v));
            if (v > cv) fireOutput(e, "OnGreaterThan", act, fmtNum(v));
        };
        float p = (float)std::atof(param.c_str());
        if (in == "setvalue") { st["value"] = p; return true; }
        if (in == "setvaluecompare") { st["value"] = p; compare(); return true; }
        if (in == "setcomparevalue") { e.kv["comparevalue"] = param; return true; }
        if (in == "setcomparevaluecompare") { e.kv["comparevalue"] = param; compare(); return true; }
        if (in == "compare") { compare(); return true; }
    }
    // ----- logic_branch
    if (c == "logic_branch") {
        if (!st.count("value")) st["value"] = e.getFloat("initialvalue") != 0 ? 1.f : 0.f;
        auto test = [&] { fireOutput(e, st["value"] != 0 ? "OnTrue" : "OnFalse", act); };
        bool b = std::atof(param.c_str()) != 0;
        if (in == "setvalue") { st["value"] = b; return true; }
        if (in == "setvaluetest") { st["value"] = b; test(); return true; }
        if (in == "toggle") { st["value"] = st["value"] == 0; return true; }
        if (in == "toggletest") { st["value"] = st["value"] == 0; test(); return true; }
        if (in == "test") { test(); return true; }
    }
    // ----- logic_case
    if (c == "logic_case") {
        if (in == "invalue") {
            for (int i = 1; i <= 16; i++) {
                char k[16]; std::snprintf(k, sizeof k, "case%02d", i);
                auto it = e.kv.find(k);
                if (it != e.kv.end() && ieq(trim(it->second), trim(param))) {
                    char o[16]; std::snprintf(o, sizeof o, "OnCase%02d", i);
                    fireOutput(e, o, act, param); return true;
                }
            }
            fireOutput(e, "OnDefault", act, param); return true;
        }
        if (in == "pickrandom" || in == "pickrandomshuffle") {
            std::vector<int> ids;
            for (int i = 1; i <= 16; i++) { char k[16]; std::snprintf(k, sizeof k, "case%02d", i); if (e.kv.count(k)) ids.push_back(i); }
            if (ids.empty()) for (int i = 1; i <= 16; i++) { char o[16]; std::snprintf(o, sizeof o, "oncase%02d", i);
                for (auto& out : e.outputs) if (out.name == o) { ids.push_back(i); break; } }
            if (!ids.empty()) {
                int pick = ids[std::uniform_int_distribution<int>(0, (int)ids.size() - 1)(rng())];
                char o[16]; std::snprintf(o, sizeof o, "OnCase%02d", pick);
                fireOutput(e, o, act);
            }
            return true;
        }
    }
    // ----- generic enable/disable last so class handlers can override it
    if (in == "enable") { e.enabled = true; return true; }
    if (in == "disable") { e.enabled = false; return true; }
    if (in == "toggle") { e.enabled = !e.enabled; return true; }
    return false;
}

void EntitySystem::builtinThink(Entity& e, float dt) {
    if (e.classname == "logic_timer") {
        auto& st = e.state;
        if (!e.enabled) return;
        if (!st.count("next")) {
            float t = e.getInt("userandomtime") ? frand(e.getFloat("lowerrandombound"), e.getFloat("upperrandombound"))
                                               : e.getFloat("refiretime", 1.f);
            st["next"] = time_ + std::max(0.01f, t);
        }
        if (time_ >= st["next"]) {
            if (e.spawnflags() & 1) {   // oscillator: alternate OnTimerHigh / OnTimerLow
                st["osc"] = st["osc"] == 0 ? 1.f : 0.f;
                fireOutput(e, st["osc"] != 0 ? "OnTimerHigh" : "OnTimerLow", nullptr);
            } else fireOutput(e, "OnTimer", nullptr);
            float t = e.getInt("userandomtime") ? frand(e.getFloat("lowerrandombound"), e.getFloat("upperrandombound"))
                                               : e.getFloat("refiretime", 1.f);
            st["next"] = std::max(st["next"] + std::max(0.01f, t), time_ + 0.001f);
        }
    }
}

void EntitySystem::update(float dt) {
    if (!spawned_) {
        spawned_ = true;
        for (size_t i = 0; i < ents_.size(); i++) {
            Entity& e = ents_[i];
            if (e.removed) continue;
            if (e.classname == "logic_relay") fireOutput(e, "OnSpawn", nullptr);
            if (e.classname == "math_counter") e.state["value"] = e.getFloat("startvalue");
        }
        for (size_t i = 0; i < ents_.size(); i++) {
            Entity& e = ents_[i];
            if (e.removed || e.classname != "logic_auto") continue;
            fireOutput(e, "OnMapSpawn", nullptr);
            fireOutput(e, "OnNewGame", nullptr);
            if (e.spawnflags() & 1) e.removed = true;
        }
    }
    time_ += dt;
    int guard = 0;
    while (guard++ < 20000) {
        // earliest due event (ties: FIFO by sequence)
        int best = -1;
        for (int i = 0; i < (int)queue_.size(); i++) {
            const Event& e = queue_[i];
            if (e.due > time_ + 1e-6f) continue;
            if (best < 0 || e.due < queue_[best].due || (e.due == queue_[best].due && e.seq < queue_[best].seq)) best = i;
        }
        if (best < 0) break;
        Event ev = std::move(queue_[best]);
        queue_.erase(queue_.begin() + best);
        deliver(ev);
    }
    if (guard >= 20000 && log) log("entity I/O: event storm, deferring");
    for (size_t i = 0; i < ents_.size(); i++) {
        Entity& e = ents_[i];
        if (e.removed) continue;
        builtinThink(e, dt);
        auto it = thinks_.find(e.classname);
        if (it != thinks_.end()) for (auto& f : it->second) f(*this, ents_[i], dt);
    }
    auto it = thinks_.find("*");
    if (it != thinks_.end()) for (size_t i = 0; i < ents_.size(); i++) if (!ents_[i].removed) for (auto& f : it->second) f(*this, ents_[i], dt);
}

} // namespace rf
