#pragma once
// ENet transport for Refract co-op, with a built-in network simulator (latency / jitter / loss) for tests.
// Channels: 0 = reliable ordered, 1 = unreliable sequenced (see net/protocol.h).
// The simulator acts on packets this endpoint RECEIVES (so setting it on both ends gives RTT = 2 * latency):
//   * unreliable packets are dropped with probability `lossPct` and delayed by latency +- jitter (so they may reorder)
//   * reliable packets are never lost; with probability `lossPct` they take an extra "retransmit" delay
//     (3 * latency + 40 ms), exactly what a lost-and-resent reliable packet looks like to the receiver
//   * reliable packets keep their order among themselves (like ENet's ordered channel)
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

struct _ENetHost; struct _ENetPeer;

namespace rf::net {

struct SimConfig {
    int latencyMs = 0;      // one-way delay added to everything received
    int jitterMs = 0;       // uniform +- jitter on each packet
    float lossPct = 0;      // 0..100
    bool active() const { return latencyMs > 0 || jitterMs > 0 || lossPct > 0; }
};

struct TransportEvent {
    enum Type { Connect, Disconnect, Receive } type = Receive;
    int peer = -1;
    int channel = 0;
    bool reliable = false;
    std::vector<uint8_t> data;
};

struct TransportStats {
    uint64_t bytesIn = 0, bytesOut = 0, packetsIn = 0, packetsOut = 0, simDropped = 0;
};

class Transport {
public:
    Transport();
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    // Direct modes.
    bool listen(uint16_t port, std::string& err);                                   // accept up to 2 peers
    bool connect(const std::string& host, uint16_t port, std::string& err);         // peer id of the server = 0
    // Via a refract-relay (tools/refract-relay): both sides meet by a short code; data is forwarded verbatim.
    bool hostViaRelay(const std::string& relayHost, uint16_t relayPort, const std::string& code, std::string& err);
    bool joinViaRelay(const std::string& relayHost, uint16_t relayPort, const std::string& code, std::string& err);

    bool active() const { return host_ != nullptr; }
    bool isServer() const { return server_; }
    // Pump the socket and deliver due events (call every tick/frame).
    void service(std::vector<TransportEvent>& out);
    bool send(int peer, int channel, const uint8_t* data, size_t n, bool reliable);
    void disconnect(int peer);      // graceful (flushes pending reliable data first)
    void shutdown();                // drop everything
    void closeGracefully(int maxMs);   // flush queued reliable data, disconnect politely (blocks up to maxMs), then shutdown()

    void setSim(const SimConfig& c) { sim_ = c; }
    const SimConfig& sim() const { return sim_; }
    const TransportStats& stats() const { return stats_; }
    uint16_t boundPort() const { return port_; }
    int relayState() const { return relayState_; }   // 0 not relayed, 1 waiting for partner, 2 paired, -1 error
    const std::string& relayError() const { return relayErr_; }

private:
    struct Pending { double due; uint64_t seq; TransportEvent ev; };
    void enqueue(TransportEvent ev);
    double nowSec() const;
    void handleRelayMessage(const uint8_t* d, size_t n);
    uint32_t rnd();

    _ENetHost* host_ = nullptr;
    bool server_ = false;
    uint16_t port_ = 0;
    std::map<int, _ENetPeer*> peers_;
    int nextPeerId_ = 0;
    SimConfig sim_;
    TransportStats stats_;
    std::vector<Pending> queue_;
    uint64_t seq_ = 0;
    std::map<int, double> lastReliableDue_;
    uint32_t rng_ = 0x9E3779B9u;
    // relay
    bool relayed_ = false, relayHost_ = false;
    int relayState_ = 0; std::string relayErr_, relayCode_;
    _ENetPeer* relayPeer_ = nullptr;
    int relayVirtualPeer_ = -1;
};

} // namespace rf::net
