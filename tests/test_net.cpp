// Unit tests for the co-op networking layer that need no game: wire codecs, delta snapshots under loss, map hash,
// and the ENet transport on loopback with the latency / jitter / loss simulator. Original synthetic data only.
#include "net/protocol.h"
#include "net/transport.h"
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <thread>

using namespace rf;
using namespace rf::net;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static double nowSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

static Snapshot randomSnap(std::mt19937& rng, uint32_t id, size_t nObjs, size_t nMovers) {
    auto ri = [&](int lo, int hi) { return (int)(rng() % (uint32_t)(hi - lo + 1)) + lo; };
    Snapshot s; s.id = id; s.tick = id * 4;
    for (auto& p : s.players) {
        for (int i = 0; i < 3; i++) { p.pos.v[i] = ri(-40000, 40000); p.vel[i] = (int16_t)ri(-3000, 3000); }
        p.yaw = (uint16_t)ri(0, 65535); p.pitch = (uint16_t)ri(0, 65535); p.flags = (uint8_t)ri(0, 7); p.carried = (int16_t)ri(-1, 5);
    }
    for (auto& po : s.portals) {
        po.placed = (uint8_t)ri(0, 1);
        if (po.placed) for (int i = 0; i < 3; i++) { po.o.v[i] = ri(-9000, 9000); po.f.v[i] = (int16_t)ri(-32767, 32767); po.u.v[i] = (int16_t)ri(-32767, 32767); }
    }
    s.objs.resize(nObjs); s.movers.resize(nMovers);
    for (auto& o : s.objs) { for (int i = 0; i < 3; i++) { o.pos.v[i] = ri(-9000, 9000); o.ax0.v[i] = (int16_t)ri(-32767, 32767); o.ax2.v[i] = (int16_t)ri(-32767, 32767); } o.flags = (uint8_t)ri(0, 15); o.open = (uint8_t)ri(0, 255); o.fade = (uint8_t)ri(0, 255); o.carriedBy = (int8_t)ri(-1, 1); }
    for (auto& m : s.movers) { m.pos = (uint16_t)ri(0, 65535); m.flags = (uint8_t)ri(0, 3); }
    return s;
}
static bool sameSnap(const Snapshot& a, const Snapshot& b) {
    if (a.id != b.id || a.tick != b.tick || a.objs.size() != b.objs.size() || a.movers.size() != b.movers.size()) return false;
    for (int i = 0; i < 2; i++) if (!(a.players[i] == b.players[i])) return false;
    for (int i = 0; i < 4; i++) if (!(a.portals[i] == b.portals[i])) return false;
    for (size_t i = 0; i < a.objs.size(); i++) if (!(a.objs[i] == b.objs[i])) return false;
    for (size_t i = 0; i < a.movers.size(); i++) if (!(a.movers[i] == b.movers[i])) return false;
    return true;
}

static void testStreams() {
    Writer w; w.u8(200); w.u16(65000); w.u32(0xDEADBEEF); w.u64(0x0123456789ABCDEFull); w.i16(-1234); w.i32(-7654321); w.f32(3.25f);
    w.vec3({1, -2, 3.5f}); w.str("hello co-op"); w.varint(0); w.varint(127); w.varint(128); w.varint(300000);
    Reader r(w.b.data(), w.b.size());
    CHECK(r.u8() == 200); CHECK(r.u16() == 65000); CHECK(r.u32() == 0xDEADBEEFu); CHECK(r.u64() == 0x0123456789ABCDEFull);
    CHECK(r.i16() == -1234); CHECK(r.i32() == -7654321); CHECK(r.f32() == 3.25f);
    Vec3 v = r.vec3(); CHECK(v.x == 1 && v.y == -2 && v.z == 3.5f);
    CHECK(r.str() == "hello co-op"); CHECK(r.varint() == 0); CHECK(r.varint() == 127); CHECK(r.varint() == 128); CHECK(r.varint() == 300000);
    CHECK(r.ok && r.left() == 0);
    Reader shortR(w.b.data(), 3); shortR.u32(); CHECK(!shortR.ok);   // truncated packets are detected, not read past the end
}

static void testQuantisation() {
    for (float a : {0.f, 0.01f, 45.f, 90.f, 179.9f, -90.f, -179.f}) {
        float d = dequantAngle(quantAngle(a)); float diff = std::fabs(std::remainder(d - a, 360.f));
        CHECK(diff < 0.006f);
    }
    Vec3 p{123.4567f, -88.25f, 0.03f};
    Vec3 q = dqvec(qvec(p));
    CHECK(std::fabs(q.x - p.x) <= 1.f / 32 + 1e-4f && std::fabs(q.y - p.y) <= 1.f / 32 + 1e-4f && std::fabs(q.z - p.z) <= 1.f / 32 + 1e-4f);
    Vec3 n = normalize(Vec3{0.3f, -0.5f, 0.81f});
    Vec3 nn = dqdir(qdir(n));
    CHECK(length(nn - n) < 1e-3f);
}

static void testMapHash() {
    std::vector<uint8_t> a(4096), b;
    for (size_t i = 0; i < a.size(); i++) a[i] = (uint8_t)(i * 31 + 7);
    b = a;
    CHECK(hashBytes(a.data(), a.size()) == hashBytes(b.data(), b.size()));
    b[2000] ^= 1;   // one flipped bit in the middle of the file
    CHECK(hashBytes(a.data(), a.size()) != hashBytes(b.data(), b.size()));
    b = a; b.pop_back();
    CHECK(hashBytes(a.data(), a.size()) != hashBytes(b.data(), b.size()));
}

static void testSnapshotRoundTrip() {
    std::mt19937 rng(1234);
    Snapshot full = randomSnap(rng, 1, 12, 5);
    Writer w; encodeSnapshot(w, full, nullptr);
    Reader r(w.b.data(), w.b.size()); Snapshot out;
    CHECK(decodeSnapshot(r, nullptr, out) && r.left() == 0);
    out.id = full.id; out.tick = full.tick;   // id/tick live in the packet header, not the delta body
    CHECK(sameSnap(out, full));
    // identical to its baseline: a delta costs only a few bytes
    Writer w2; encodeSnapshot(w2, full, &full);
    CHECK(w2.b.size() < 16);
    Reader r2(w2.b.data(), w2.b.size()); Snapshot out2;
    CHECK(decodeSnapshot(r2, &full, out2)); out2.id = full.id; out2.tick = full.tick; CHECK(sameSnap(out2, full));
    // a malformed (truncated) packet is rejected
    Reader bad(w.b.data(), w.b.size() / 2); Snapshot junk; CHECK(!decodeSnapshot(bad, nullptr, junk));
}

// The server sends a stream of snapshots, each delta-encoded against the newest snapshot the client has ACKED; the
// network drops 30% of them and acks are delayed. The client must still reproduce every snapshot it receives exactly.
static void testDeltaUnderLoss() {
    std::mt19937 rng(99);
    Snapshot cur = randomSnap(rng, 0, 10, 4);
    std::vector<Snapshot> history;           // server-side ring of sent snapshots
    std::map<uint32_t, Snapshot> clientHave; // client's decoded snapshots
    uint32_t acked = 0; bool haveAck = false;
    size_t deltaBytes = 0, fullBytes = 0; int received = 0, dropped = 0;
    std::deque<std::pair<int, uint32_t>> ackQueue;   // (deliver at step, snapshot id)
    for (int step = 1; step <= 600; step++) {
        // mutate a few things like a running game would
        cur.id = (uint32_t)step; cur.tick = (uint32_t)step * 4;
        cur.players[1].pos.v[0] += 20; cur.players[0].yaw = (uint16_t)(cur.players[0].yaw + 100);
        if (step % 7 == 0) cur.objs[(size_t)step % cur.objs.size()].pos.v[2] += 16;
        if (step % 50 == 0) cur.movers[1].pos = (uint16_t)(cur.movers[1].pos + 500);
        const Snapshot* base = nullptr;
        if (haveAck) for (auto& h : history) if (h.id == acked) base = &h;
        Writer w; encodeSnapshot(w, cur, base);
        (base ? deltaBytes : fullBytes) += w.b.size();
        const bool hadBase = base != nullptr; const uint32_t baseId = base ? base->id : 0;
        history.push_back(cur); if (history.size() > 64) history.erase(history.begin());
        if (rng() % 100 < 30) { dropped++; continue; }
        Reader r(w.b.data(), w.b.size()); Snapshot out;
        const Snapshot* cbase = hadBase ? &clientHave.at(baseId) : nullptr;
        CHECK(decodeSnapshot(r, cbase, out));
        out.id = cur.id; out.tick = cur.tick;
        CHECK(sameSnap(out, cur));
        clientHave[cur.id] = out; received++;
        ackQueue.push_back({step + 3, cur.id});
        while (!ackQueue.empty() && ackQueue.front().first <= step) { if (!haveAck || ackQueue.front().second > acked) acked = ackQueue.front().second; haveAck = true; ackQueue.pop_front(); }
    }
    CHECK(received > 300 && dropped > 100);
    const size_t n = 600 - (size_t)dropped;
    std::printf("delta under 30%% loss: %d received, avg %.1f bytes/snapshot (full %zu)\n", received, (double)(deltaBytes + fullBytes) / (double)n, fullBytes);
}

struct Pair {
    Transport a, b;
    std::vector<TransportEvent> ea, eb;
    void pump(double seconds, const std::function<bool()>& until = nullptr) {
        double end = nowSec() + seconds;
        while (nowSec() < end) {
            a.service(ea); b.service(eb);
            if (until && until()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};
static int countRecv(const std::vector<TransportEvent>& v, bool rel) { int n = 0; for (auto& e : v) if (e.type == TransportEvent::Receive && e.reliable == rel) n++; return n; }

static bool connectPair(Pair& p, uint16_t port) {
    std::string err;
    if (!p.a.listen(port, err)) { std::printf("listen failed: %s\n", err.c_str()); return false; }
    if (!p.b.connect("127.0.0.1", port, err)) { std::printf("connect failed: %s\n", err.c_str()); return false; }
    bool ca = false, cb = false;
    p.pump(3.0, [&] { for (auto& e : p.ea) if (e.type == TransportEvent::Connect) ca = true; for (auto& e : p.eb) if (e.type == TransportEvent::Connect) cb = true; return ca && cb; });
    return ca && cb;
}

static void testTransportBasic() {
    Pair p; CHECK(connectPair(p, 27890));
    p.ea.clear(); p.eb.clear();
    // handshake-style exchange over the reliable channel, in order
    for (int i = 0; i < 20; i++) { Writer w; w.u8(M_SYNC); w.str("tag" + std::to_string(i)); p.b.send(0, kChanReliable, w.b.data(), w.b.size(), true); }
    p.pump(2.0, [&] { return countRecv(p.ea, true) >= 20; });
    CHECK(countRecv(p.ea, true) == 20);
    int idx = 0; bool ordered = true;
    for (auto& e : p.ea) if (e.type == TransportEvent::Receive) { Reader r(e.data.data(), e.data.size()); r.u8(); if (r.str() != "tag" + std::to_string(idx++)) ordered = false; }
    CHECK(ordered);
    // server -> client unreliable on a clean loopback link is delivered
    for (int i = 0; i < 10; i++) { Writer w; w.u8(M_SNAPSHOT); w.u32((uint32_t)i); p.a.send(0, kChanUnreliable, w.b.data(), w.b.size(), false); p.pump(0.005); }
    p.pump(0.3);
    CHECK(countRecv(p.eb, false) >= 9);
    // graceful disconnect is observed by the peer
    p.b.closeGracefully(300);
    bool gone = false; p.pump(2.0, [&] { for (auto& e : p.ea) if (e.type == TransportEvent::Disconnect) gone = true; return gone; });
    CHECK(gone);
}

static void testSimulator() {
    Pair p; CHECK(connectPair(p, 27891));
    p.ea.clear(); p.eb.clear();
    p.a.setSim({100, 0, 0});   // a receives 100 ms late
    double t0 = nowSec(); Writer w; w.u8(M_SYNC); w.str("late"); p.b.send(0, kChanReliable, w.b.data(), w.b.size(), true);
    double got = 0; p.pump(2.0, [&] { if (countRecv(p.ea, true) > 0) { got = nowSec(); return true; } return false; });
    CHECK(got > 0 && got - t0 >= 0.095 && got - t0 < 0.4);
    // 40% loss: roughly 60% of unreliable packets survive, reliable ones are all delivered (just later)
    p.ea.clear(); p.a.setSim({10, 4, 40});
    const int N = 400;
    for (int i = 0; i < N; i++) { Writer u; u.u8(M_INPUT); u.u32((uint32_t)i); p.b.send(0, kChanUnreliable, u.b.data(), u.b.size(), false); if (i % 10 == 0) p.pump(0.003); }
    for (int i = 0; i < 30; i++) { Writer r; r.u8(M_SYNC); r.str("r" + std::to_string(i)); p.b.send(0, kChanReliable, r.b.data(), r.b.size(), true); }
    p.pump(3.0, [&] { return countRecv(p.ea, true) >= 30; });
    int rel = countRecv(p.ea, true), unrel = countRecv(p.ea, false);
    CHECK(rel == 30);
    std::printf("simulator 40%% loss: %d/%d unreliable arrived, %llu dropped by the simulator\n", unrel, N, (unsigned long long)p.a.stats().simDropped);
    CHECK(unrel > N * 0.35 && unrel < N * 0.85);
    CHECK(p.a.stats().simDropped > N * 0.15);
}

static void testRefusedConnection() {
    Transport t; std::string err;
    // nothing listens on this port: the connect must fail by event within a bounded time, never hang
    bool started = t.connect("127.0.0.1", 27899, err);
    CHECK(started);
    std::vector<TransportEvent> ev; double end = nowSec() + 8; bool gone = false;
    while (nowSec() < end && !gone) { t.service(ev); for (auto& e : ev) if (e.type == TransportEvent::Disconnect) gone = true; ev.clear(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    CHECK(gone);
}

int main() {
    testStreams();
    testQuantisation();
    testMapHash();
    testSnapshotRoundTrip();
    testDeltaUnderLoss();
    testTransportBasic();
    testSimulator();
    testRefusedConnection();
    if (g_fail) { std::printf("%d net test failure(s)\n", g_fail); return 1; }
    std::printf("net tests passed\n");
    return 0;
}
