#pragma once
// Co-op session (listen server). The host runs the authoritative Sim; the client runs the same map from its OWN files
// with client-side prediction for its own movement and interpolation for everything else.
// See net/protocol.h for the wire format. One Session per Game; the app calls:
//   pump()                  every frame (any screen)
//   hostPre()/hostPost()    around Game::tick on the host (and offline)
//   clientTick()            instead of Game::tick on a client that is playing
//   onMapLoaded()           after Game::loadMap on the host (re-syncs the partner)
#include "core/math.h"
#include "net/protocol.h"
#include "net/transport.h"
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace rf {
class Game; class Vfs; struct Input;
namespace net {

enum class Mode { Off, Host, Client };
enum class PeerState { None, Connecting, Handshake, Loading, Playing };

struct NetStats {
    // client
    uint64_t snapsRecv = 0, snapsMissed = 0, fullSnaps = 0, cmdsSent = 0, corrections = 0, hardSnaps = 0;
    double corrSum = 0, corrMax = 0, maxStep = 0; uint64_t jerkTicks = 0, ticks = 0;
    double rttMs = 0; uint64_t snapBytes = 0;
    // host
    uint64_t snapsSent = 0, snapBytesSent = 0, cmdsRecv = 0, cmdsDup = 0, cmdStalls = 0, cmdCatchups = 0, shotsOk = 0, shotsRejected = 0;
    double clientRttMs = 0;
};

class Session {
public:
    Session(Game& g, Vfs& vfs);
    ~Session();

    // ---- app hooks
    std::function<bool(const std::string& map, std::string& err)> loadMap;   // client: load the host's map (app-side screen handling)
    std::function<void(const std::string& message)> onFailure;               // refused / lost: message for the UI

    // ---- control
    bool host(uint16_t port, std::string& err);                                       // needs a loaded map
    bool hostRelay(const std::string& relay, uint16_t port, const std::string& code, std::string& err);
    bool connect(const std::string& addr, std::string& err);                          // "host" or "host:port"
    bool connectRelay(const std::string& relay, uint16_t port, const std::string& code, std::string& err);
    void disconnect(const std::string& reason = "");
    void setSim(const SimConfig& c) { tr_.setSim(c); }
    Transport& transport() { return tr_; }

    Mode mode() const { return mode_; }
    bool active() const { return mode_ != Mode::Off; }
    bool isClient() const { return mode_ == Mode::Client; }
    bool isHost() const { return mode_ == Mode::Host; }
    bool partnerPlaying() const { return mode_ == Mode::Host && peerState_ == PeerState::Playing; }
    bool clientPlaying() const { return mode_ == Mode::Client && peerState_ == PeerState::Playing; }
    PeerState peerState() const { return peerState_; }
    std::string status() const { return status_; }       // one line for the UI / launcher
    std::string hudLine() const;                          // connection + latency for the HUD
    const NetStats& stats() const { return stats_; }

    // ---- per-frame / per-tick
    void pump();
    void hostPre(float dt);
    void hostPost(float dt);
    void clientTick(const Input& in, float dt);
    void onMapLoaded();
    void pingFromView();                                   // the ping key
    void sendSync(const std::string& tag);
    bool gotSync(const std::string& tag) const { return syncs_.count(tag) != 0; }
    uint32_t tickCount() const { return tick_; }
    std::string describe() const;                          // NETSTAT line for tests

    void setPredict(bool on) { predict_ = on; }           // net_predict (off = no client-side prediction, for comparisons)
    bool predict() const { return predict_; }
    void loadColors(const std::string& path);              // optional coop_colors.txt (see README)

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    Game& g_; Vfs& vfs_;
    Transport tr_;
    Mode mode_ = Mode::Off;
    PeerState peerState_ = PeerState::None;
    int peer_ = -1;
    std::string status_;
    NetStats stats_;
    uint32_t tick_ = 0;
    std::set<std::string> syncs_;
    float pingCooldown_ = 0;
    bool predict_ = true;

    // shared helpers / handlers (session.cpp)
    void handle(const TransportEvent& ev);
    void sendReliable(const Writer& w);
    void sendUnreliable(const Writer& w);
    void fail(const std::string& msg);
    bool mapHash(const std::string& map, uint64_t& hash, uint32_t& size);
    void rebuildObjIndex();
    // host
    void hostHandle(const TransportEvent& ev);
    void hostActivatePartner();
    void hostStepRemote(const Cmd& c, float dt);
    void hostSendSnapshot();
    void hostPortalShot(Reader& r);
    // client
    void clientHandle(const TransportEvent& ev);
    void clientBeginLoad(const std::string& map, uint64_t hash, uint32_t size);
    void clientOnSnapshot(Reader& r);
    void clientReconcile(const Snapshot& s, uint32_t lastCmd);
    void clientApplyView(float dt);
    void clientSendInput();
    void clientFire(int which);
    void clientPortalResult(Reader& r);
    void addPing(int owner, Vec3 pos);
};

} // namespace net
} // namespace rf
