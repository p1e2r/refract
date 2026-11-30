// Co-op session: handshake, host-side remote player + snapshots, client-side prediction / reconciliation / interpolation.
#include "net/session.h"
#include "game/game.h"
#include "game/sim.h"
#include "audio/entity_sounds.h"
#include "core/log.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace rf::net {

namespace {
constexpr float kDt = 1.f / kTickRate;
constexpr float kInterpDelay = 0.100f;       // remote entities are shown 100 ms in the past
constexpr float kSnapDist = 48.f;            // prediction error beyond this snaps instead of smoothing
constexpr float kSmoothTau = 0.08f;          // viewOffset decay time constant
constexpr double kPingSeconds = 5.0;

double steadySec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
uint32_t nowMs() { return (uint32_t)(uint64_t)(steadySec() * 1000.0); }

QPortal toQ(const Portal& p) {
    QPortal q; q.placed = p.placed ? 1 : 0;
    if (p.placed) { q.o = qvec(p.o); q.f = qdir(p.f); q.u = qdir(p.u); }
    return q;
}
void fromQ(Portal& p, const QPortal& q) {
    if (!q.placed) { p.placed = false; return; }
    Vec3 o = dqvec(q.o), f = dqdir(q.f), u = dqdir(q.u);
    bool changed = !p.placed || length(p.o - o) > 0.5f || dot(p.f, f) < 0.999f;
    p.placed = true; p.o = o; p.f = f; p.u = u; p.l = cross(u, f);
    if (changed) p.open = 0.f;
}
float angLerp(float a, float b, float t) {
    float d = std::fmod(b - a + 540.f, 360.f) - 180.f;
    return a + d * t;
}
std::string hex(uint64_t v) { char b[24]; std::snprintf(b, sizeof b, "%016llx", (unsigned long long)v); return b; }
} // namespace

struct SnapRec { Snapshot s; double recv = 0, srv = 0; };
struct PendingShot { uint32_t id; int which; Portal prev; };

struct Session::Impl {
    // ---- shared
    std::vector<int> netObjs, objToNet;      // objs_ index <-> snapshot slot
    std::map<std::string, std::pair<uint64_t, uint32_t>> hashCache;
    Vec3 colors[4] = {{0.25f, 0.6f, 1.f}, {1.f, 0.55f, 0.1f}, {0.62f, 0.25f, 1.f}, {0.15f, 0.95f, 0.65f}};
    uint8_t epoch = 0;
    int snapRate = 60;
    // ---- host
    uint32_t nextSnapId = 1, clientAck = 0;
    std::deque<Snapshot> sent;
    std::deque<Cmd> cmdQ;
    uint32_t lastQueued = 0, lastProcessed = 0, echoMs = 0;
    bool lastUse = false;
    int remoteEntity = 0;
    int snapCounter = 0;
    uint32_t shotsThisSecond = 0; double shotWindow = 0;
    // ---- client
    std::deque<Cmd> pending;
    uint32_t nextSeq = 1, lastSnapId = 0, lastCmdAcked = 0;
    std::deque<SnapRec> hist;
    double renderTime = 0, lastRecv = 0; bool haveRender = false;
    std::vector<PendingShot> shots; uint32_t nextShot = 1;
    uint32_t slotHold[2] = {0, 0};           // ignore snapshot portal data for my slot until snapshot.tick >= hold
    std::string pendingMap; uint64_t welcomeHash = 0;
    Vec3 lastDisp; bool haveDisp = false; int lastTeleports = 0;
    std::deque<uint32_t> lossWindow;         // 1 = received, 0 = missed (last 120 snapshots)
    int ticksSinceInput = 0;
};

Session::Session(Game& g, Vfs& vfs) : d_(new Impl), g_(g), vfs_(vfs) {}
Session::~Session() { tr_.shutdown(); }

// ------------------------------------------------------------------------------------------------ helpers
bool Session::mapHash(const std::string& map, uint64_t& hash, uint32_t& size) {
    auto it = d_->hashCache.find(map);
    if (it != d_->hashCache.end()) { hash = it->second.first; size = it->second.second; return true; }
    auto data = vfs_.read("maps/" + map + ".bsp");
    if (!data) return false;
    hash = hashBytes(data->data(), data->size()); size = (uint32_t)data->size();
    d_->hashCache[map] = {hash, size};
    return true;
}

void Session::sendReliable(const Writer& w) { if (peer_ >= 0 || mode_ == Mode::Client) tr_.send(peer_ < 0 ? 0 : peer_, kChanReliable, w.b.data(), w.b.size(), true); }
void Session::sendUnreliable(const Writer& w) { if (peer_ >= 0 || mode_ == Mode::Client) tr_.send(peer_ < 0 ? 0 : peer_, kChanUnreliable, w.b.data(), w.b.size(), false); }

void Session::rebuildObjIndex() {
    Sim& sim = g_.sim();
    d_->netObjs.clear(); d_->objToNet.assign(sim.netObjectCount(), -1);
    for (size_t i = 0; i < sim.netObjectCount(); i++)
        if (sim.netObjectRelevant(i)) { d_->objToNet[i] = (int)d_->netObjs.size(); d_->netObjs.push_back((int)i); }
}

void Session::loadColors(const std::string& path) {
    std::ifstream f(path); int slot; float r, g, b;
    while (f >> slot >> r >> g >> b) if (slot >= 0 && slot < 4) d_->colors[slot] = {r, g, b};
}

std::string Session::hudLine() const {
    char b[160];
    switch (mode_) {
        case Mode::Off: return "";
        case Mode::Host:
            if (peerState_ == PeerState::Playing) { std::snprintf(b, sizeof b, "CO-OP host | partner connected | ping %.0f ms", stats_.clientRttMs); return b; }
            if (peerState_ == PeerState::None) return "CO-OP host | waiting for a partner (UDP " + std::to_string(tr_.boundPort()) + ")";
            return "CO-OP host | partner joining...";
        case Mode::Client:
            if (peerState_ == PeerState::Playing) {
                double loss = 0; if (!d_->lossWindow.empty()) { double miss = 0; for (uint32_t v : d_->lossWindow) miss += v ? 0 : 1; loss = 100.0 * miss / d_->lossWindow.size(); }
                std::snprintf(b, sizeof b, "CO-OP client | ping %.0f ms | loss %.0f%%", stats_.rttMs, loss); return b;
            }
            return "CO-OP client | " + status_;
    }
    return "";
}

std::string Session::describe() const {
    char b[640];
    double avgCorr = stats_.corrections ? stats_.corrSum / (double)stats_.corrections : 0;
    double loss = stats_.snapsRecv + stats_.snapsMissed ? 100.0 * (double)stats_.snapsMissed / (double)(stats_.snapsRecv + stats_.snapsMissed) : 0;
    if (mode_ == Mode::Client)
        std::snprintf(b, sizeof b, "NETSTAT client rtt %.0f ms snaps %llu missed %llu (%.1f%%) full %llu avg_snap_bytes %.0f cmds %llu corrections %llu avg_corr %.3f max_corr %.2f hard_snaps %llu max_step %.2f jerk_ticks %llu/%llu sim_dropped %llu",
            stats_.rttMs, (unsigned long long)stats_.snapsRecv, (unsigned long long)stats_.snapsMissed, loss, (unsigned long long)stats_.fullSnaps,
            stats_.snapsRecv ? (double)stats_.snapBytes / (double)stats_.snapsRecv : 0.0, (unsigned long long)stats_.cmdsSent,
            (unsigned long long)stats_.corrections, avgCorr, stats_.corrMax, (unsigned long long)stats_.hardSnaps, stats_.maxStep,
            (unsigned long long)stats_.jerkTicks, (unsigned long long)stats_.ticks, (unsigned long long)tr_.stats().simDropped);
    else
        std::snprintf(b, sizeof b, "NETSTAT host client_rtt %.0f ms snaps_sent %llu avg_snap_bytes %.0f cmds %llu dup %llu stalls %llu catchups %llu shots_ok %llu shots_rejected %llu sim_dropped %llu",
            stats_.clientRttMs, (unsigned long long)stats_.snapsSent, stats_.snapsSent ? (double)stats_.snapBytesSent / (double)stats_.snapsSent : 0.0,
            (unsigned long long)stats_.cmdsRecv, (unsigned long long)stats_.cmdsDup, (unsigned long long)stats_.cmdStalls, (unsigned long long)stats_.cmdCatchups,
            (unsigned long long)stats_.shotsOk, (unsigned long long)stats_.shotsRejected, (unsigned long long)tr_.stats().simDropped);
    return b;
}

void Session::addPing(int owner, Vec3 pos) {
    // one marker per player
    for (auto it = g_.netPings.begin(); it != g_.netPings.end();) { if (it->owner == owner) it = g_.netPings.erase(it); else ++it; }
    g_.netPings.push_back({pos, (float)kPingSeconds, owner});
}

void Session::pingFromView() {
    if (mode_ == Mode::Off || pingCooldown_ > 0) return;
    Vec3 f, l, u; angleVectors(g_.pitch, g_.yaw, f, l, u);
    Vec3 e = g_.eye();
    Trace t = g_.col_.line(e, e + f * 8192.f, MASK_PLAYERSOLID);
    Vec3 p = t.end + t.normal * 2.f;
    pingCooldown_ = 0.4f;
    if (mode_ == Mode::Host) {
        addPing(0, p);
        if (peerState_ == PeerState::Playing) { Writer w; w.u8(M_PING_MARK); w.u8(0); w.vec3(p); sendReliable(w); }
    } else if (mode_ == Mode::Client && peerState_ == PeerState::Playing) {
        addPing(0, p);   // on the client the local player is shown as owner 0 (host pings arrive as owner 1)
        Writer w; w.u8(M_PING_MARK); w.vec3(p); sendReliable(w);
    }
}

void Session::sendSync(const std::string& tag) {
    Writer w; w.u8(M_SYNC); w.str(tag); sendReliable(w);
}

// ------------------------------------------------------------------------------------------------ control
bool Session::host(uint16_t port, std::string& err) {
    if (mode_ != Mode::Off) disconnect();
    if (g_.mapName.empty()) { err = "load a map first, then host"; return false; }
    if (!tr_.listen(port, err)) return false;
    mode_ = Mode::Host; peerState_ = PeerState::None; peer_ = -1;
    for (int i = 0; i < 4; i++) g_.portals[i].color = d_->colors[i];
    d_->epoch++; rebuildObjIndex();
    g_.sim().netClient = false;
    status_ = "Hosting " + g_.mapName + " on UDP port " + std::to_string(port) + " - waiting for a partner";
    RF_LOG("net: %s", status_.c_str());
    return true;
}

bool Session::hostRelay(const std::string& relay, uint16_t port, const std::string& code, std::string& err) {
    if (mode_ != Mode::Off) disconnect();
    if (g_.mapName.empty()) { err = "load a map first, then host"; return false; }
    if (!tr_.hostViaRelay(relay, port, code, err)) return false;
    mode_ = Mode::Host; peerState_ = PeerState::None; peer_ = -1;
    for (int i = 0; i < 4; i++) g_.portals[i].color = d_->colors[i];
    d_->epoch++; rebuildObjIndex();
    status_ = "Hosting " + g_.mapName + " via relay, code " + code + " - waiting for a partner";
    return true;
}

bool Session::connect(const std::string& addr, std::string& err) {
    if (mode_ != Mode::Off) disconnect();
    std::string host = addr; uint16_t port = kDefaultPort;
    size_t c = addr.rfind(':');
    if (c != std::string::npos && addr.find(':') == c) { host = addr.substr(0, c); port = (uint16_t)std::atoi(addr.c_str() + c + 1); }
    if (host.empty()) { err = "usage: connect <address[:port]>"; return false; }
    if (!tr_.connect(host, port, err)) return false;
    mode_ = Mode::Client; peerState_ = PeerState::Connecting; peer_ = 0;
    status_ = "Connecting to " + host + ":" + std::to_string(port) + "...";
    RF_LOG("net: %s", status_.c_str());
    return true;
}

bool Session::connectRelay(const std::string& relay, uint16_t port, const std::string& code, std::string& err) {
    if (mode_ != Mode::Off) disconnect();
    if (!tr_.joinViaRelay(relay, port, code, err)) return false;
    mode_ = Mode::Client; peerState_ = PeerState::Connecting; peer_ = 0;
    status_ = "Connecting via relay, code " + code + "...";
    return true;
}

void Session::disconnect(const std::string& reason) {
    if (mode_ == Mode::Off) return;
    if (!reason.empty() && peerState_ != PeerState::None && peerState_ != PeerState::Connecting) { Writer w; w.u8(M_KICK); w.str(reason); sendReliable(w); }
    tr_.closeGracefully(300);
    Sim& sim = g_.sim();
    sim.remote = Sim::NetPlayer{};
    sim.dropCarriedBy(1, false);
    if (mode_ == Mode::Client) { sim.netClient = false; sim.setCarriedObject(0, -1); sim.setCarriedObject(1, -1); g_.portalBase = 0; g_.portals[2].placed = g_.portals[3].placed = false; g_.viewOffset = {}; }
    if (mode_ == Mode::Host) g_.portals[2].placed = g_.portals[3].placed = false;
    g_.netAvatar.active = false; g_.netPings.clear();
    d_->cmdQ.clear(); d_->pending.clear(); d_->hist.clear(); d_->sent.clear(); d_->shots.clear();
    mode_ = Mode::Off; peerState_ = PeerState::None; peer_ = -1;
    status_ = reason.empty() ? "Disconnected" : reason;
}

void Session::fail(const std::string& msg) {
    RF_LOG("net: %s", msg.c_str());
    Mode was = mode_;
    if (was == Mode::Client) {
        disconnect();
        status_ = msg;
        if (onFailure) onFailure(msg);
    } else if (was == Mode::Host) {
        // the partner is dropped, hosting continues
        if (peer_ >= 0) tr_.disconnect(peer_);
        Sim& sim = g_.sim();
        sim.remote = Sim::NetPlayer{}; sim.dropCarriedBy(1, false);
        g_.portals[2].placed = g_.portals[3].placed = false; g_.netAvatar.active = false;
        d_->cmdQ.clear(); peerState_ = PeerState::None; peer_ = -1;
        status_ = msg + " (still hosting on UDP port " + std::to_string(tr_.boundPort()) + ")";
    }
}

// ------------------------------------------------------------------------------------------------ pump / dispatch
void Session::pump() {
    if (mode_ == Mode::Off) return;
    if (pingCooldown_ > 0) pingCooldown_ -= 1.f / 60.f;
    std::vector<TransportEvent> evs;
    tr_.service(evs);
    for (const TransportEvent& e : evs) {
        if (mode_ == Mode::Off) break;
        handle(e);
    }
    if (mode_ != Mode::Off && tr_.relayState() == -1 && peerState_ == PeerState::Connecting) { fail("Relay: " + tr_.relayError()); }
}

void Session::handle(const TransportEvent& ev) {
    if (mode_ == Mode::Host) hostHandle(ev); else if (mode_ == Mode::Client) clientHandle(ev);
}

void Session::onMapLoaded() {
    if (mode_ == Mode::Client) return;   // the client's own loads are driven by the host (clientBeginLoad)
    rebuildObjIndex();
    d_->epoch++;
    g_.netAvatar.active = false; g_.netPings.clear();
    d_->remoteEntity = 0;
    if (mode_ == Mode::Host && peerState_ != PeerState::None) {
        uint64_t h; uint32_t sz;
        if (!mapHash(g_.mapName, h, sz)) { fail("could not hash " + g_.mapName); return; }
        peerState_ = PeerState::Loading;
        d_->cmdQ.clear(); d_->sent.clear();
        Writer w; w.u8(M_MAP_CHANGE); w.str(g_.mapName); w.u64(h); w.u32(sz); w.u32((uint32_t)d_->netObjs.size());
        sendReliable(w);
        for (int i = 0; i < 4; i++) g_.portals[i].color = d_->colors[i];
        status_ = "Partner is loading " + g_.mapName;
    } else if (mode_ == Mode::Host) {
        for (int i = 0; i < 4; i++) g_.portals[i].color = d_->colors[i];
    }
}

// ------------------------------------------------------------------------------------------------ host
void Session::hostHandle(const TransportEvent& ev) {
    if (ev.type == TransportEvent::Connect) {
        if (peer_ >= 0) {   // already have a partner: refuse (the extra peer is told why)
            Writer w; w.u8(M_REJECT); w.str("This game already has two players");
            tr_.send(ev.peer, kChanReliable, w.b.data(), w.b.size(), true);
            tr_.disconnect(ev.peer);
            return;
        }
        peer_ = ev.peer; peerState_ = PeerState::Handshake;
        status_ = "Partner connecting...";
        return;
    }
    if (ev.peer != peer_) return;
    if (ev.type == TransportEvent::Disconnect) {
        RF_LOG("net: partner disconnected");
        Sim& sim = g_.sim();
        sim.remote = Sim::NetPlayer{}; sim.dropCarriedBy(1, false);
        g_.portals[2].placed = g_.portals[3].placed = false; g_.netAvatar.active = false;
        d_->cmdQ.clear(); peerState_ = PeerState::None; peer_ = -1;
        status_ = "Partner left - still hosting on UDP port " + std::to_string(tr_.boundPort());
        return;
    }
    Reader r(ev.data.data(), ev.data.size());
    uint8_t type = r.u8();
    if (!r.ok) return;
    switch (type) {
        case M_HELLO: {
            uint32_t magic = r.u32(); uint16_t ver = r.u16(); std::string name = r.str();
            if (!r.ok || magic != kMagic) { Writer w; w.u8(M_REJECT); w.str("Not a Refract co-op client"); sendReliable(w); tr_.disconnect(peer_); fail("A non-Refract client tried to connect"); return; }
            if (ver != kProtocolVersion) {
                Writer w; w.u8(M_REJECT); w.str("Version mismatch: host speaks co-op protocol " + std::to_string(kProtocolVersion) + ", you speak " + std::to_string(ver) + " - update Refract");
                sendReliable(w); tr_.disconnect(peer_); fail("Partner has a different Refract version (protocol " + std::to_string(ver) + ")"); return;
            }
            uint64_t h; uint32_t sz;
            if (g_.mapName.empty() || !mapHash(g_.mapName, h, sz)) { Writer w; w.u8(M_REJECT); w.str("The host has no map loaded"); sendReliable(w); tr_.disconnect(peer_); return; }
            Writer w; w.u8(M_WELCOME); w.u16(kProtocolVersion); w.u8(1); w.u16((uint32_t)d_->snapRate); w.str(g_.mapName); w.u64(h); w.u32(sz); w.u32(tick_);
            w.u32((uint32_t)d_->netObjs.size());
            for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) w.u8((uint32_t)std::lround(std::clamp(d_->colors[i][k], 0.f, 1.f) * 255.f));
            sendReliable(w);
            peerState_ = PeerState::Loading;
            status_ = "Partner \"" + name + "\" is loading " + g_.mapName;
            RF_LOG("net: hello from \"%s\" (protocol %u), sent welcome for %s hash %s", name.c_str(), ver, g_.mapName.c_str(), hex(h).c_str());
            break;
        }
        case M_MAP_READY: {
            uint8_t ok = r.u8(); uint64_t h = r.u64(); uint32_t sz = r.u32(); uint32_t nobj = r.u32(); std::string err = r.str();
            uint64_t mine; uint32_t msz;
            if (!ok) { fail("Partner could not join: " + err); return; }
            if (!mapHash(g_.mapName, mine, msz) || mine != h || msz != sz) {
                fail("Partner's copy of " + g_.mapName + ".bsp differs from yours (theirs " + hex(h) + " / " + std::to_string(sz) + " bytes, yours " + hex(mine) + " / " + std::to_string(msz) + " bytes)");
                return;
            }
            if (nobj != d_->netObjs.size()) RF_LOG("net: warning: partner's entity list differs (%u vs %zu synced objects)", nobj, d_->netObjs.size());
            hostActivatePartner();
            break;
        }
        case M_INPUT: {
            if (peerState_ != PeerState::Playing) break;
            uint8_t epoch = r.u8(); uint32_t cms = r.u32(); uint32_t ack = r.u32(); uint32_t rtt = r.u16(); uint32_t count = r.u8(); uint32_t first = r.u32();
            if (!r.ok || epoch != d_->epoch) break;
            d_->echoMs = cms; d_->clientAck = std::max(d_->clientAck, ack);
            stats_.clientRttMs = stats_.clientRttMs == 0 ? rtt : stats_.clientRttMs * 0.9 + rtt * 0.1;
            for (uint32_t i = 0; i < count; i++) {
                Cmd c; c.seq = first + i; c.buttons = r.u8(); c.yaw = r.u16(); c.pitch = r.u16();
                if (!r.ok) break;
                if (c.seq <= d_->lastQueued) { stats_.cmdsDup++; continue; }
                d_->lastQueued = c.seq; d_->cmdQ.push_back(c); stats_.cmdsRecv++;
            }
            while (d_->cmdQ.size() > 64) d_->cmdQ.pop_front();
            break;
        }
        case M_PORTAL_SHOT: if (peerState_ == PeerState::Playing) hostPortalShot(r); break;
        case M_PING_MARK: {
            Vec3 p = r.vec3();
            if (r.ok && peerState_ == PeerState::Playing && std::isfinite(p.x + p.y + p.z)) addPing(1, p);
            break;
        }
        case M_SYNC: { std::string t = r.str(); if (r.ok) syncs_.insert(t); break; }
        case M_KICK: { std::string t = r.str(); fail("Partner left: " + t); break; }
        default: break;
    }
}

void Session::hostActivatePartner() {
    Sim& sim = g_.sim();
    Vec3 o, a;
    if (!g_.coopSpawn(1, o, a)) { o = g_.origin + Vec3{64, 0, 0}; a = {}; }
    if (!d_->remoteEntity) { if (Entity* e = sim.ents.spawn("player", "")) d_->remoteEntity = e->id; }
    sim.remote = Sim::NetPlayer{};
    sim.remote.active = true; sim.remote.entity = d_->remoteEntity; sim.remote.origin = o; sim.remote.yaw = a.y; sim.remote.pitch = 0;
    sim.remote.onGround = false; sim.remote.ducked = false;
    d_->epoch++;
    d_->cmdQ.clear(); d_->sent.clear(); d_->lastQueued = 0; d_->lastProcessed = 0; d_->clientAck = 0; d_->lastUse = false; d_->snapCounter = 0;
    Writer w; w.u8(M_START); w.u8(d_->epoch); w.u32(tick_); w.vec3(o); w.f32(0.f); w.f32(a.y);
    sendReliable(w);
    peerState_ = PeerState::Playing;
    status_ = "Partner connected";
    RF_LOG("net: partner is in the game (spawn %.0f %.0f %.0f)", o.x, o.y, o.z);
}

void Session::hostStepRemote(const Cmd& c, float dt) {
    Sim& sim = g_.sim();
    sim.remote.yaw = dequantAngle(c.yaw); sim.remote.pitch = dequantAngle(c.pitch);
    Input mv;
    mv.fwd = c.buttons & B_FWD; mv.back = c.buttons & B_BACK; mv.left = c.buttons & B_LEFT; mv.right = c.buttons & B_RIGHT;
    mv.jump = c.buttons & B_JUMP; mv.duck = c.buttons & B_DUCK;
    const bool savedNoclip = g_.noclip; g_.noclip = false;
    sim.runAsRemote([&] {
        Vec3 pc = g_.origin + (g_.hullMins() + g_.hullMaxs()) * 0.5f;
        g_.move(mv, dt);
        g_.checkTeleport(pc);
    });
    g_.noclip = savedNoclip;
    const bool use = (c.buttons & B_USE) != 0;
    if (use && !d_->lastUse) {
        Vec3 f, l, u; angleVectors(sim.remote.pitch, sim.remote.yaw, f, l, u);
        Vec3 eye = sim.remote.origin + Vec3{0, 0, sim.remote.ducked ? 28.f : 64.f};
        sim.usePlayer(1, eye, f);
    }
    d_->lastUse = use;
    d_->lastProcessed = c.seq;
}

void Session::hostPre(float dt) {
    if (mode_ != Mode::Host) return;
    tick_++;
    Sim& sim = g_.sim();
    if (peerState_ != PeerState::Playing) { sim.remote.active = false; return; }
    sim.remote.active = true;
    int budget = d_->cmdQ.size() > 10 ? 3 : d_->cmdQ.size() > 3 ? 2 : 1;
    if (d_->cmdQ.empty()) stats_.cmdStalls++;
    else if (budget > 1) stats_.cmdCatchups++;
    for (int b = 0; b < budget && !d_->cmdQ.empty(); b++) { Cmd c = d_->cmdQ.front(); d_->cmdQ.pop_front(); hostStepRemote(c, dt); }
}

void Session::hostSendSnapshot() {
    Sim& sim = g_.sim();
    Snapshot s;
    s.id = d_->nextSnapId++; s.tick = tick_;
    auto qp = [&](Vec3 pos, Vec3 vel, float yaw, float pitch, bool ducked, bool ground, int player) {
        QPlayer q; q.pos = qvec(pos);
        {   // the quantized position must not put the hull into a wall/floor the true position only touches: pick the nearest
            // floor/ceil neighbour (1/16 unit) that is not start-solid, otherwise the client's replay would be stuck
            const bool wasDucked = g_.ducked; g_.ducked = ducked;
            float best = 1e9f; QVec bq = q.pos; bool found = false;
            for (int m = 0; m < 8; m++) {
                QVec c; for (int a = 0; a < 3; a++) c.v[a] = (int32_t)((m >> a & 1) ? std::ceil(pos[a] * 16.f) : std::floor(pos[a] * 16.f));
                float d = length(dqvec(c) - pos);
                if (d < best && !g_.traceHull(dqvec(c), dqvec(c)).startSolid) { best = d; bq = c; found = true; }
            }
            if (found) q.pos = bq;
            g_.ducked = wasDucked;
        }
        for (int i = 0; i < 3; i++) q.vel[i] = (int16_t)std::lround(std::clamp(vel[i] * 4.f, -32000.f, 32000.f));
        q.yaw = quantAngle(yaw); q.pitch = quantAngle(pitch);
        q.flags = (uint8_t)((ducked ? PF_DUCKED : 0) | (ground ? PF_ONGROUND : 0) | PF_CONNECTED);
        int ci = sim.carriedObject(player);
        q.carried = (int16_t)(ci >= 0 && ci < (int)d_->objToNet.size() ? d_->objToNet[(size_t)ci] : -1);
        return q;
    };
    s.players[0] = qp(g_.origin, g_.velocity, g_.yaw, g_.pitch, g_.ducked, g_.onGround, 0);
    s.players[1] = qp(sim.remote.origin, sim.remote.velocity, sim.remote.yaw, sim.remote.pitch, sim.remote.ducked, sim.remote.onGround, 1);
    for (int i = 0; i < 4; i++) s.portals[i] = toQ(g_.portals[i]);
    s.objs.resize(d_->netObjs.size());
    for (size_t k = 0; k < d_->netObjs.size(); k++) {
        Sim::NetObj o; sim.netGetObject((size_t)d_->netObjs[k], o);
        QObj& q = s.objs[k];
        q.pos = qvec(o.xf.o); q.ax0 = qdir(o.xf.ax[0]); q.ax2 = qdir(o.xf.ax[2]);
        q.flags = (uint8_t)((o.visible ? OF_VISIBLE : 0) | (o.carried ? OF_CARRIED : 0) | (o.activated ? OF_ACTIVATED : 0) | (o.openTarget ? OF_DOOR_OPEN_TARGET : 0));
        q.open = (uint8_t)std::lround(std::clamp(o.open, 0.f, 1.f) * 255.f);
        q.fade = (uint8_t)std::lround(std::clamp(o.fade, 0.f, 1.f) * 255.f);
        q.carriedBy = (int8_t)o.carriedBy;
    }
    s.movers.resize(sim.netMoverCount());
    for (size_t i = 0; i < s.movers.size(); i++) {
        float p; bool vis; sim.netGetMover(i, p, vis);
        s.movers[i].pos = (uint16_t)std::lround(std::clamp(p, 0.f, 1.f) * 65535.f); s.movers[i].flags = vis ? 1 : 0;
    }
    // baseline: the newest snapshot the client acknowledged (and we still remember)
    const Snapshot* base = nullptr;
    if (d_->clientAck) for (auto it = d_->sent.rbegin(); it != d_->sent.rend(); ++it) if (it->id == d_->clientAck) { base = &*it; break; }
    if (base && s.id - base->id > 48) base = nullptr;
    Writer w; w.u8(M_SNAPSHOT); w.u8(d_->epoch); w.u32(s.id); w.u32(base ? base->id : 0); w.u32(s.tick); w.u32(d_->echoMs); w.u32(d_->lastProcessed);
    encodeSnapshot(w, s, base);
    sendUnreliable(w);
    stats_.snapsSent++; stats_.snapBytesSent += w.b.size();
    d_->sent.push_back(std::move(s));
    while (d_->sent.size() > 64) d_->sent.pop_front();
}

void Session::hostPost(float dt) {
    if (mode_ != Mode::Host) return;
    for (auto it = g_.netPings.begin(); it != g_.netPings.end();) { it->timeLeft -= dt; if (it->timeLeft <= 0) it = g_.netPings.erase(it); else ++it; }
    Sim& sim = g_.sim();
    if (peerState_ != PeerState::Playing) { g_.netAvatar.active = false; return; }
    g_.netAvatar.active = true; g_.netAvatar.index = 1;
    g_.netAvatar.origin = sim.remote.origin; g_.netAvatar.yaw = sim.remote.yaw; g_.netAvatar.pitch = sim.remote.pitch; g_.netAvatar.ducked = sim.remote.ducked;
    int every = std::max(1, kTickRate / std::max(1, d_->snapRate));
    if (++d_->snapCounter >= every) { d_->snapCounter = 0; hostSendSnapshot(); }
}

void Session::hostPortalShot(Reader& r) {
    uint32_t id = r.u32(); int which = r.u8(); Vec3 eye = r.vec3(), dir = r.vec3();
    if (!r.ok || which > 1 || !std::isfinite(eye.x + eye.y + eye.z + dir.x + dir.y + dir.z)) return;
    Sim& sim = g_.sim();
    double now = steadySec();
    if (now - d_->shotWindow > 1.0) { d_->shotWindow = now; d_->shotsThisSecond = 0; }
    bool ok = false;
    if (++d_->shotsThisSecond <= 30 && length(dir) > 0.5f && sim.remote.active) {
        Vec3 serverEye = sim.remote.origin + Vec3{0, 0, sim.remote.ducked ? 28.f : 64.f};
        Vec3 useEye = serverEye;
        // the client is ahead of us by roughly one RTT of movement: accept its eye when it is plausible and not behind a wall
        if (length(eye - serverEye) <= 160.f && g_.col_.line(serverEye, eye, MASK_PLAYERSOLID).fraction >= 1.f) useEye = eye;
        std::string savedMsg = g_.lastMessage; float savedT = g_.messageTime;
        g_.portalBase = 2;
        ok = g_.firePortal(which, useEye, normalize(dir));
        g_.portalBase = 0;
        g_.lastMessage = savedMsg; g_.messageTime = savedT;
    }
    if (ok) stats_.shotsOk++; else stats_.shotsRejected++;
    Writer w; w.u8(M_PORTAL_RESULT); w.u32(id); w.u8(ok ? 1 : 0); w.u8((uint32_t)which); w.u32(tick_);
    Portal& p = g_.portals[2 + which];
    w.u8(ok && p.placed ? 1 : 0);
    if (ok && p.placed) { w.vec3(p.o); w.vec3(p.f); w.vec3(p.u); }
    sendReliable(w);
}

// ------------------------------------------------------------------------------------------------ client
void Session::clientHandle(const TransportEvent& ev) {
    if (ev.type == TransportEvent::Connect) {
        peer_ = ev.peer; peerState_ = PeerState::Handshake;
        Writer w; w.u8(M_HELLO); w.u32(kMagic); w.u16(kProtocolVersion); w.str("Refract player");
        sendReliable(w);
        status_ = "Connected, waiting for the host...";
        return;
    }
    if (ev.type == TransportEvent::Disconnect) {
        if (mode_ == Mode::Client) {
            bool wasConnecting = peerState_ == PeerState::Connecting;
            std::string m = tr_.relayState() == -1 ? "Relay: " + tr_.relayError()
                          : wasConnecting ? "Could not connect to the host (no answer)" : "Lost connection to the host";
            if (status_.rfind("Host refused", 0) == 0 || status_.rfind("Map mismatch", 0) == 0) m = status_;
            fail(m);
        }
        return;
    }
    Reader r(ev.data.data(), ev.data.size());
    uint8_t type = r.u8();
    if (!r.ok) return;
    switch (type) {
        case M_REJECT: { std::string t = r.str(); fail("Host refused the connection: " + t); break; }
        case M_KICK: { std::string t = r.str(); fail("Host ended the session: " + t); break; }
        case M_WELCOME: {
            uint16_t ver = r.u16(); r.u8(); int snapRate = r.u16(); std::string map = r.str(); uint64_t h = r.u64(); uint32_t sz = r.u32(); r.u32(); uint32_t nobj = r.u32();
            (void)nobj;
            for (int i = 0; i < 4; i++) { Vec3 c; for (int k = 0; k < 3; k++) c[k] = r.u8() / 255.f; d_->colors[i] = c; }
            if (!r.ok || ver != kProtocolVersion) { fail("Version mismatch with the host"); return; }
            d_->snapRate = snapRate;
            clientBeginLoad(map, h, sz);
            break;
        }
        case M_MAP_CHANGE: {
            std::string map = r.str(); uint64_t h = r.u64(); uint32_t sz = r.u32();
            if (r.ok) clientBeginLoad(map, h, sz);
            break;
        }
        case M_START: {
            uint8_t epoch = r.u8(); uint32_t t = r.u32(); Vec3 o = r.vec3(); float pitch = r.f32(), yaw = r.f32();
            if (!r.ok) break;
            d_->epoch = epoch; tick_ = t;
            g_.origin = o; g_.velocity = {}; g_.pitch = pitch; g_.yaw = yaw; g_.onGround = false; g_.ducked = false; g_.noclip = false;
            d_->pending.clear(); d_->hist.clear(); d_->shots.clear(); d_->nextSeq = 1; d_->lastSnapId = 0; d_->lastCmdAcked = 0;
            d_->haveRender = false; d_->slotHold[0] = d_->slotHold[1] = 0; d_->haveDisp = false; d_->lossWindow.clear();
            g_.viewOffset = {};
            peerState_ = PeerState::Playing; status_ = "Connected";
            RF_LOG("net: in the game as player 2 (spawn %.0f %.0f %.0f)", o.x, o.y, o.z);
            break;
        }
        case M_SNAPSHOT: clientOnSnapshot(r); break;
        case M_PORTAL_RESULT: clientPortalResult(r); break;
        case M_PING_MARK: { int owner = r.u8(); Vec3 p = r.vec3(); if (r.ok) addPing(owner == 0 ? 1 : 0, p); break; }   // host's pings are owner 1 here
        case M_SYNC: { std::string t = r.str(); if (r.ok) syncs_.insert(t); break; }
        case M_TEXT: { std::string t = r.str(); if (r.ok) { g_.lastMessage = t; g_.messageTime = 3.f; } break; }
        default: break;
    }
}

void Session::clientBeginLoad(const std::string& map, uint64_t hash, uint32_t size) {
    peerState_ = PeerState::Loading;
    status_ = "Loading " + map + "...";
    d_->pendingMap = map;
    auto reject = [&](const std::string& why, const std::string& shown) {
        (void)why;
        Writer w; w.u8(M_MAP_READY); w.u8(0); w.u64(0); w.u32(0); w.u32(0); w.str(shown); sendReliable(w);
        status_ = shown; fail(shown);
    };
    uint64_t mine = 0; uint32_t msz = 0;
    if (!mapHash(map, mine, msz)) {
        reject("map missing", "The host is playing \"" + map + "\", which is not in your game files. Both players need the same Portal 2 install.");
        return;
    }
    if (mine != hash || msz != size) {
        reject("map differs", "Map mismatch: your maps/" + map + ".bsp (" + hex(mine) + ", " + std::to_string(msz) + " bytes) is not the host's file (" + hex(hash) + ", " + std::to_string(size) + " bytes). Both players need the same Portal 2 files.");
        return;
    }
    std::string err;
    g_.sim().netClient = false;
    if (!loadMap || !loadMap(map, err)) { reject(err, "Could not load the host's map \"" + map + "\": " + err); return; }
    g_.sim().netClient = true;
    g_.portalBase = 2;
    g_.sim().hasPortalGun = true; g_.sim().canFire[0] = g_.sim().canFire[1] = true;
    for (int i = 0; i < 4; i++) g_.portals[i].color = d_->colors[i];
    rebuildObjIndex();
    Writer w; w.u8(M_MAP_READY); w.u8(1); w.u64(mine); w.u32(msz); w.u32((uint32_t)d_->netObjs.size()); w.str("");
    sendReliable(w);
    status_ = "Waiting for the host to start...";
}

void Session::clientSendInput() {
    Writer w; w.u8(M_INPUT); w.u8(d_->epoch); w.u32(nowMs()); w.u32(d_->lastSnapId); w.u16((uint32_t)std::lround(std::min(65000.0, stats_.rttMs)));
    size_t n = std::min<size_t>(d_->pending.size(), 16);
    w.u8((uint32_t)n);
    if (n == 0) { w.u32(d_->nextSeq); }
    else {
        size_t start = d_->pending.size() - n;
        w.u32(d_->pending[start].seq);
        for (size_t i = start; i < d_->pending.size(); i++) { const Cmd& c = d_->pending[i]; w.u8(c.buttons); w.u16(c.yaw); w.u16(c.pitch); }
    }
    sendUnreliable(w);
}

void Session::clientFire(int which) {
    Vec3 f, l, u; angleVectors(g_.pitch, g_.yaw, f, l, u);
    Vec3 eye = g_.eye();
    PendingShot ps; ps.id = d_->nextShot++; ps.which = which; ps.prev = g_.portals[2 + which];
    bool ok = g_.firePortal(which, eye, f);      // provisional portal (g_.portalBase == 2); rolled back if the host refuses
    entitySoundsPortalShot(g_, which, ok);
    d_->shots.push_back(ps);
    Writer w; w.u8(M_PORTAL_SHOT); w.u32(ps.id); w.u8((uint32_t)which); w.vec3(eye); w.vec3(f);
    sendReliable(w);
}

void Session::clientPortalResult(Reader& r) {
    uint32_t id = r.u32(); int ok = r.u8(); int which = r.u8(); uint32_t srvTick = r.u32(); int placed = r.u8();
    Vec3 o, f, u; if (placed) { o = r.vec3(); f = r.vec3(); u = r.vec3(); }
    if (!r.ok || which > 1) return;
    auto it = std::find_if(d_->shots.begin(), d_->shots.end(), [&](const PendingShot& s) { return s.id == id; });
    if (it == d_->shots.end()) return;
    Portal& p = g_.portals[2 + which];
    if (ok && placed) {
        bool same = p.placed && length(p.o - o) < 0.6f && dot(p.f, f) > 0.999f;
        if (!same) { p.open = p.placed ? p.open : 0.f; }
        p.placed = true; p.o = o; p.f = f; p.u = u; p.l = cross(u, f);
        if (!same) p.open = 0.f;
    } else {
        p = it->prev;   // refused: roll the provisional portal back
        g_.lastMessage = "Portal shot refused by the host"; g_.messageTime = 1.2f;
    }
    d_->slotHold[which] = srvTick;
    d_->shots.erase(it);
}

void Session::clientOnSnapshot(Reader& r) {
    uint8_t epoch = r.u8(); uint32_t id = r.u32(), baseId = r.u32(), tick = r.u32(), echo = r.u32(), lastCmd = r.u32();
    if (!r.ok || peerState_ != PeerState::Playing || epoch != d_->epoch) return;
    if (id <= d_->lastSnapId) return;                       // older or duplicate
    const Snapshot* base = nullptr;
    if (baseId) { for (auto it = d_->hist.rbegin(); it != d_->hist.rend(); ++it) if (it->s.id == baseId) { base = &it->s; break; } if (!base) return; }
    Snapshot s; s.id = id; s.tick = tick;
    if (!decodeSnapshot(r, base, s)) { RF_LOG("net: malformed snapshot %u dropped", id); return; }
    if (!baseId) stats_.fullSnaps++;
    // loss accounting
    if (d_->lastSnapId) {
        uint32_t gap = id - d_->lastSnapId - 1;
        stats_.snapsMissed += gap;
        for (uint32_t i = 0; i < gap; i++) d_->lossWindow.push_back(0);
    }
    d_->lossWindow.push_back(1);
    while (d_->lossWindow.size() > 120) d_->lossWindow.pop_front();
    stats_.snapsRecv++; stats_.snapBytes += r.n;
    uint32_t sinceEcho = nowMs() - echo;
    if (echo) stats_.rttMs = stats_.rttMs == 0 ? sinceEcho : stats_.rttMs * 0.9 + sinceEcho * 0.1;
    d_->lastSnapId = id;
    double now = steadySec();
    d_->hist.push_back({std::move(s), now, tick / (double)kTickRate});
    while (d_->hist.size() > 90) d_->hist.pop_front();
    d_->lastRecv = now;
    if (!d_->haveRender) { d_->renderTime = d_->hist.back().srv - kInterpDelay; d_->haveRender = true; }
    if (lastCmd >= d_->lastCmdAcked) { d_->lastCmdAcked = lastCmd; clientReconcile(d_->hist.back().s, lastCmd); }
}

void Session::clientReconcile(const Snapshot& s, uint32_t lastCmd) {
    while (!d_->pending.empty() && d_->pending.front().seq <= lastCmd) d_->pending.pop_front();
    if (g_.noclip) return;
    const QPlayer& q = s.players[1];
    if (!predict_) {   // prediction off (net_predict 0): show the host's state as it arrives
        g_.origin = dqvec(q.pos); g_.velocity = {q.vel[0] / 4.f, q.vel[1] / 4.f, q.vel[2] / 4.f};
        g_.ducked = (q.flags & PF_DUCKED) != 0; g_.onGround = (q.flags & PF_ONGROUND) != 0; g_.viewOffset = {};
        return;
    }
    const Vec3 predicted = g_.origin;
    const int tp = g_.teleports;
    const float keepYaw = g_.yaw, keepPitch = g_.pitch;
    g_.origin = dqvec(q.pos);
    g_.velocity = {q.vel[0] / 4.f, q.vel[1] / 4.f, q.vel[2] / 4.f};
    g_.ducked = (q.flags & PF_DUCKED) != 0; g_.onGround = (q.flags & PF_ONGROUND) != 0;
    for (const Cmd& c : d_->pending) {
        g_.yaw = dequantAngle(c.yaw); g_.pitch = dequantAngle(c.pitch);
        Input mv;
        mv.fwd = c.buttons & B_FWD; mv.back = c.buttons & B_BACK; mv.left = c.buttons & B_LEFT; mv.right = c.buttons & B_RIGHT;
        mv.jump = c.buttons & B_JUMP; mv.duck = c.buttons & B_DUCK;
        Vec3 pc = g_.origin + (g_.hullMins() + g_.hullMaxs()) * 0.5f;
        g_.move(mv, kDt);
        g_.checkTeleport(pc);
    }
    g_.yaw = keepYaw; g_.pitch = keepPitch;
    const bool replayTeleported = g_.teleports != tp;
    g_.teleports = tp;   // replayed teleports were already counted when they were predicted
    const Vec3 err = predicted - g_.origin;
    const float e = length(err);
    stats_.corrSum += e; stats_.corrMax = std::max<double>(stats_.corrMax, e); stats_.corrections++;
    if (e > kSnapDist || (replayTeleported && e > 8.f)) { g_.viewOffset = {}; if (e > kSnapDist) stats_.hardSnaps++; }
    else if (e > 0.2f) g_.viewOffset += err;               // keep the camera where it was and let it decay
    if (length(g_.viewOffset) > kSnapDist) g_.viewOffset = {};
}

void Session::clientTick(const Input& in, float dt) {
    if (mode_ != Mode::Client) return;
    tick_++;
    for (auto it = g_.netPings.begin(); it != g_.netPings.end();) { it->timeLeft -= dt; if (it->timeLeft <= 0) it = g_.netPings.erase(it); else ++it; }
    if (peerState_ != PeerState::Playing) return;
    // look
    const float sens = g_.settings ? g_.settings->sensitivity : 2.5f;
    g_.yaw -= in.mouseDX * 0.022f * sens;
    g_.pitch = std::clamp(g_.pitch + in.mouseDY * 0.022f * sens, -89.f, 89.f);
    if (g_.yaw > 180) g_.yaw -= 360;
    if (g_.yaw < -180) g_.yaw += 360;
    Cmd c; c.seq = d_->nextSeq++;
    c.buttons = (uint16_t)((in.fwd ? B_FWD : 0) | (in.back ? B_BACK : 0) | (in.left ? B_LEFT : 0) | (in.right ? B_RIGHT : 0) |
                           (in.jump ? B_JUMP : 0) | (in.duck ? B_DUCK : 0) | (in.use ? B_USE : 0));
    c.yaw = quantAngle(g_.yaw); c.pitch = quantAngle(g_.pitch);
    g_.yaw = dequantAngle(c.yaw); g_.pitch = dequantAngle(c.pitch);   // predict with exactly what the host will see
    d_->pending.push_back(c);
    if (predict_) {   // predicted movement: the same Game::move the host runs for us
        Input mv = in; mv.mouseDX = mv.mouseDY = 0;
        Vec3 pc = g_.origin + (g_.hullMins() + g_.hullMaxs()) * 0.5f;
        g_.move(mv, dt);
        g_.checkTeleport(pc);
    }
    if (in.fireBlue) clientFire(0);
    if (in.fireOrange) clientFire(1);
    // the bits of Game::tick that are purely local
    g_.time_ += dt;
    g_.sim().tick(dt);
    g_.particles_.update(dt);
    updateEntitySounds(g_, dt);
    for (auto& p : g_.portals) if (p.placed) p.open = std::min(1.f, p.open + dt * 4.f);
    if (g_.messageTime > 0) g_.messageTime -= dt;
    g_.viewOffset = g_.viewOffset * std::exp(-dt / kSmoothTau);
    if (length(g_.viewOffset) < 0.01f) g_.viewOffset = {};
    if (++d_->ticksSinceInput >= std::max(1, kTickRate / 60)) { d_->ticksSinceInput = 0; clientSendInput(); stats_.cmdsSent++; }
    clientApplyView(dt);
    // smoothness metric: how far the displayed camera moved this tick (teleports excluded)
    Vec3 disp = g_.origin + g_.viewOffset;
    if (d_->haveDisp && g_.teleports == d_->lastTeleports) {
        double step = length(disp - d_->lastDisp);
        stats_.maxStep = std::max(stats_.maxStep, step); stats_.ticks++;
        if (step > 6.0) stats_.jerkTicks++;
    }
    d_->lastDisp = disp; d_->haveDisp = true; d_->lastTeleports = g_.teleports;
}

void Session::clientApplyView(float dt) {
    if (d_->hist.empty()) return;
    Sim& sim = g_.sim();
    const SnapRec& newest = d_->hist.back();
    // interpolation clock (server time domain): runs in real time, nudged toward newest - delay
    double now = steadySec();
    double target = newest.srv + (now - newest.recv) - kInterpDelay;
    d_->renderTime += dt;
    double diff = target - d_->renderTime;
    if (std::fabs(diff) > 0.5) d_->renderTime = target; else d_->renderTime += diff * 0.03;
    // bracket
    const SnapRec* a = &d_->hist.front(); const SnapRec* b = a;
    float t = 0;
    for (size_t i = 0; i + 1 < d_->hist.size(); i++) {
        if (d_->hist[i + 1].srv >= d_->renderTime) {
            a = &d_->hist[i]; b = &d_->hist[i + 1];
            double span = b->srv - a->srv;
            t = span > 1e-6 ? (float)std::clamp((d_->renderTime - a->srv) / span, 0.0, 1.0) : 1.f;
            break;
        }
        a = b = &d_->hist[i + 1]; t = 0;
    }
    const Snapshot& A = a->s; const Snapshot& B = b->s;
    // partner avatar (host = player index 0 in the snapshot)
    g_.netAvatar.active = (B.players[0].flags & PF_CONNECTED) != 0;
    g_.netAvatar.index = 0;
    g_.netAvatar.origin = lerp(dqvec(A.players[0].pos), dqvec(B.players[0].pos), t);
    g_.netAvatar.yaw = angLerp(dequantAngle(A.players[0].yaw), dequantAngle(B.players[0].yaw), t);
    g_.netAvatar.pitch = dequantAngle(B.players[0].pitch);
    g_.netAvatar.ducked = (B.players[0].flags & PF_DUCKED) != 0;
    // carrying: on this side "player 0" of the Sim is the local player (the host's player 1)
    const QPlayer& meQ = newest.s.players[1]; const QPlayer& hostQ = newest.s.players[0];
    int localObj = meQ.carried >= 0 && meQ.carried < (int)d_->netObjs.size() ? d_->netObjs[(size_t)meQ.carried] : -1;
    int hostObj = hostQ.carried >= 0 && hostQ.carried < (int)d_->netObjs.size() ? d_->netObjs[(size_t)hostQ.carried] : -1;
    sim.setCarriedObject(0, localObj); sim.setCarriedObject(1, hostObj);
    // objects
    const size_t n = std::min({d_->netObjs.size(), A.objs.size(), B.objs.size()});
    for (size_t k = 0; k < n; k++) {
        const QObj& qa = A.objs[k]; const QObj& qb = B.objs[k];
        Sim::NetObj o;
        Vec3 ax0 = normalize(lerp(dqdir(qa.ax0), dqdir(qb.ax0), t)), ax2 = normalize(lerp(dqdir(qa.ax2), dqdir(qb.ax2), t));
        Vec3 ax1 = normalize(cross(ax2, ax0)); ax2 = cross(ax0, ax1);
        o.xf.o = lerp(dqvec(qa.pos), dqvec(qb.pos), t); o.xf.ax[0] = ax0; o.xf.ax[1] = ax1; o.xf.ax[2] = ax2;
        o.visible = (qb.flags & OF_VISIBLE) != 0; o.carried = (qb.flags & OF_CARRIED) != 0; o.activated = (qb.flags & OF_ACTIVATED) != 0;
        o.openTarget = (qb.flags & OF_DOOR_OPEN_TARGET) != 0;
        o.open = (qa.open + (qb.open - qa.open) * t) / 255.f; o.fade = qb.fade / 255.f;
        o.carriedBy = qb.carriedBy;
        if ((int)k == meQ.carried) {   // prediction for the holder: the object follows MY view this very tick
            Vec3 f, l, u; angleVectors(g_.pitch, g_.yaw, f, l, u);
            Vec3 e = g_.eye() + g_.viewOffset, tgt = e + f * 64.f;
            Trace tr = g_.col_.line(e, tgt, MASK_PLAYERSOLID);
            if (tr.fraction < 1) tgt = e + f * std::max(24.f, 64.f * tr.fraction - 18.f);
            o.xf.o = tgt - Vec3{0, 0, 18.f};
        }
        sim.netSetObject((size_t)d_->netObjs[k], o);
    }
    // brush movers
    const size_t nm = std::min({sim.netMoverCount(), A.movers.size(), B.movers.size()});
    for (size_t i = 0; i < nm; i++) {
        float pa = A.movers[i].pos / 65535.f, pb = B.movers[i].pos / 65535.f;
        sim.netSetMover(i, pa + (pb - pa) * t, (B.movers[i].flags & 1) != 0);
    }
    sim.netRefreshBrushOut();
    // portals: the host's pair + my pair (unless a shot of mine is still in flight / the result is newer than this snapshot)
    fromQ(g_.portals[0], newest.s.portals[0]); fromQ(g_.portals[1], newest.s.portals[1]);
    for (int k = 0; k < 2; k++) {
        bool pendingShot = std::any_of(d_->shots.begin(), d_->shots.end(), [&](const PendingShot& s) { return s.which == k; });
        if (pendingShot || newest.s.tick < d_->slotHold[k]) continue;
        fromQ(g_.portals[2 + k], newest.s.portals[2 + k]);
    }
}

} // namespace rf::net
