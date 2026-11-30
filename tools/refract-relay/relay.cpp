// refract-relay: a tiny standalone relay that pairs a Refract co-op host with a client by a short code, for players who
// cannot open a port. It forwards packets verbatim and never looks inside them (no game logic, no accounts, no auth).
// Refract-to-Refract only; MIT licensed like the rest of Refract.
//
// Wire protocol (ENet, 2 channels; channel 0 reliable, channel 1 unreliable), message = [u8 type][payload]:
//   client -> relay   RM_HOST(1) str code      register as the host of `code`
//                     RM_JOIN(2) str code      join the host registered under `code`
//                     RM_DATA(3) u8 flags(bit0 = reliable) u8 channel, payload   forward to the partner
//   relay -> client   RM_OK(10)
//                     RM_ERR(11) str message   (then the connection is closed)
//                     RM_PAIRED(12)            both sides are present; start the normal Refract handshake
//                     RM_PEER_LEFT(13)         the partner left (the host's code stays registered)
//                     RM_DATA(3) ...           from the partner
// str = u16 little-endian length + bytes.
#include <enet/enet.h>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

enum RelayMsg : uint8_t { RM_HOST = 1, RM_JOIN = 2, RM_DATA = 3, RM_OK = 10, RM_ERR = 11, RM_PAIRED = 12, RM_PEER_LEFT = 13 };

struct Room { ENetPeer* host = nullptr; ENetPeer* guest = nullptr; double created = 0; };
struct PeerInfo { std::string code; bool isHost = false; bool registered = false; };

static volatile std::sig_atomic_t g_quit = 0;
static void onSignal(int) { g_quit = 1; }

static double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static void sendMsg(ENetPeer* p, const std::vector<uint8_t>& b, bool reliable = true) {
    if (!p) return;
    ENetPacket* pk = enet_packet_create(b.data(), b.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    enet_peer_send(p, reliable ? 0 : 1, pk);
}
static std::vector<uint8_t> simple(uint8_t t) { return {t}; }
static std::vector<uint8_t> errMsg(const std::string& s) {
    std::vector<uint8_t> b{RM_ERR, (uint8_t)(s.size() & 0xFF), (uint8_t)(s.size() >> 8)};
    b.insert(b.end(), s.begin(), s.end());
    return b;
}
static bool readStr(const uint8_t* d, size_t n, std::string& out) {
    if (n < 2) return false;
    size_t l = d[0] | (d[1] << 8);
    if (l == 0 || l > 64 || n < 2 + l) return false;
    out.assign((const char*)d + 2, l);
    return true;
}

int main(int argc, char** argv) {
    int port = 27101;
    int maxRooms = 256;
    bool quiet = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if ((a == "--port" || a == "-p") && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (a == "--max-rooms" && i + 1 < argc) maxRooms = std::atoi(argv[++i]);
        else if (a == "--quiet") quiet = true;
        else if (a == "--help" || a == "-h") {
            std::printf("refract-relay [--port 27101] [--max-rooms 256] [--quiet]\n"
                        "Pairs a Refract co-op host and client by a short code and forwards their packets.\n");
            return 0;
        } else { std::fprintf(stderr, "unknown argument: %s\n", a.c_str()); return 2; }
    }
    if (enet_initialize() != 0) { std::fprintf(stderr, "enet_initialize failed\n"); return 1; }
    ENetAddress addr; addr.host = ENET_HOST_ANY; addr.port = (enet_uint16)port;
    ENetHost* host = enet_host_create(&addr, (size_t)maxRooms * 2 + 8, 2, 0, 0);
    if (!host) { std::fprintf(stderr, "cannot listen on UDP port %d\n", port); return 1; }
    std::signal(SIGINT, onSignal); std::signal(SIGTERM, onSignal);
    if (!quiet) std::printf("refract-relay listening on UDP %d (up to %d rooms)\n", port, maxRooms);
    std::fflush(stdout);

    std::map<std::string, Room> rooms;
    std::map<ENetPeer*, PeerInfo> peers;

    auto leave = [&](ENetPeer* p) {
        auto it = peers.find(p);
        if (it == peers.end()) return;
        const PeerInfo info = it->second;
        peers.erase(it);
        if (!info.registered) return;
        auto rit = rooms.find(info.code);
        if (rit == rooms.end()) return;
        Room& r = rit->second;
        if (info.isHost) {
            if (r.guest) { sendMsg(r.guest, simple(RM_PEER_LEFT)); enet_peer_disconnect_later(r.guest, 0); peers.erase(r.guest); }
            if (!quiet) std::printf("room %s closed (host left)\n", info.code.c_str());
            rooms.erase(rit);
        } else {
            if (r.host) sendMsg(r.host, simple(RM_PEER_LEFT));
            r.guest = nullptr;
            if (!quiet) std::printf("room %s: client left\n", info.code.c_str());
        }
    };

    while (!g_quit) {
        ENetEvent e;
        while (enet_host_service(host, &e, 50) > 0) {
            switch (e.type) {
                case ENET_EVENT_TYPE_CONNECT:
                    peers[e.peer] = PeerInfo{};
                    enet_peer_timeout(e.peer, 32, 10000, 30000);
                    break;
                case ENET_EVENT_TYPE_DISCONNECT:
                    leave(e.peer);
                    e.peer->data = nullptr;
                    break;
                case ENET_EVENT_TYPE_RECEIVE: {
                    const uint8_t* d = e.packet->data; size_t n = e.packet->dataLength;
                    PeerInfo& pi = peers[e.peer];
                    if (n >= 1 && (d[0] == RM_HOST || d[0] == RM_JOIN) && !pi.registered) {
                        std::string code;
                        if (!readStr(d + 1, n - 1, code)) {
                            sendMsg(e.peer, errMsg("bad code")); enet_peer_disconnect_later(e.peer, 0);
                        } else if (d[0] == RM_HOST) {
                            if (rooms.count(code)) { sendMsg(e.peer, errMsg("that code is already hosting")); enet_peer_disconnect_later(e.peer, 0); }
                            else if ((int)rooms.size() >= maxRooms) { sendMsg(e.peer, errMsg("relay is full, try later")); enet_peer_disconnect_later(e.peer, 0); }
                            else {
                                Room r; r.host = e.peer; r.created = nowSec(); rooms[code] = r;
                                pi.code = code; pi.isHost = true; pi.registered = true;
                                sendMsg(e.peer, simple(RM_OK));
                                if (!quiet) std::printf("room %s opened\n", code.c_str());
                            }
                        } else {
                            auto it = rooms.find(code);
                            if (it == rooms.end()) { sendMsg(e.peer, errMsg("no host is waiting under that code")); enet_peer_disconnect_later(e.peer, 0); }
                            else if (it->second.guest) { sendMsg(e.peer, errMsg("that room already has two players")); enet_peer_disconnect_later(e.peer, 0); }
                            else {
                                it->second.guest = e.peer;
                                pi.code = code; pi.isHost = false; pi.registered = true;
                                sendMsg(e.peer, simple(RM_OK));
                                sendMsg(it->second.host, simple(RM_PAIRED));
                                sendMsg(e.peer, simple(RM_PAIRED));
                                if (!quiet) std::printf("room %s paired\n", code.c_str());
                            }
                        }
                    } else if (n >= 3 && d[0] == RM_DATA && pi.registered) {
                        auto it = rooms.find(pi.code);
                        if (it != rooms.end()) {
                            ENetPeer* other = pi.isHost ? it->second.guest : it->second.host;
                            if (other && n <= 4096) {
                                const bool reliable = (d[1] & 1) != 0;
                                ENetPacket* pk = enet_packet_create(d, n, reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
                                enet_peer_send(other, reliable ? 0 : 1, pk);
                            }
                        }
                    }
                    enet_packet_destroy(e.packet);
                    break;
                }
                default: break;
            }
        }
        // drop rooms nobody joined for a long time (a host that vanished without disconnecting is cleaned by the ENet timeout)
        const double t = nowSec();
        for (auto it = rooms.begin(); it != rooms.end();) {
            if (!it->second.guest && t - it->second.created > 6 * 3600.0) {
                if (it->second.host) { sendMsg(it->second.host, errMsg("room expired")); enet_peer_disconnect_later(it->second.host, 0); peers.erase(it->second.host); }
                it = rooms.erase(it);
            } else ++it;
        }
    }
    enet_host_flush(host);
    enet_host_destroy(host);
    enet_deinitialize();
    return 0;
}
