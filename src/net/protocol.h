#pragma once
// Refract co-op wire protocol (Refract-to-Refract only; clean-room, MIT). Not related to any Valve/Steam protocol.
//
// Transport: ENet, two channels.
//   channel 0  reliable ordered   : handshake, map load, portal shots/results, pings, sync tags, kick reasons
//   channel 1  unreliable sequenced: client INPUT commands, server SNAPSHOTs (delta-compressed vs last acked snapshot)
// Every packet is  [u8 type][payload]  with little-endian fields.
#include "core/math.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rf::net {

constexpr uint32_t kMagic = 0x4F434652;   // "RFCO"
constexpr uint16_t kProtocolVersion = 1;
constexpr int kChanReliable = 0, kChanUnreliable = 1, kNumChannels = 2;
constexpr int kTickRate = 120;            // gameplay tick (the host's fixed step; commands are one per tick)
constexpr uint16_t kDefaultPort = 27100;

enum MsgType : uint8_t {
    // reliable
    M_HELLO = 1,        // C->S  u32 magic, u16 proto, str name
    M_WELCOME = 2,      // S->C  u16 proto, u8 playerIndex, u16 snapRate, str map, u64 hash, u32 size, u32 tick, colors
    M_REJECT = 3,       // S->C  str reason
    M_MAP_READY = 4,    // C->S  u64 hash, u32 size, u8 ok
    M_START = 5,        // S->C  u32 tick, vec3 spawn, f32 yaw
    M_MAP_CHANGE = 6,   // S->C  str map, u64 hash, u32 size
    M_PORTAL_SHOT = 7,  // C->S  u32 shotId, u8 which, vec3 eye, vec3 dir
    M_PORTAL_RESULT = 8,// S->C  u32 shotId, u8 ok, u8 which, portal(o,f,u)
    M_PING_MARK = 9,    // C->S  vec3 pos     S->C  u8 owner, vec3 pos
    M_SYNC = 10,        // both  str tag (test/script rendezvous)
    M_KICK = 11,        // both  str reason (sent just before disconnecting)
    M_TEXT = 12,        // S->C  str message for the HUD
    // unreliable sequenced
    M_INPUT = 20,       // C->S  u32 clientMs, u32 ackSnap, u8 count, u32 firstSeq, cmds
    M_SNAPSHOT = 21,    // S->C  see Snapshot codec
};

// ---- byte streams ---------------------------------------------------------------------------------------------
struct Writer {
    std::vector<uint8_t> b;
    void u8(uint32_t v) { b.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v); u8(v >> 8); }
    void u32(uint32_t v) { u16(v); u16(v >> 16); }
    void u64(uint64_t v) { u32((uint32_t)v); u32((uint32_t)(v >> 32)); }
    void i16(int v) { u16((uint16_t)(int16_t)v); }
    void i32(int32_t v) { u32((uint32_t)v); }
    void f32(float f) { uint32_t v; std::memcpy(&v, &f, 4); u32(v); }
    void vec3(Vec3 v) { f32(v.x); f32(v.y); f32(v.z); }
    void str(const std::string& s) { u16((uint32_t)s.size()); b.insert(b.end(), s.begin(), s.end()); }
    void varint(uint32_t v) { while (v >= 0x80) { u8((v & 0x7F) | 0x80); v >>= 7; } u8(v); }
};
struct Reader {
    const uint8_t* p; size_t n, pos = 0; bool ok = true;
    Reader(const uint8_t* d, size_t len) : p(d), n(len) {}
    bool need(size_t k) { if (pos + k > n) { ok = false; return false; } return true; }
    uint8_t u8() { if (!need(1)) return 0; return p[pos++]; }
    uint16_t u16() { uint16_t a = u8(); a |= (uint16_t)u8() << 8; return a; }
    uint32_t u32() { uint32_t a = u16(); a |= (uint32_t)u16() << 16; return a; }
    uint64_t u64() { uint64_t a = u32(); a |= (uint64_t)u32() << 32; return a; }
    int i16() { return (int16_t)u16(); }
    int32_t i32() { return (int32_t)u32(); }
    float f32() { uint32_t v = u32(); float f; std::memcpy(&f, &v, 4); return f; }
    Vec3 vec3() { Vec3 v; v.x = f32(); v.y = f32(); v.z = f32(); return v; }
    std::string str() { uint32_t l = u16(); if (!need(l)) return {}; std::string s((const char*)p + pos, l); pos += l; return s; }
    uint32_t varint() { uint32_t v = 0; int sh = 0; for (;;) { uint8_t c = u8(); if (!ok) return 0; v |= (uint32_t)(c & 0x7F) << sh; if (!(c & 0x80)) break; sh += 7; if (sh > 28) { ok = false; break; } } return v; }
    size_t left() const { return n - pos; }
};

// 64-bit FNV-1a over the raw map file: both sides hash their OWN copy of maps/<name>.bsp and compare.
inline uint64_t hashBytes(const uint8_t* d, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 1099511628211ull; }
    return h;
}

// ---- input command: one per gameplay tick ----------------------------------------------------------------------
enum CmdButtons : uint16_t { B_FWD = 1, B_BACK = 2, B_LEFT = 4, B_RIGHT = 8, B_JUMP = 16, B_DUCK = 32, B_USE = 64 };
struct Cmd {
    uint32_t seq = 0;
    uint16_t buttons = 0;
    uint16_t yaw = 0, pitch = 0;       // 16-bit angles (0..65535 = 0..360 deg); both sides use the dequantized values
    bool operator==(const Cmd&) const = default;
};
inline uint16_t quantAngle(float deg) { float t = deg / 360.f; t -= std::floor(t); return (uint16_t)((int)(t * 65536.f) & 0xFFFF); }
inline float dequantAngle(uint16_t q) { float d = q * (360.f / 65536.f); return d > 180.f ? d - 360.f : d; }

// ---- quantized snapshot state ---------------------------------------------------------------------------------
// Every struct is compared field-wise: an entry that is bit-identical to the baseline costs one bit.
struct QVec { int32_t v[3] = {0, 0, 0}; bool operator==(const QVec&) const = default; };      // 1/16 unit
struct QDir { int16_t v[3] = {0, 0, 0}; bool operator==(const QDir&) const = default; };      // unit vector * 32767
inline int32_t qpos(float f) { return (int32_t)std::lround(f * 16.f); }
inline float dqpos(int32_t q) { return q / 16.f; }
inline QVec qvec(Vec3 p) { QVec q; q.v[0] = qpos(p.x); q.v[1] = qpos(p.y); q.v[2] = qpos(p.z); return q; }
inline Vec3 dqvec(const QVec& q) { return {dqpos(q.v[0]), dqpos(q.v[1]), dqpos(q.v[2])}; }
inline QDir qdir(Vec3 d) { QDir q; for (int i = 0; i < 3; i++) q.v[i] = (int16_t)std::lround(std::clamp(d[i], -1.f, 1.f) * 32767.f); return q; }
inline Vec3 dqdir(const QDir& q) { return normalize(Vec3{q.v[0] / 32767.f, q.v[1] / 32767.f, q.v[2] / 32767.f}); }

enum PlayerFlags : uint8_t { PF_DUCKED = 1, PF_ONGROUND = 2, PF_CONNECTED = 4 };
struct QPlayer {
    QVec pos; int16_t vel[3] = {0, 0, 0}; uint16_t yaw = 0, pitch = 0; uint8_t flags = 0; int16_t carried = -1;
    bool operator==(const QPlayer&) const = default;
};
struct QPortal {
    uint8_t placed = 0; QVec o; QDir f, u;
    bool operator==(const QPortal&) const = default;
};
enum ObjFlags : uint8_t { OF_VISIBLE = 1, OF_CARRIED = 2, OF_ACTIVATED = 4, OF_DOOR_OPEN_TARGET = 8 };
struct QObj {
    QVec pos; QDir ax0, ax2; uint8_t flags = 0, open = 0, fade = 255; int8_t carriedBy = -1;
    bool operator==(const QObj&) const = default;
};
struct QMover {
    uint16_t pos = 0; uint8_t flags = 0;   // pos: 0..65535 over 0..1
    bool operator==(const QMover&) const = default;
};

struct Snapshot {
    uint32_t id = 0, tick = 0;
    QPlayer players[2];
    QPortal portals[4];
    std::vector<QObj> objs;
    std::vector<QMover> movers;
};

// Delta-encode `cur` against `base` (nullptr = full). Layout after the packet header:
//   players: u8 mask of changed players, each full QPlayer
//   portals: u8 mask of 4, each full QPortal
//   objs:    varint count, bitset of changed entries, each full QObj
//   movers:  varint count, bitset of changed entries, each full QMover
void encodeSnapshot(Writer& w, const Snapshot& cur, const Snapshot* base);
// Apply a delta onto a copy of `base` (nullptr = full). Returns false on a malformed packet.
bool decodeSnapshot(Reader& r, const Snapshot* base, Snapshot& out);

} // namespace rf::net
