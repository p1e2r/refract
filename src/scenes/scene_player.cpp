// Choreographed scene playback + scene entity classes - clean-room implementation, MIT.
#include "scenes/scene_player.h"
#include "game/entities.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace rf {

static std::string lowerS(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

static bool isAnimType(SceneEventType t) {
    switch (t) {
        case SceneEventType::Expression: case SceneEventType::Gesture: case SceneEventType::Sequence:
        case SceneEventType::FlexAnimation: case SceneEventType::LookAt: case SceneEventType::MoveTo:
        case SceneEventType::Face: case SceneEventType::Generic: case SceneEventType::Camera:
        case SceneEventType::Script: return true;
        default: return false;
    }
}

// ---------------------------------------------------------------- ScenePlayer
ScenePlayer::ScenePlayer(Scene scene, SceneHost* host) : scene_(std::move(scene)), host_(host) {}
ScenePlayer::~ScenePlayer() { stopSounds(); }

std::vector<std::string> ScenePlayer::actorNames() const {
    std::vector<std::string> v;
    for (auto& a : scene_.actors) if (a.active && !a.name.empty()) v.push_back(a.name);
    return v;
}

void ScenePlayer::start() {
    // Speech events follow the real sound length unless marked fixed-length (like the original tools do when
    // a scene is loaded): adjust in our private copy.
    if (host_ && host_->soundDuration) {
        for (auto& a : scene_.actors)
            for (auto& c : a.channels)
                for (auto& e : c.events)
                    if (e.type == SceneEventType::Speak && !(e.flags & SceneFlag::FixedLength)) {
                        float d = host_->soundDuration(e.param);
                        if (d > 0) e.end = e.start + d;
                    }
    }
    slots_.clear();
    for (auto& r : scene_.flatten()) {
        Slot s; s.ev = r.ev; s.actor = *r.actor;
        s.loopsLeft = r.ev->type == SceneEventType::Loop ? r.ev->loopCount : 0;
        slots_.push_back(std::move(s));
    }
    duration_ = scene_.duration();
    t_ = 0;
    fired_.clear();
    cancelAtInterrupt_ = false;
    state_ = State::Playing;
    advanceTo(0);
}

void ScenePlayer::pause() { if (state_ == State::Playing) state_ = State::Paused; }
void ScenePlayer::resume() { if (state_ == State::Paused || state_ == State::WaitingResume) state_ = State::Playing; }

void ScenePlayer::stopSounds() {
    for (auto& s : slots_)
        if (s.sound) { if (host_ && host_->stopSound) host_->stopSound(s.sound); s.sound = 0; }
}

void ScenePlayer::cancel() {
    if (!active() && state_ != State::Idle) return;
    stopSounds();
    for (auto& s : slots_) if (s.fired && !s.ended) endEvent(s);
    state_ = State::Canceled;
}

void ScenePlayer::cancelAtNextInterrupt() {
    if (!active()) return;
    bool ahead = false;
    for (auto& s : slots_)
        if (s.ev->type == SceneEventType::Interrupt && std::max(s.ev->start, s.ev->end) >= t_) ahead = true;
    if (!ahead) { cancel(); return; }
    cancelAtInterrupt_ = true;
}

void ScenePlayer::fire(Slot& s) {
    const SceneEvent& e = *s.ev;
    s.fired = true;
    fired_.push_back({e.type, s.actor, e.name, e.param, t_});
    if (host_ && host_->log) host_->log("scene " + scene_.file + " t=" + std::to_string(t_) + " " + sceneEventTypeName(e.type) +
                                        " " + s.actor + " '" + e.param + "'");
    int ent = 0; Vec3 pos{};
    bool resolved = !s.actor.empty() && resolveActor && resolveActor(s.actor, ent, pos);
    s.entity = resolved ? ent : 0;
    switch (e.type) {
        case SceneEventType::Speak: {
            if (host_ && host_->playSound && !e.param.empty()) s.sound = host_->playSound(e.param, s.entity, resolved, pos);
            if (host_ && host_->caption && e.ccType == CaptionType::Master)
                host_->caption(e.ccToken.empty() ? e.param : e.ccToken, std::max(0.5f, e.duration()));
            break;
        }
        case SceneEventType::FireTrigger: {
            int n = std::atoi(e.param.c_str());
            if (n >= 1 && n <= 16 && onTrigger) onTrigger(n);
            break;
        }
        case SceneEventType::SubScene:
            if (onSubScene && !e.param.empty()) onSubScene(e.param);
            break;
        default:
            if (isAnimType(e.type) && host_ && host_->animation) {
                SceneAnimEvent a{e.type, s.actor, s.entity, e.name, e.param, e.param2, e.param3, e.start, e.end, true};
                host_->animation(a);
            }
            break;
    }
    if (e.end <= e.start) s.ended = true;   // instantaneous
}

void ScenePlayer::endEvent(Slot& s) {
    s.ended = true;
    if (isAnimType(s.ev->type) && host_ && host_->animation) {
        const SceneEvent& e = *s.ev;
        SceneAnimEvent a{e.type, s.actor, s.entity, e.name, e.param, e.param2, e.param3, e.start, e.end, false};
        host_->animation(a);
    }
    s.sound = 0;   // a speak event's sound keeps playing to its natural end
}

void ScenePlayer::advanceTo(float target) {
    int guard = 0;
    while (state_ == State::Playing && guard++ < 10000) {
        // next unfired event starting at or before target
        Slot* next = nullptr;
        for (auto& s : slots_) if (!s.fired && s.ev->start <= target) { next = &s; break; }   // slots are start-sorted
        if (!next) break;
        t_ = std::max(t_, next->ev->start);
        // finish events that ended before this point
        for (auto& s : slots_) if (s.fired && !s.ended && s.ev->end <= t_) endEvent(s);
        const SceneEvent& e = *next->ev;
        if (e.type == SceneEventType::Loop) {
            fired_.push_back({e.type, next->actor, e.name, e.param, t_});
            float to = (float)std::atof(e.param.c_str());
            if (next->loopsLeft != 0 && to < e.start) {
                if (next->loopsLeft > 0) next->loopsLeft--;
                float overshoot = target - e.start;
                for (auto& s : slots_)
                    if (s.ev->start >= to) { if (s.fired && !s.ended) endEvent(s); s.fired = false; s.ended = false; }
                t_ = to;
                target = to + overshoot;
            } else {
                next->fired = true; next->ended = true;   // loop count exhausted: pass over it
            }
            continue;
        }
        fire(*next);
        if (e.flags & SceneFlag::ResumeCondition) { state_ = State::WaitingResume; return; }
        if (cancelAtInterrupt_ && e.type == SceneEventType::Interrupt) { cancel(); return; }
    }
    if (state_ != State::Playing) return;
    t_ = std::max(t_, target);
    for (auto& s : slots_) if (s.fired && !s.ended && s.ev->end <= t_) endEvent(s);
    if (cancelAtInterrupt_)
        for (auto& s : slots_)
            if (s.ev->type == SceneEventType::Interrupt && s.ev->start <= t_ && t_ <= std::max(s.ev->start, s.ev->end)) { cancel(); return; }
    // keep positional speech following its actor
    if (host_ && host_->moveSound && resolveActor)
        for (auto& s : slots_)
            if (s.sound && s.entity) { int ent; Vec3 p; if (resolveActor(s.actor, ent, p)) host_->moveSound(s.sound, p); }
    if (t_ >= duration_) {
        bool allDone = true;
        for (auto& s : slots_) if (!s.fired) { allDone = false; break; }
        if (allDone) {
            for (auto& s : slots_) if (!s.ended) endEvent(s);
            state_ = State::Finished;
            if (onFinished) onFinished();
        }
    }
}

void ScenePlayer::update(float dt) {
    if (state_ != State::Playing) return;
    advanceTo(t_ + dt * std::max(0.f, rate));
}

// ---------------------------------------------------------------- SceneManager
SceneManager::SceneManager() {
    // Players talk to `wrap_`, which forwards to the (replaceable) public `host` and records animation events.
    wrap_.playSound = [this](const std::string& s, int e, bool p, Vec3 v) -> uint32_t { return host.playSound ? host.playSound(s, e, p, v) : 0; };
    wrap_.stopSound = [this](uint32_t h) { if (host.stopSound) host.stopSound(h); };
    wrap_.moveSound = [this](uint32_t h, Vec3 v) { if (host.moveSound) host.moveSound(h, v); };
    wrap_.soundDuration = [this](const std::string& s) { return host.soundDuration ? host.soundDuration(s) : 0.f; };
    wrap_.caption = [this](const std::string& t, float d) { if (host.caption) host.caption(t, d); };
    wrap_.log = [this](const std::string& m) { if (host.log) host.log(m); };
    wrap_.animation = [this](const SceneAnimEvent& a) {
        animLog.push_back(a);
        if (animLog.size() > 256) animLog.erase(animLog.begin());
        if (host.animation) host.animation(a);
    };
}
SceneManager::~SceneManager() { detach(); }

static bool isSceneClass(const std::string& c) { return c == "logic_choreographed_scene" || c == "scripted_scene"; }

void SceneManager::detach() {
    running_.clear();   // ScenePlayer dtor stops its sounds
    pending_.clear();
    ents_ = nullptr;
}

ScenePlayer* SceneManager::player(int id) {
    for (auto& r : running_) if (r.id == id) return r.p.get();
    return nullptr;
}
ScenePlayer* SceneManager::playerForEntity(int entityId) {
    for (auto it = running_.rbegin(); it != running_.rend(); ++it)
        if (it->entity == entityId && !it->done && it->p->active()) return it->p.get();
    return nullptr;
}
int SceneManager::activeCount() const {
    int n = 0;
    for (auto& r : running_) if (!r.done && r.p->active()) n++;
    return n;
}

bool SceneManager::resolve(Entity* owner, const std::string& actor, int& entity, Vec3& pos) {
    if (!ents_ || actor.empty()) return false;
    std::string name = actor, la = lowerS(actor);
    if (owner && la.size() == 8 && la.rfind("!target", 0) == 0 && la[7] >= '1' && la[7] <= '8') {
        name = owner->get(std::string("target") + la[7]);
        if (name.empty()) return false;
    }
    auto found = ents_->findByName(name, nullptr, owner, owner);
    if (found.empty() && owner) {
        // a targetN key may name the actor's entity with the VCD actor name as its key value
        for (int i = 1; i <= 8; i++) {
            std::string t = owner->get("target" + std::to_string(i));
            if (!t.empty() && lowerS(t) == la) { found = ents_->findByName(t, nullptr, owner, owner); break; }
        }
    }
    for (Entity* e : found)
        if (!e->removed) {
            entity = e->id; pos = e->origin;
            if (host.positionOf) { Vec3 p; if (host.positionOf(e->id, p)) pos = p; }
            return true;
        }
    return false;
}

bool SceneManager::actorsBusy(const Entity& e, const Scene& s, int self) const {
    std::vector<std::string> mine;
    for (auto& a : s.actors) if (a.active) mine.push_back(lowerS(a.name));
    for (auto& r : running_) {
        if (r.done || !r.p->active() || r.entity == self) continue;
        for (auto& n : r.p->actorNames())
            if (std::find(mine.begin(), mine.end(), lowerS(n)) != mine.end()) return true;
    }
    return false;
}

void SceneManager::begin(Entity& e, std::shared_ptr<const Scene> s, Entity* activator) {
    Running r;
    r.id = nextId_++;
    r.entity = e.id;
    r.activator = activator ? activator->id : 0;
    r.p = std::make_unique<ScenePlayer>(*s, &wrap_);
    ScenePlayer* p = r.p.get();
    int eid = e.id, act = r.activator, rid = r.id;
    p->resolveActor = [this, eid](const std::string& a, int& ent, Vec3& pos) {
        return resolve(ents_ ? ents_->byId(eid) : nullptr, a, ent, pos);
    };
    p->onTrigger = [this, eid, act](int n) {
        if (!ents_) return;
        if (Entity* se = ents_->byId(eid)) ents_->fireOutput(*se, "OnTrigger" + std::to_string(n), ents_->byId(act));
    };
    p->onFinished = [this, eid, act, rid]() {
        if (!ents_) return;
        for (auto& x : running_) if (x.id == rid) x.done = true;
        if (Entity* se = ents_->byId(eid)) ents_->fireOutput(*se, "OnCompletion", ents_->byId(act));
    };
    p->onSubScene = [this](const std::string& f) { playFile(f); };
    if (Entity* se = ents_->byId(eid)) ents_->fireOutput(*se, "OnStart", activator);
    running_.push_back(std::move(r));
    p->start();
}

bool SceneManager::startEntity(Entity& e, Entity* activator) {
    if (!ents_) return false;
    if (playerForEntity(e.id)) return true;   // already playing
    std::string file = e.get("scenefile");
    if (file.empty() || !loader) return false;
    auto s = loader(file);
    if (!s) { if (host.log) host.log("scene: cannot load '" + file + "'"); return false; }
    // busyactor: 0 = start now, 1 = wait for actors (default), 2/3 = interrupt the other scene at its next
    // interrupt event, then start.
    int busy = e.kv.count("busyactor") ? e.getInt("busyactor") : 1;
    if (busy != 0 && actorsBusy(e, *s, e.id)) {
        if (busy >= 2) {
            std::vector<std::string> mine;
            for (auto& a : s->actors) mine.push_back(lowerS(a.name));
            for (auto& r : running_) {
                if (r.done || !r.p->active()) continue;
                for (auto& n : r.p->actorNames())
                    if (std::find(mine.begin(), mine.end(), lowerS(n)) != mine.end()) { r.p->cancelAtNextInterrupt(); break; }
            }
        }
        for (auto& p : pending_) if (p.entity == e.id) return true;
        pending_.push_back({e.id, activator ? activator->id : 0});
        return true;
    }
    begin(e, s, activator);
    return true;
}

int SceneManager::playFile(const std::string& file) {
    if (!ents_ || !loader) return 0;
    auto s = loader(file);
    if (!s) { if (host.log) host.log("scene: cannot load '" + file + "'"); return 0; }
    Running r;
    r.id = nextId_++;
    r.entity = 0;
    r.p = std::make_unique<ScenePlayer>(*s, &wrap_);
    int rid = r.id;
    r.p->resolveActor = [this](const std::string& a, int& ent, Vec3& pos) { return resolve(nullptr, a, ent, pos); };
    r.p->onFinished = [this, rid]() { for (auto& x : running_) if (x.id == rid) x.done = true; };
    r.p->onSubScene = [this](const std::string& f) { playFile(f); };
    ScenePlayer* p = r.p.get();
    running_.push_back(std::move(r));
    p->start();
    return rid;
}

void SceneManager::attach(EntitySystem& ents) {
    detach();
    ents_ = &ents;
    auto withPlayer = [this](Entity& e, auto fn) { if (ScenePlayer* p = playerForEntity(e.id)) fn(*p); return true; };
    for (const char* cls : {"logic_choreographed_scene", "scripted_scene"}) {
        ents.onInput(cls, "start", [this](EntitySystem&, Entity& e, const std::string&, Entity* a, Entity*) { startEntity(e, a); return true; });
        ents.onInput(cls, "pause", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { return withPlayer(e, [](ScenePlayer& p) { p.pause(); }); });
        ents.onInput(cls, "resume", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { return withPlayer(e, [](ScenePlayer& p) { p.resume(); }); });
        ents.onInput(cls, "cancel", [this](EntitySystem& es, Entity& e, const std::string&, Entity* a, Entity*) {
            pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [&](const Pending& p) { return p.entity == e.id; }), pending_.end());
            if (ScenePlayer* p = playerForEntity(e.id)) { p->cancel(); es.fireOutput(e, "OnCanceled", a); }
            return true;
        });
        ents.onInput(cls, "cancelatnextinterrupt", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
            return withPlayer(e, [](ScenePlayer& p) { p.cancelAtNextInterrupt(); });
        });
        ents.onInput(cls, "pitchshift", [=](EntitySystem&, Entity& e, const std::string& prm, Entity*, Entity*) {
            float r = (float)std::atof(prm.c_str());
            return withPlayer(e, [r](ScenePlayer& p) { if (r > 0) p.rate = r; });
        });
        ents.onInput(cls, "reload", [this](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
            if (ScenePlayer* p = playerForEntity(e.id)) p->cancel();
            if (dropCached) dropCached(e.get("scenefile"));
            return true;
        });
        ents.onInput(cls, "trigger", [](EntitySystem& es, Entity& e, const std::string& prm, Entity* a, Entity*) {
            int n = std::atoi(prm.c_str());
            if (n >= 1 && n <= 16) es.fireOutput(e, "OnTrigger" + std::to_string(n), a);
            return true;
        });
        for (int i = 1; i <= 8; i++) {
            std::string key = "target" + std::to_string(i);
            ents.onInput(cls, "settarget" + std::to_string(i), [key](EntitySystem&, Entity& e, const std::string& prm, Entity*, Entity*) {
                e.kv[key] = prm; return true;
            });
        }
        for (const char* noop : {"startwaitingforactor", "stopwaitingforactor", "interjectresponse", "scriptplayerdeath"})
            ents.onInput(cls, noop, [](EntitySystem&, Entity&, const std::string&, Entity*, Entity*) { return true; });
    }
    ents.onInput("logic_scene_list_manager", "shutdown", [this](EntitySystem& es, Entity& m, const std::string&, Entity* a, Entity*) {
        for (int i = 0; i < 16; i++) {
            std::string n = m.get("scene" + std::to_string(i));
            if (n.empty()) continue;
            for (Entity* e : es.findByName(n, a, &m, &m)) {
                pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [&](const Pending& p) { return p.entity == e->id; }), pending_.end());
                if (ScenePlayer* p = playerForEntity(e->id)) { p->cancel(); es.fireOutput(*e, "OnCanceled", a); }
            }
        }
        return true;
    });
}

void SceneManager::update(float dt) {
    if (!ents_) return;
    // entities killed while their scene runs
    for (auto& r : running_)
        if (!r.done && r.entity) { Entity* e = ents_->byId(r.entity); if (!e || e->removed) r.p->cancel(); }
    for (size_t i = 0; i < running_.size(); i++) {   // index loop: callbacks may append (subscenes)
        if (running_[i].done) continue;
        ScenePlayer* p = running_[i].p.get();
        p->update(dt);
        if (!p->active() && p->state() != ScenePlayer::State::Idle) running_[i].done = true;
    }
    // queued scenes waiting for busy actors
    for (size_t i = 0; i < pending_.size();) {
        Entity* e = ents_->byId(pending_[i].entity);
        auto s = (e && !e->removed && loader) ? loader(e->get("scenefile")) : nullptr;
        if (!s) { pending_.erase(pending_.begin() + i); continue; }
        if (actorsBusy(*e, *s, e->id)) { i++; continue; }
        Entity* act = ents_->byId(pending_[i].activator);
        pending_.erase(pending_.begin() + i);
        begin(*e, s, act);
    }
    running_.erase(std::remove_if(running_.begin(), running_.end(), [](const Running& r) { return r.done; }), running_.end());
}

} // namespace rf
