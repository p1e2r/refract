// Co-op support for Sim (included at the end of sim.cpp so it can see the private component types).
// Player 0 is Game's local player. Player 1 is `remote`: its state is swapped into Game for the duration of a call
// (RemoteScope), so every existing per-player routine (carry, mover push, triggers, use) works unchanged for it.
#include "game/sim.h"

namespace rf {

struct Sim::RemoteScope {
    Sim& s; Game& g;
    Vec3 o, v; float p, y; bool d, og; int savedEnt, savedBase;
    explicit RemoteScope(Sim& sim) : s(sim), g(*sim.game_) {
        o = g.origin; v = g.velocity; p = g.pitch; y = g.yaw; d = g.ducked; og = g.onGround;
        g.origin = s.remote.origin; g.velocity = s.remote.velocity; g.pitch = s.remote.pitch; g.yaw = s.remote.yaw;
        g.ducked = s.remote.ducked; g.onGround = s.remote.onGround;
        std::swap(s.carried_, s.carried1_);
        savedEnt = s.playerEnt_; s.playerEnt_ = s.remote.entity;
        savedBase = s.playerPortalBase_; s.playerPortalBase_ = 2;
        for (auto& t : s.trigs_) std::swap(t->playerInside, t->playerInside2);
    }
    ~RemoteScope() {
        s.remote.origin = g.origin; s.remote.velocity = g.velocity; s.remote.onGround = g.onGround; s.remote.ducked = g.ducked;
        g.origin = o; g.velocity = v; g.pitch = p; g.yaw = y; g.ducked = d; g.onGround = og;
        std::swap(s.carried_, s.carried1_);
        s.playerEnt_ = savedEnt; s.playerPortalBase_ = savedBase;
        for (auto& t : s.trigs_) std::swap(t->playerInside, t->playerInside2);
    }
};

bool Sim::usePlayer(int player, Vec3 eye, Vec3 dir) {
    if (player == 0) return use(eye, dir);
    if (!remote.active || !game_) return false;
    RemoteScope sc(*this);
    return use(eye, dir);
}

void Sim::dropCarriedBy(int player, bool fire) {
    if (player == 0) { dropCarried(fire); return; }
    if (!remote.active || !game_) { // partner gone: just release
        if (carried1_ >= 0) { objs_[(size_t)carried1_].carried = false; if (ost_[(size_t)carried1_].body >= 0) phys_->setGravityFactor(ost_[(size_t)carried1_].body, 1); carried1_ = -1; }
        return;
    }
    RemoteScope sc(*this);
    dropCarried(fire);
}

void Sim::setCarriedObject(int player, int idx) {
    int& c = player == 0 ? carried_ : carried1_;
    if (idx < 0 || idx >= (int)objs_.size()) idx = -1;
    c = idx;
}

void Sim::netRemotePre(float dt) {
    if (!game_) return;
    if (!remote.active) { if (carried1_ >= 0) dropCarriedBy(1, false); return; }
    if (carried1_ >= 0 && (ost_[(size_t)carried1_].dissolveT >= 0 || !objs_[(size_t)carried1_].visible || carried1_ == carried_)) dropCarriedBy(1, false);
    RemoteScope sc(*this);
    pushPlayerByMovers();
    updateCarry(dt);
}

void Sim::netRemotePost(float dt) {
    if (!remote.active || !game_) return;
    RemoteScope sc(*this);
    updateTriggers(dt);
}

void Sim::netClientTick(float dt) {
    time_ += dt;
    animTick(dt);
}

void Sim::netGetObject(size_t i, NetObj& out) const {
    const SimObject& o = objs_[i];
    out.xf = o.xf; out.visible = o.visible; out.carried = o.carried; out.activated = o.activated;
    out.open = o.open; out.fade = o.fade; out.openTarget = ost_[i].openTarget > 0.5f;
    out.carriedBy = (int)i == carried_ ? 0 : (int)i == carried1_ ? 1 : -1;
}

void Sim::netSetObject(size_t i, const NetObj& in) {
    SimObject& o = objs_[i]; ObjState& st = ost_[i];
    o.visible = in.visible; o.carried = in.carried; o.activated = in.activated; o.fade = in.fade;
    o.open = in.open; st.openTarget = in.openTarget ? 1.f : 0.f;
    if (st.body >= 0) {
        o.xf = in.xf; o.mat = o.xf.toMat4();
        Xf bx = o.xf; bx.o = o.xf.o + o.xf.ax[2] * (o.halfExtents.z > 0 ? o.halfExtents.z : kCubeHalf);
        phys_->setTransform(st.body, bx);
        phys_->setVelocity(st.body, {}, {});
        if (!in.visible) phys_->setEnabled(st.body, false); else if (!phys_->enabled(st.body)) phys_->setEnabled(st.body, true);
    }
    if (o.classname == "prop_testchamber_door") {
        o.sequence = st.openTarget > 0.5f ? "open" : "close";
        if (st.staticBody >= 0) phys_->setEnabled(st.staticBody, o.open < 0.6f);
    }
}

bool Sim::netObjectRelevant(size_t i) const {
    const SimObject& o = objs_[i]; const ObjState& st = ost_[i];
    return st.body >= 0 || st.staticBody >= 0 || st.buttonIdx >= 0 || o.classname == "prop_testchamber_door" || o.classname == "weapon_portalgun";
}

void Sim::runAsRemote(const std::function<void()>& fn) {
    if (!game_) return;
    RemoteScope sc(*this);
    fn();
}

void Sim::netGetMover(size_t i, float& pos, bool& visible) const { pos = movers_[i]->pos; visible = movers_[i]->visible; }
void Sim::netSetMover(size_t i, float pos, bool visible) {
    Mover& m = *movers_[i];
    m.pos = m.target = pos;
    if (m.visible != visible) { m.visible = visible; if (m.kind == Mover::Static) m.solid = visible; }
}
void Sim::netRefreshBrushOut() {
    for (auto& b : brushOut_) {
        int mi = b.model < (int)modelToMover_.size() ? modelToMover_[(size_t)b.model] : -1;
        if (mi < 0) continue;
        b.xf = movers_[(size_t)mi]->current(); b.mat = b.xf.toMat4();
        b.visible = movers_[(size_t)mi]->visible; b.solid = movers_[(size_t)mi]->solid;
    }
}

} // namespace rf
