#include "net/transport.h"
#include "net/protocol.h"
#include <enet/enet.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include "core/log.h"

namespace rf::net {

// refract-relay message ids (first byte of every packet exchanged with the relay)
enum RelayMsg : uint8_t { RM_HOST = 1, RM_JOIN = 2, RM_DATA = 3, RM_OK = 10, RM_ERR = 11, RM_PAIRED = 12, RM_PEER_LEFT = 13 };

static int g_enetRefs = 0;

Transport::Transport() {
    if (g_enetRefs++ == 0) enet_initialize();
    rng_ ^= (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count();
}
Transport::~Transport() {
    shutdown();
    if (--g_enetRefs == 0) enet_deinitialize();
}

double Transport::nowSec() const {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
uint32_t Transport::rnd() { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; return rng_; }

void Transport::shutdown() {
    if (host_) {
        for (auto& [id, p] : peers_) enet_peer_disconnect_now(p, 0);
        if (relayPeer_) enet_peer_disconnect_now(relayPeer_, 0);
        enet_host_flush(host_);
        enet_host_destroy(host_);
    }
    host_ = nullptr; peers_.clear(); queue_.clear(); lastReliableDue_.clear(); relayPeer_ = nullptr;
    relayed_ = false; relayState_ = 0; relayVirtualPeer_ = -1; server_ = false;
}

void Transport::closeGracefully(int maxMs) {
    if (!host_) return;
    for (auto& [id, p] : peers_) enet_peer_disconnect_later(p, 0);
    if (relayPeer_) enet_peer_disconnect_later(relayPeer_, 0);
    enet_host_flush(host_);
    double deadline = nowSec() + maxMs / 1000.0;
    ENetEvent e;
    while (nowSec() < deadline && (!peers_.empty() || relayPeer_)) {
        while (enet_host_service(host_, &e, 5) > 0) {
            if (e.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(e.packet);
            else if (e.type == ENET_EVENT_TYPE_DISCONNECT) {
                if (e.peer == relayPeer_) relayPeer_ = nullptr;
                else { int id = (int)(intptr_t)e.peer->data - 1; peers_.erase(id); e.peer->data = nullptr; }
            }
        }
    }
    shutdown();
}

bool Transport::listen(uint16_t port, std::string& err) {
    shutdown();
    ENetAddress a{}; a.host = ENET_HOST_ANY; a.port = port;
    host_ = enet_host_create(&a, 2, kNumChannels, 0, 0);
    if (!host_) { err = "could not open UDP port " + std::to_string(port) + " (already in use?)"; return false; }
    server_ = true; port_ = port;
    return true;
}

bool Transport::connect(const std::string& hostName, uint16_t port, std::string& err) {
    shutdown();
    host_ = enet_host_create(nullptr, 1, kNumChannels, 0, 0);
    if (!host_) { err = "could not create a UDP socket"; return false; }
    ENetAddress a{};
    if (enet_address_set_host(&a, hostName.c_str()) != 0) { err = "cannot resolve host \"" + hostName + "\""; shutdown(); return false; }
    a.port = port;
    ENetPeer* p = enet_host_connect(host_, &a, kNumChannels, 0);
    if (!p) { err = "could not start connecting"; shutdown(); return false; }
    int id = nextPeerId_++;
    p->data = (void*)(intptr_t)(id + 1);
    peers_[id] = p;
    enet_peer_timeout(p, 8, 3000, 6000);   // fail fast when nobody answers; relaxed once connected (see service)
    return true;
}

bool Transport::hostViaRelay(const std::string& relayHost, uint16_t relayPort, const std::string& code, std::string& err) {
    if (!connect(relayHost, relayPort, err)) return false;
    relayed_ = true; relayHost_ = true; relayState_ = 1; relayCode_ = code; server_ = true;
    relayPeer_ = peers_[0]; peers_.clear();
    return true;
}
bool Transport::joinViaRelay(const std::string& relayHost, uint16_t relayPort, const std::string& code, std::string& err) {
    if (!connect(relayHost, relayPort, err)) return false;
    relayed_ = true; relayHost_ = false; relayState_ = 1; relayCode_ = code; server_ = false;
    relayPeer_ = peers_[0]; peers_.clear();
    return true;
}

void Transport::enqueue(TransportEvent ev) {
    double now = nowSec(), due = now;
    if (sim_.active() && ev.type == TransportEvent::Receive) {
        if (!ev.reliable) {
            if (sim_.lossPct > 0 && (rnd() % 100000) < (uint32_t)(sim_.lossPct * 1000.f)) { stats_.simDropped++; return; }
        }
        double j = sim_.jitterMs ? ((int)(rnd() % (2 * sim_.jitterMs + 1)) - sim_.jitterMs) : 0;
        due = now + std::max(0.0, sim_.latencyMs + j) / 1000.0;
        if (ev.reliable) {
            if (sim_.lossPct > 0 && (rnd() % 100000) < (uint32_t)(sim_.lossPct * 1000.f)) due += (3.0 * sim_.latencyMs + 40.0) / 1000.0;
            double& last = lastReliableDue_[ev.peer];
            due = std::max(due, last + 1e-6);
            last = due;
        }
    } else if (sim_.active()) {
        // connect/disconnect events stay ordered behind data that is still "in flight"
        double& last = lastReliableDue_[ev.peer];
        due = std::max(now + sim_.latencyMs / 1000.0, last + 1e-6);
        last = due;
    }
    queue_.push_back({due, seq_++, std::move(ev)});
}

void Transport::handleRelayMessage(const uint8_t* d, size_t n) {
    if (n < 1) return;
    switch (d[0]) {
        case RM_OK: break;
        case RM_ERR: {
            Reader r(d + 1, n - 1); relayErr_ = r.str(); relayState_ = -1;
            TransportEvent ev; ev.type = TransportEvent::Disconnect; ev.peer = 0; enqueue(std::move(ev));
            break;
        }
        case RM_PAIRED: {
            relayState_ = 2; relayVirtualPeer_ = relayHost_ ? 1 : 0;
            TransportEvent ev; ev.type = TransportEvent::Connect; ev.peer = relayVirtualPeer_; enqueue(std::move(ev));
            break;
        }
        case RM_PEER_LEFT: {
            relayState_ = 1;
            TransportEvent ev; ev.type = TransportEvent::Disconnect; ev.peer = relayVirtualPeer_ < 0 ? 0 : relayVirtualPeer_; enqueue(std::move(ev));
            break;
        }
        case RM_DATA: {
            if (n < 3) break;
            TransportEvent ev; ev.type = TransportEvent::Receive; ev.peer = relayVirtualPeer_ < 0 ? 0 : relayVirtualPeer_;
            ev.reliable = (d[1] & 1) != 0; ev.channel = d[2];
            ev.data.assign(d + 3, d + n);
            enqueue(std::move(ev));
            break;
        }
        default: break;
    }
}

void Transport::service(std::vector<TransportEvent>& out) {
    if (!host_) return;
    ENetEvent e;
    while (enet_host_service(host_, &e, 0) > 0) {
        switch (e.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                if (relayed_) {
                    // connected to the relay: register / join with the code
                    enet_peer_timeout(e.peer, 32, 10000, 30000);
                    Writer w; w.u8(relayHost_ ? RM_HOST : RM_JOIN); w.str(relayCode_);
                    ENetPacket* p = enet_packet_create(w.b.data(), w.b.size(), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(e.peer, 0, p);
                    break;
                }
                int id;
                if (e.peer->data) { id = (int)(intptr_t)e.peer->data - 1; enet_peer_timeout(e.peer, 32, 10000, 30000); }   // outgoing connection we created
                else { id = nextPeerId_++; e.peer->data = (void*)(intptr_t)(id + 1); peers_[id] = e.peer; enet_peer_timeout(e.peer, 32, 10000, 30000); }
                TransportEvent ev; ev.type = TransportEvent::Connect; ev.peer = id; enqueue(std::move(ev));
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {
                RF_LOG("net: transport disconnect (peer data %u, rtt %u ms, lost %u)", (unsigned)e.data, (unsigned)e.peer->roundTripTime, (unsigned)e.peer->packetsLost);
                if (relayed_) {
                    relayPeer_ = nullptr;
                    TransportEvent ev; ev.type = TransportEvent::Disconnect; ev.peer = relayVirtualPeer_ < 0 ? 0 : relayVirtualPeer_;
                    if (relayErr_.empty()) relayErr_ = "lost connection to the relay";
                    relayState_ = -1; enqueue(std::move(ev));
                    break;
                }
                int id = (int)(intptr_t)e.peer->data - 1;
                peers_.erase(id);
                e.peer->data = nullptr;
                TransportEvent ev; ev.type = TransportEvent::Disconnect; ev.peer = id; enqueue(std::move(ev));
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                stats_.packetsIn++; stats_.bytesIn += e.packet->dataLength + 28;
                if (relayed_) handleRelayMessage(e.packet->data, e.packet->dataLength);
                else {
                    TransportEvent ev; ev.type = TransportEvent::Receive; ev.peer = (int)(intptr_t)e.peer->data - 1;
                    ev.channel = e.channelID; ev.reliable = (e.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0 || e.channelID == kChanReliable;
                    ev.data.assign(e.packet->data, e.packet->data + e.packet->dataLength);
                    enqueue(std::move(ev));
                }
                enet_packet_destroy(e.packet);
                break;
            }
            default: break;
        }
    }
    // deliver due events in (due, seq) order
    if (!queue_.empty()) {
        double now = nowSec();
        std::sort(queue_.begin(), queue_.end(), [](const Pending& a, const Pending& b) { return a.due != b.due ? a.due < b.due : a.seq < b.seq; });
        size_t k = 0;
        while (k < queue_.size() && queue_[k].due <= now) { out.push_back(std::move(queue_[k].ev)); k++; }
        queue_.erase(queue_.begin(), queue_.begin() + k);
    }
}

bool Transport::send(int peer, int channel, const uint8_t* data, size_t n, bool reliable) {
    if (!host_) return false;
    stats_.packetsOut++; stats_.bytesOut += n + 28;
    if (relayed_) {
        if (!relayPeer_ || relayState_ != 2) return false;
        std::vector<uint8_t> b(n + 3);
        b[0] = RM_DATA; b[1] = reliable ? 1 : 0; b[2] = (uint8_t)channel;
        std::copy(data, data + n, b.begin() + 3);
        ENetPacket* p = enet_packet_create(b.data(), b.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        bool ok = enet_peer_send(relayPeer_, reliable ? 0 : 1, p) == 0;
        if (reliable) enet_host_flush(host_);
        return ok;
    }
    auto it = peers_.find(peer);
    if (it == peers_.end()) return false;
    ENetPacket* p = enet_packet_create(data, n, reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    int rc = enet_peer_send(it->second, (uint8_t)(reliable ? kChanReliable : kChanUnreliable), p);
    if (reliable) enet_host_flush(host_);
    (void)channel;
    return rc == 0;
}

void Transport::disconnect(int peer) {
    if (!host_) return;
    if (relayed_) { if (relayPeer_) enet_peer_disconnect_later(relayPeer_, 0); enet_host_flush(host_); return; }
    auto it = peers_.find(peer);
    if (it == peers_.end()) return;
    enet_peer_disconnect_later(it->second, 0);
    enet_host_flush(host_);
}

} // namespace rf::net
