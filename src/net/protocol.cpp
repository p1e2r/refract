#include "net/protocol.h"

namespace rf::net {

namespace {
void wQVec(Writer& w, const QVec& q) { for (int i = 0; i < 3; i++) w.i32(q.v[i]); }
void rQVec(Reader& r, QVec& q) { for (int i = 0; i < 3; i++) q.v[i] = r.i32(); }
void wQDir(Writer& w, const QDir& q) { for (int i = 0; i < 3; i++) w.i16(q.v[i]); }
void rQDir(Reader& r, QDir& q) { for (int i = 0; i < 3; i++) q.v[i] = (int16_t)r.i16(); }

void wPlayer(Writer& w, const QPlayer& p) {
    wQVec(w, p.pos); for (int i = 0; i < 3; i++) w.i16(p.vel[i]);
    w.u16(p.yaw); w.u16(p.pitch); w.u8(p.flags); w.i16(p.carried);
}
void rPlayer(Reader& r, QPlayer& p) {
    rQVec(r, p.pos); for (int i = 0; i < 3; i++) p.vel[i] = (int16_t)r.i16();
    p.yaw = r.u16(); p.pitch = r.u16(); p.flags = r.u8(); p.carried = (int16_t)r.i16();
}
void wPortal(Writer& w, const QPortal& p) { w.u8(p.placed); if (p.placed) { wQVec(w, p.o); wQDir(w, p.f); wQDir(w, p.u); } }
void rPortal(Reader& r, QPortal& p) { p = QPortal{}; p.placed = r.u8(); if (p.placed) { rQVec(r, p.o); rQDir(r, p.f); rQDir(r, p.u); } }
void wObj(Writer& w, const QObj& o) { wQVec(w, o.pos); wQDir(w, o.ax0); wQDir(w, o.ax2); w.u8(o.flags); w.u8(o.open); w.u8(o.fade); w.u8((uint8_t)o.carriedBy); }
void rObj(Reader& r, QObj& o) { rQVec(r, o.pos); rQDir(r, o.ax0); rQDir(r, o.ax2); o.flags = r.u8(); o.open = r.u8(); o.fade = r.u8(); o.carriedBy = (int8_t)r.u8(); }
void wMover(Writer& w, const QMover& m) { w.u16(m.pos); w.u8(m.flags); }
void rMover(Reader& r, QMover& m) { m.pos = r.u16(); m.flags = r.u8(); }

template <class T, class WF>
void wList(Writer& w, const std::vector<T>& cur, const std::vector<T>* base, WF wf) {
    w.varint((uint32_t)cur.size());
    size_t nb = (cur.size() + 7) / 8;
    std::vector<uint8_t> bits(nb, 0);
    std::vector<uint8_t> body;
    for (size_t i = 0; i < cur.size(); i++) {
        bool same = base && i < base->size() && (*base)[i] == cur[i];
        if (!same) bits[i >> 3] |= (uint8_t)(1u << (i & 7));
    }
    w.b.insert(w.b.end(), bits.begin(), bits.end());
    for (size_t i = 0; i < cur.size(); i++) if (bits[i >> 3] & (1u << (i & 7))) wf(w, cur[i]);
}
template <class T, class RF>
bool rList(Reader& r, const std::vector<T>* base, std::vector<T>& out, RF rf) {
    uint32_t n = r.varint();
    if (!r.ok || n > 65536) return false;
    size_t nb = (n + 7) / 8;
    if (!r.need(nb)) return false;
    const uint8_t* bits = r.p + r.pos; r.pos += nb;
    out.assign(n, T{});
    for (uint32_t i = 0; i < n; i++) {
        if (bits[i >> 3] & (1u << (i & 7))) rf(r, out[i]);
        else if (base && i < base->size()) out[i] = (*base)[i];
        else return false;   // unchanged entry with no baseline: corrupt
        if (!r.ok) return false;
    }
    return true;
}
} // namespace

void encodeSnapshot(Writer& w, const Snapshot& cur, const Snapshot* base) {
    uint8_t pm = 0;
    for (int i = 0; i < 2; i++) if (!base || !(base->players[i] == cur.players[i])) pm |= (uint8_t)(1u << i);
    w.u8(pm);
    for (int i = 0; i < 2; i++) if (pm & (1u << i)) wPlayer(w, cur.players[i]);
    uint8_t qm = 0;
    for (int i = 0; i < 4; i++) if (!base || !(base->portals[i] == cur.portals[i])) qm |= (uint8_t)(1u << i);
    w.u8(qm);
    for (int i = 0; i < 4; i++) if (qm & (1u << i)) wPortal(w, cur.portals[i]);
    wList(w, cur.objs, base ? &base->objs : nullptr, wObj);
    wList(w, cur.movers, base ? &base->movers : nullptr, wMover);
}

bool decodeSnapshot(Reader& r, const Snapshot* base, Snapshot& out) {
    Snapshot s;
    if (base) { s.players[0] = base->players[0]; s.players[1] = base->players[1]; for (int i = 0; i < 4; i++) s.portals[i] = base->portals[i]; }
    uint8_t pm = r.u8();
    for (int i = 0; i < 2; i++) if (pm & (1u << i)) rPlayer(r, s.players[i]);
    uint8_t qm = r.u8();
    for (int i = 0; i < 4; i++) if (qm & (1u << i)) rPortal(r, s.portals[i]);
    if (!r.ok) return false;
    if (!rList(r, base ? &base->objs : nullptr, s.objs, rObj)) return false;
    if (!rList(r, base ? &base->movers : nullptr, s.movers, rMover)) return false;
    s.id = out.id; s.tick = out.tick;
    out = std::move(s);
    return true;
}

} // namespace rf::net
