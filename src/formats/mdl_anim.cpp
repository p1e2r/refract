// Source model skeletal animation: sequences, animation descs, RLE animation values, .ani blocks, includes.
// Clean-room implementation written from format knowledge (MIT). Every read is bounds-checked.
#include "formats/mdl_anim.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace rf {

// ------------------------------------------------------------------ math
Quat quatNormalize(Quat q) {
    float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l < 1e-12f) return {};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}
Quat quatMul(Quat a, Quat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Quat quatBlend(Quat a, Quat b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w; }
    float s = 1.f - t;
    return quatNormalize({a.x * s + b.x * t, a.y * s + b.y * t, a.z * s + b.z * t, a.w * s + b.w * t});
}
Quat quatFromEuler(Vec3 e) {
    float sr = std::sin(e.x * 0.5f), cr = std::cos(e.x * 0.5f);
    float sp = std::sin(e.y * 0.5f), cp = std::cos(e.y * 0.5f);
    float sy = std::sin(e.z * 0.5f), cy = std::cos(e.z * 0.5f);
    // q = qz(yaw) * qy(pitch) * qx(roll)
    return {sr * cp * cy - cr * sp * sy,
            cr * sp * cy + sr * cp * sy,
            cr * cp * sy - sr * sp * cy,
            cr * cp * cy + sr * sp * sy};
}
Quat quatFromAxisAngle(Vec3 a, float r) {
    a = normalize(a);
    float s = std::sin(r * 0.5f);
    return {a.x * s, a.y * s, a.z * s, std::cos(r * 0.5f)};
}

Mat34 Mat34::fromQuatPos(Quat q, Vec3 p) {
    Mat34 r;
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z, wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    r.m[0][0] = 1 - 2 * (yy + zz); r.m[0][1] = 2 * (xy - wz);     r.m[0][2] = 2 * (xz + wy);     r.m[0][3] = p.x;
    r.m[1][0] = 2 * (xy + wz);     r.m[1][1] = 1 - 2 * (xx + zz); r.m[1][2] = 2 * (yz - wx);     r.m[1][3] = p.y;
    r.m[2][0] = 2 * (xz - wy);     r.m[2][1] = 2 * (yz + wx);     r.m[2][2] = 1 - 2 * (xx + yy); r.m[2][3] = p.z;
    return r;
}
Mat34 Mat34::fromArray(const float a[12]) {
    Mat34 r;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) r.m[i][j] = a[i * 4 + j];
    return r;
}
Mat34 Mat34::operator*(const Mat34& b) const {
    Mat34 r;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) {
            float s = m[i][0] * b.m[0][j] + m[i][1] * b.m[1][j] + m[i][2] * b.m[2][j];
            if (j == 3) s += m[i][3];
            r.m[i][j] = s;
        }
    }
    return r;
}
Vec3 Mat34::point(Vec3 v) const {
    return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3],
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3],
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3]};
}
Vec3 Mat34::dir(Vec3 v) const {
    return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

// ------------------------------------------------------------------ packed values
float halfToFloat(uint16_t h) {
    uint32_t sign = (h >> 15) & 1, ex = (h >> 10) & 0x1f, man = h & 0x3ff;
    float v;
    if (ex == 0) v = std::ldexp(float(man), -24);
    else if (ex == 31) v = man ? NAN : INFINITY;
    else v = std::ldexp(float(man | 0x400), int(ex) - 25);
    return sign ? -v : v;
}
static Quat finishQuat(float x, float y, float z, bool wneg) {
    float w2 = 1.f - x * x - y * y - z * z;
    float w = w2 > 0 ? std::sqrt(w2) : 0.f;
    return {x, y, z, wneg ? -w : w};
}
Quat decodeQuat48(const uint8_t* p) {
    uint16_t a = uint16_t(p[0] | (p[1] << 8)), b = uint16_t(p[2] | (p[3] << 8)), c = uint16_t(p[4] | (p[5] << 8));
    float x = (int(a) - 32768) / 32768.f;
    float y = (int(b) - 32768) / 32768.f;
    float z = (int(c & 0x7fff) - 16384) / 16384.f;
    return finishQuat(x, y, z, (c >> 15) != 0);
}
Quat decodeQuat64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= uint64_t(p[i]) << (8 * i);
    auto f = [](uint64_t bits) { return (double(bits) - 1048576.0) / 1048576.5; };
    float x = float(f(v & 0x1fffff)), y = float(f((v >> 21) & 0x1fffff)), z = float(f((v >> 42) & 0x1fffff));
    return finishQuat(x, y, z, (v >> 63) != 0);
}
Vec3 decodeVector48(const uint8_t* p) {
    return {halfToFloat(uint16_t(p[0] | (p[1] << 8))), halfToFloat(uint16_t(p[2] | (p[3] << 8))),
            halfToFloat(uint16_t(p[4] | (p[5] << 8)))};
}

namespace {

struct R {
    const uint8_t* d = nullptr;
    size_t n = 0;
    bool range(int64_t off, int64_t count, int64_t stride) const {
        if (!d || off < 0 || count < 0 || stride < 0) return false;
        if (count != 0 && stride != 0 && count > (int64_t(1) << 40) / stride) return false;
        return uint64_t(off) <= n && uint64_t(count) * uint64_t(stride) <= n - uint64_t(off);
    }
    template <class T> T get(int64_t off, bool& ok) const {
        T v{};
        if (!range(off, 1, sizeof(T))) { ok = false; return v; }
        std::memcpy(&v, d + off, sizeof(T));
        return v;
    }
    int32_t i32(int64_t o, bool& ok) const { return get<int32_t>(o, ok); }
    float f32(int64_t o, bool& ok) const { return get<float>(o, ok); }
    int16_t s16(int64_t o, bool& ok) const { return get<int16_t>(o, ok); }
    uint8_t u8(int64_t o, bool& ok) const { return get<uint8_t>(o, ok); }
    Vec3 vec3(int64_t o, bool& ok) const { return {f32(o, ok), f32(o + 4, ok), f32(o + 8, ok)}; }
    bool cstr(int64_t off, std::string& s) const {
        if (!d || off < 0 || uint64_t(off) >= n) return false;
        size_t i = size_t(off);
        while (i < n && d[i]) i++;
        if (i >= n) return false;
        s.assign(reinterpret_cast<const char*>(d + off), i - size_t(off));
        return true;
    }
    const uint8_t* ptr(int64_t off, int64_t len) const { return range(off, 1, len) ? d + off : nullptr; }
};
R rd(const std::shared_ptr<const Bytes>& b) { return b ? R{b->data(), b->size()} : R{}; }

std::string lowerStr(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

constexpr int kSeqSize = 212, kAnimDescSize = 100, kBoneSize = 216, kPoseParamSize = 20, kEventSize = 80;
constexpr int kMaxFrames = 1 << 20;

// RLE animation values (mstudioanimvalue_t runs: {u8 valid, u8 total} then `valid` shorts; frames past `valid`
// inside a run repeat the last stored value). Reads the channel at frame k and k+1.
bool animValue2(const R& r, int64_t p, int k, float& v1, float& v2) {
    bool ok = true;
    for (int guard = 0; guard < 65536; guard++) {
        int valid = r.u8(p, ok), total = r.u8(p + 1, ok);
        if (!ok || total == 0) return false;
        if (k < total) {
            auto val = [&](int i) { return float(r.s16(p + 2 + 2 * int64_t(i), ok)); };
            if (valid == 0) { v1 = v2 = 0; return ok; }
            v1 = val(std::min(k, valid - 1));
            if (k + 1 < valid) v2 = val(k + 1);
            else if (k + 1 < total) v2 = val(valid - 1);
            else {
                int64_t q = p + 2 * (int64_t(valid) + 1);
                int nvalid = r.u8(q, ok), ntotal = r.u8(q + 1, ok);
                bool ok2 = true;
                float nv = float(r.s16(q + 2, ok2));
                v2 = (ok && ok2 && ntotal > 0 && nvalid > 0) ? nv : v1;
                ok = true;
            }
            return ok;
        }
        k -= total;
        p += 2 * (int64_t(valid) + 1);
    }
    return false;
}

// mstudioanim_valueptr_t: 3 shorts, offsets from the valueptr itself (0 = channel is constant 0)
void channels3(const R& r, int64_t vp, int k, Vec3& a, Vec3& b) {
    bool ok = true;
    for (int c = 0; c < 3; c++) {
        int16_t off = r.s16(vp + 2 * c, ok);
        float v1 = 0, v2 = 0;
        if (ok && off > 0) animValue2(r, vp + off, k, v1, v2);
        a[c] = v1; b[c] = v2;
    }
}

struct DataLoc { R file; int64_t off = -1; int localFrame = 0; };

// Locate the per-bone records for `frame` (integer) of an animation desc.
bool locate(const MdlAnimFile& f, const MdlAnimDesc& a, int frame, DataLoc& out) {
    R m = rd(f.mdl);
    int block = a.animBlock;
    int64_t index = a.animIndex;
    out.localFrame = frame;
    if (a.sectionFrames > 0) {
        int sec;
        if (a.numFrames > a.sectionFrames && frame == a.numFrames - 1) { sec = (a.numFrames - 1) / a.sectionFrames + 1; out.localFrame = 0; }
        else { sec = frame / a.sectionFrames; out.localFrame = frame - sec * a.sectionFrames; }
        bool ok = true;
        int64_t e = a.sectionTable + int64_t(sec) * 8;
        block = m.i32(e, ok); index = m.i32(e + 4, ok);
        if (!ok) return false;
    }
    if (block < 0) return false;
    if (block == 0) { out.file = m; out.off = a.descOffset + index; }
    else {
        if (!f.ani || block >= (int)f.aniBlocks.size()) return false;
        out.file = rd(f.ani);
        out.off = f.aniBlocks[size_t(block)].first + index;
        if (index < 0 || f.aniBlocks[size_t(block)].first <= 0) return false;
    }
    return out.file.range(out.off, 1, 4);
}

void poseDefaults(const MdlAnimFile& f, bool delta, MdlPose& out) {
    for (size_t i = 0; i < f.bones.size(); i++) {
        int mb = i < f.boneMap.size() ? f.boneMap[i] : -1;
        if (mb < 0 || size_t(mb) >= out.pos.size()) continue;
        if (delta) { out.pos[mb] = {}; out.q[mb] = {}; }
        else {
            const MdlBone& b = f.bones[i];
            out.pos[mb] = b.pos;
            out.q[mb] = quatNormalize({b.quat[0], b.quat[1], b.quat[2], b.quat[3]});
        }
    }
}

// Frame-major encoding (kMdlFrameAnim). Layout assumed: header {i32 constantsOffset, i32 frameOffset,
// i32 frameLength, i32 unused[3]} then one flag byte per bone; constants (per flagged bone: Quaternion48 rot
// then Vector48 pos) at +constantsOffset; frame i at +frameOffset + i*frameLength (per bone: Quaternion48 rot,
// Vector48 pos or a full float Vector). Unverified against real files.
bool poseFrameAnim(const MdlAnimFile& f, const MdlAnimDesc& a, const DataLoc& L, float s, MdlPose& out) {
    const R& r = L.file;
    bool ok = true;
    int64_t base = L.off;
    int32_t cOff = r.i32(base, ok), fOff = r.i32(base + 4, ok), fLen = r.i32(base + 8, ok);
    int nb = (int)f.bones.size();
    if (!ok || fLen < 0 || !r.range(base + 24, nb, 1)) return false;
    int k = L.localFrame;
    int k2 = s > 0 ? k + 1 : k;
    int64_t c = base + cOff, fr1 = base + fOff + int64_t(k) * fLen, fr2 = base + fOff + int64_t(k2) * fLen;
    for (int b = 0; b < nb; b++) {
        uint8_t fl = r.u8(base + 24 + b, ok);
        int mb = f.boneMap[b];
        Quat q = mb >= 0 ? out.q[mb] : Quat{}; Vec3 p = mb >= 0 ? out.pos[mb] : Vec3{};
        if (fl & 0x02) { if (auto* d = r.ptr(c, 6)) q = decodeQuat48(d); c += 6; }
        if (fl & 0x01) { if (auto* d = r.ptr(c, 6)) p = decodeVector48(d); c += 6; }
        if (fl & 0x08) {
            auto* d1 = r.ptr(fr1, 6); auto* d2 = r.ptr(fr2, 6);
            if (d1 && d2) q = quatBlend(decodeQuat48(d1), decodeQuat48(d2), s);
            fr1 += 6; fr2 += 6;
        }
        if (fl & 0x04) {
            auto* d1 = r.ptr(fr1, 6); auto* d2 = r.ptr(fr2, 6);
            if (d1 && d2) p = lerp(decodeVector48(d1), decodeVector48(d2), s);
            fr1 += 6; fr2 += 6;
        } else if (fl & 0x10) {
            bool ok1 = true;
            Vec3 p1 = r.vec3(fr1, ok1), p2 = r.vec3(fr2, ok1);
            if (ok1) p = lerp(p1, p2, s);
            fr1 += 12; fr2 += 12;
        }
        if (mb >= 0) { out.q[mb] = q; out.pos[mb] = p; }
    }
    return true;
}

} // namespace

// ------------------------------------------------------------------ set queries
int MdlAnimSet::findSequence(const std::string& name) const {
    std::string n = lowerStr(name);
    for (size_t i = 0; i < sequences.size(); i++) if (lowerStr(sequences[i].label) == n) return int(i);
    for (size_t i = 0; i < sequences.size(); i++) if (!sequences[i].activity.empty() && lowerStr(sequences[i].activity) == n) return int(i);
    return -1;
}
int MdlAnimSet::findSequenceContaining(const std::string& sub) const {
    std::string n = lowerStr(sub);
    for (size_t i = 0; i < sequences.size(); i++) if (lowerStr(sequences[i].label).find(n) != std::string::npos) return int(i);
    return -1;
}
bool MdlAnimSet::hasMotion() const {
    for (auto& f : files) for (auto& a : f.anims) if (a.numFrames > 1 && !(a.flags & kMdlAllZeros)) return true;
    return false;
}

std::string mdlAnimBlockName(const Bytes& mdl) {
    R m{mdl.data(), mdl.size()};
    bool ok = true;
    int32_t nameIdx = m.i32(348, ok), numBlocks = m.i32(352, ok);
    std::string s;
    if (!ok || numBlocks <= 0 || nameIdx <= 0 || !m.cstr(nameIdx, s)) return "";
    return normalizePath(s);
}

// ------------------------------------------------------------------ parsing
bool parseMdlAnimFile(std::shared_ptr<const Bytes> mdlB, std::shared_ptr<const Bytes> aniB, MdlAnimSet& set, std::string& err) {
    MdlAnimFile f;
    f.mdl = mdlB; f.ani = aniB;
    R m = rd(mdlB);
    bool ok = true;
    if (m.n < 408 || std::memcmp(m.d, "IDST", 4) != 0) { err = "anim: not an mdl"; return false; }
    int32_t version = m.i32(4, ok);
    int32_t numBones = m.i32(156, ok), boneIdx = m.i32(160, ok);
    int32_t numAnim = m.i32(180, ok), animIdx = m.i32(184, ok);
    int32_t numSeq = m.i32(188, ok), seqIdx = m.i32(192, ok);
    int32_t numPP = m.i32(300, ok), ppIdx = m.i32(304, ok);
    int32_t numBlocks = m.i32(352, ok), blockIdx = m.i32(356, ok);
    if (!ok || version < 44 || version > 49) { err = "anim: bad header"; return false; }

    if (numBones < 0 || numBones > 4096 || !m.range(boneIdx, numBones, kBoneSize)) { err = "anim: bad bone table"; return false; }
    for (int i = 0; i < numBones; i++) {
        int64_t b = int64_t(boneIdx) + int64_t(i) * kBoneSize;
        MdlBone bone;
        m.cstr(b + m.i32(b, ok), bone.name);
        bone.parent = m.i32(b + 4, ok);
        if (bone.parent < -1 || bone.parent >= numBones) bone.parent = -1;
        bone.pos = m.vec3(b + 32, ok);
        for (int k = 0; k < 4; k++) bone.quat[k] = m.f32(b + 44 + k * 4, ok);
        bone.rot = m.vec3(b + 60, ok);
        bone.posScale = m.vec3(b + 72, ok);
        bone.rotScale = m.vec3(b + 84, ok);
        for (int k = 0; k < 12; k++) bone.poseToBone[k] = m.f32(b + 96 + k * 4, ok);
        bone.flags = uint32_t(m.i32(b + 160, ok));
        f.bones.push_back(std::move(bone));
    }
    if (!ok) { err = "anim: truncated bones"; return false; }

    // external animation blocks
    if (numBlocks > 0 && numBlocks < 65536 && m.range(blockIdx, numBlocks, 8)) {
        for (int i = 0; i < numBlocks; i++) f.aniBlocks.push_back({m.i32(int64_t(blockIdx) + i * 8, ok), m.i32(int64_t(blockIdx) + i * 8 + 4, ok)});
    }

    // pose parameters (merged into the set by name)
    std::vector<int> ppMap;
    if (numPP > 0 && numPP < 1024 && m.range(ppIdx, numPP, kPoseParamSize)) {
        for (int i = 0; i < numPP; i++) {
            int64_t p = int64_t(ppIdx) + int64_t(i) * kPoseParamSize;
            MdlPoseParam pp;
            m.cstr(p + m.i32(p, ok), pp.name);
            pp.flags = uint32_t(m.i32(p + 4, ok));
            pp.start = m.f32(p + 8, ok); pp.end = m.f32(p + 12, ok); pp.loop = m.f32(p + 16, ok);
            int found = -1;
            for (size_t k = 0; k < set.poseParams.size(); k++) if (lowerStr(set.poseParams[k].name) == lowerStr(pp.name)) found = int(k);
            if (found < 0) { found = (int)set.poseParams.size(); set.poseParams.push_back(pp); }
            ppMap.push_back(found);
        }
    }

    // animation descs
    if (numAnim < 0 || numAnim > 65536 || !m.range(animIdx, numAnim, kAnimDescSize)) { err = "anim: bad animdesc table"; return false; }
    for (int i = 0; i < numAnim; i++) {
        int64_t a = int64_t(animIdx) + int64_t(i) * kAnimDescSize;
        MdlAnimDesc d;
        d.descOffset = a;
        m.cstr(a + m.i32(a + 4, ok), d.name);
        d.fps = m.f32(a + 8, ok);
        d.flags = uint32_t(m.i32(a + 12, ok));
        d.numFrames = m.i32(a + 16, ok);
        d.animBlock = m.i32(a + 52, ok);
        d.animIndex = m.i32(a + 56, ok);
        int32_t sectionIdx = m.i32(a + 80, ok), sectionFrames = m.i32(a + 84, ok);
        if (!ok) { err = "anim: truncated animdesc"; return false; }
        if (!(d.fps > 0.f) || d.fps > 1000.f) d.fps = 30.f;
        d.numFrames = std::clamp(d.numFrames, 1, kMaxFrames);
        if (sectionFrames > 0 && sectionIdx != 0) {
            int nsec = d.numFrames / sectionFrames + 2;
            if (m.range(a + sectionIdx, nsec, 8)) { d.sectionFrames = sectionFrames; d.sectionTable = a + sectionIdx; }
            else set.warnings.push_back("anim " + d.name + ": section table out of range");
        }
        f.anims.push_back(std::move(d));
    }

    // sequences
    int fileIndex = (int)set.files.size();
    if (numSeq < 0 || numSeq > 65536 || !m.range(seqIdx, numSeq, kSeqSize)) { err = "anim: bad sequence table"; return false; }
    std::vector<MdlSequence> seqs;
    for (int i = 0; i < numSeq; i++) {
        int64_t s = int64_t(seqIdx) + int64_t(i) * kSeqSize;
        MdlSequence q;
        q.file = fileIndex;
        m.cstr(s + m.i32(s + 4, ok), q.label);
        int32_t actName = m.i32(s + 8, ok);
        if (actName != 0) m.cstr(s + actName, q.activity);
        q.flags = uint32_t(m.i32(s + 12, ok));
        q.activityWeight = m.i32(s + 20, ok);
        int32_t numEvents = m.i32(s + 24, ok), eventIdx = m.i32(s + 28, ok);
        int32_t animIndexIdx = m.i32(s + 60, ok);
        q.groupSize[0] = std::max(1, m.i32(s + 68, ok)); q.groupSize[1] = std::max(1, m.i32(s + 72, ok));
        for (int k = 0; k < 2; k++) {
            int32_t pi = m.i32(s + 76 + 4 * k, ok);
            q.param[k] = (pi >= 0 && pi < (int)ppMap.size()) ? ppMap[size_t(pi)] : -1;
            q.paramStart[k] = m.f32(s + 84 + 4 * k, ok);
            q.paramEnd[k] = m.f32(s + 92 + 4 * k, ok);
        }
        q.fadeIn = m.f32(s + 104, ok); q.fadeOut = m.f32(s + 108, ok);
        int32_t weightIdx = m.i32(s + 156, ok);
        if (!ok) { err = "anim: truncated sequence"; return false; }
        int64_t cells = int64_t(q.groupSize[0]) * q.groupSize[1];
        if (cells > 4096 || !m.range(s + animIndexIdx, cells, 2)) { set.warnings.push_back("seq " + q.label + ": bad blend table"); continue; }
        bool bad = false;
        for (int64_t c = 0; c < cells; c++) {
            int v = m.s16(s + animIndexIdx + 2 * c, ok);
            if (v < 0 || v >= numAnim) bad = true;
            q.anims.push_back(std::clamp(v, 0, std::max(0, numAnim - 1)));
        }
        if (bad || numAnim == 0) { set.warnings.push_back("seq " + q.label + ": bad animation index"); continue; }
        if (weightIdx != 0 && m.range(s + weightIdx, numBones, 4)) {
            bool allOne = true;
            std::vector<float> w((size_t)numBones);
            for (int b = 0; b < numBones; b++) { w[size_t(b)] = m.f32(s + weightIdx + 4 * b, ok); if (w[size_t(b)] != 1.f) allOne = false; }
            if (!allOne) q.boneWeights = std::move(w);   // file bone order; remapped below
        }
        if (numEvents > 0 && numEvents < 1024 && m.range(s + eventIdx, numEvents, kEventSize)) {
            for (int e = 0; e < numEvents; e++) {
                int64_t ev = s + eventIdx + int64_t(e) * kEventSize;
                MdlEvent me;
                me.cycle = m.f32(ev, ok); me.event = m.i32(ev + 4, ok); me.type = m.i32(ev + 8, ok);
                char opt[65] = {0};
                if (m.range(ev + 12, 64, 1)) std::memcpy(opt, m.d + ev + 12, 64);
                me.options = opt;
                int32_t nm = m.i32(ev + 76, ok);
                if (nm != 0) m.cstr(ev + nm, me.name);
                q.events.push_back(std::move(me));
            }
        }
        const MdlAnimDesc& a0 = f.anims[size_t(q.anims[0])];
        q.numFrames = a0.numFrames; q.fps = a0.fps;
        seqs.push_back(std::move(q));
    }
    if (!ok) { err = "anim: truncated"; return false; }

    // bone map: file bones -> model bones (identity for the model itself, by name for includes)
    if (set.files.empty()) {
        for (int i = 0; i < numBones; i++) f.boneMap.push_back(i);
    } else {
        const auto& mb = set.files[0].bones;
        for (auto& b : f.bones) {
            int found = -1;
            for (size_t k = 0; k < mb.size() && found < 0; k++) if (lowerStr(mb[k].name) == lowerStr(b.name)) found = int(k);
            f.boneMap.push_back(found);
        }
    }
    size_t modelBones = set.files.empty() ? f.bones.size() : set.files[0].bones.size();
    for (auto& q : seqs) {
        if (!q.boneWeights.empty()) {
            std::vector<float> w(modelBones, 0.f);
            for (size_t b = 0; b < q.boneWeights.size(); b++) if (f.boneMap[b] >= 0) w[size_t(f.boneMap[b])] = q.boneWeights[b];
            q.boneWeights = std::move(w);
        }
        bool dup = false;
        if (fileIndex > 0) for (auto& e : set.sequences) if (lowerStr(e.label) == lowerStr(q.label)) dup = true;
        if (!dup) set.sequences.push_back(std::move(q));
    }
    set.files.push_back(std::move(f));
    return true;
}

std::shared_ptr<MdlAnimSet> loadMdlAnimations(Vfs& vfs, const std::string& base, std::shared_ptr<const Bytes> mdl) {
    auto set = std::make_shared<MdlAnimSet>();
    std::vector<std::string> seen;
    // (path, bytes) queue: the model itself, then its include models (breadth first)
    struct Item { std::string base; std::shared_ptr<const Bytes> bytes; };
    std::vector<Item> queue{{base, mdl}};
    for (size_t qi = 0; qi < queue.size() && qi < 32; qi++) {
        Item it = queue[qi];
        if (!it.bytes) {
            auto b = vfs.read(it.base + ".mdl");
            if (!b) { set->warnings.push_back("include model missing: " + it.base + ".mdl"); continue; }
            it.bytes = std::make_shared<const Bytes>(std::move(*b));
        }
        std::shared_ptr<const Bytes> ani;
        std::string aniName = mdlAnimBlockName(*it.bytes);
        if (!aniName.empty()) {
            auto a = vfs.read(aniName);
            if (!a) a = vfs.read(it.base + ".ani");
            if (a) ani = std::make_shared<const Bytes>(std::move(*a));
            else set->warnings.push_back("animation blocks missing: " + aniName);
        }
        std::string err;
        if (!parseMdlAnimFile(it.bytes, ani, *set, err)) {
            set->warnings.push_back(it.base + ": " + err);
            if (qi == 0) return nullptr;
            continue;
        }
        set->files.back().path = it.base + ".mdl";
        seen.push_back(it.base);
        // $includemodel list: header 336 numincludemodels, 340 includemodelindex; {i32 label, i32 name} rel. to entry
        R m = rd(it.bytes);
        bool ok = true;
        int32_t numInc = m.i32(336, ok), incIdx = m.i32(340, ok);
        if (ok && numInc > 0 && numInc < 64 && m.range(incIdx, numInc, 8)) {
            for (int i = 0; i < numInc; i++) {
                int64_t e = int64_t(incIdx) + i * 8;
                std::string nm;
                if (!m.cstr(e + m.i32(e + 4, ok), nm) || nm.empty()) continue;
                nm = normalizePath(nm);
                if (nm.size() > 4 && nm.compare(nm.size() - 4, 4, ".mdl") == 0) nm.resize(nm.size() - 4);
                if (std::find(seen.begin(), seen.end(), nm) != seen.end()) continue;
                bool queued = false;
                for (auto& q : queue) if (q.base == nm) queued = true;
                if (!queued) queue.push_back({nm, nullptr});
            }
        }
    }
    for (auto& w : set->warnings) RF_LOG("model %s: %s", base.c_str(), w.c_str());
    return set;
}

// ------------------------------------------------------------------ evaluation
void poseBind(const MdlAnimSet& set, MdlPose& out) {
    const auto& bones = set.bones();
    out.pos.resize(bones.size()); out.q.resize(bones.size());
    for (size_t i = 0; i < bones.size(); i++) {
        out.pos[i] = bones[i].pos;
        out.q[i] = quatNormalize({bones[i].quat[0], bones[i].quat[1], bones[i].quat[2], bones[i].quat[3]});
    }
}

bool poseAnim(const MdlAnimSet& set, int fileIdx, int animIdx, float frame, MdlPose& out) {
    if (fileIdx < 0 || fileIdx >= (int)set.files.size()) return false;
    const MdlAnimFile& f = set.files[size_t(fileIdx)];
    if (animIdx < 0 || animIdx >= (int)f.anims.size()) return false;
    const MdlAnimDesc& a = f.anims[size_t(animIdx)];
    bool delta = (a.flags & kMdlDelta) != 0;
    if (a.flags & kMdlAllZeros) { poseDefaults(f, delta, out); return true; }
    float maxF = float(a.numFrames - 1);
    if (!(frame >= 0)) frame = 0;
    if (frame > maxF) frame = maxF;
    int i = int(std::floor(frame));
    float s = frame - float(i);
    if (i >= a.numFrames - 1) { i = a.numFrames - 1; s = 0; }
    DataLoc L;
    if (!locate(f, a, i, L)) return false;
    if (a.flags & kMdlFrameAnim) {
        MdlPose tmp = out;
        poseDefaults(f, delta, tmp);
        if (!poseFrameAnim(f, a, L, s, tmp)) return false;
        out = std::move(tmp);
        return true;
    }
    const R& r = L.file;
    int k = L.localFrame;
    MdlPose tmp = out;
    poseDefaults(f, delta, tmp);
    int64_t p = L.off;
    bool ok = true;
    for (int guard = 0; guard < 4096; guard++) {
        int bone = r.u8(p, ok), flags = r.u8(p + 1, ok);
        int16_t next = r.s16(p + 2, ok);
        if (!ok) return false;
        if (bone < (int)f.bones.size()) {
            const MdlBone& b = f.bones[size_t(bone)];
            bool bdelta = (flags & 0x10) != 0;
            int mb = f.boneMap[size_t(bone)];
            int64_t data = p + 4;
            Quat q = mb >= 0 ? tmp.q[mb] : Quat{};
            Vec3 pos = mb >= 0 ? tmp.pos[mb] : Vec3{};
            int rotSize = 0;
            if (flags & 0x02) { if (auto* d = r.ptr(data, 6)) q = decodeQuat48(d); rotSize = 6; }
            else if (flags & 0x20) { if (auto* d = r.ptr(data, 8)) q = decodeQuat64(d); rotSize = 8; }
            else if (flags & 0x08) {
                Vec3 e1, e2;
                channels3(r, data, k, e1, e2);
                for (int c = 0; c < 3; c++) { e1[c] *= b.rotScale[c]; e2[c] *= b.rotScale[c]; }
                if (!bdelta) { e1 += b.rot; e2 += b.rot; }
                Quat q1 = quatFromEuler(e1);
                q = s > 0 ? quatBlend(q1, quatFromEuler(e2), s) : q1;
                rotSize = 6;
            }
            int64_t pdata = data + rotSize;
            if (flags & 0x01) { if (auto* d = r.ptr(pdata, 6)) pos = decodeVector48(d); }
            else if (flags & 0x04) {
                Vec3 p1, p2;
                channels3(r, pdata, k, p1, p2);
                for (int c = 0; c < 3; c++) { p1[c] *= b.posScale[c]; p2[c] *= b.posScale[c]; }
                if (!bdelta) { p1 += b.pos; p2 += b.pos; }
                pos = lerp(p1, p2, s);
            }
            if (mb >= 0) { tmp.q[mb] = q; tmp.pos[mb] = pos; }
        }
        if (next == 0) break;
        p += next;
    }
    out = std::move(tmp);
    return true;
}

static void blendPose(MdlPose& acc, const MdlPose& b, float t) {
    for (size_t i = 0; i < acc.pos.size() && i < b.pos.size(); i++) {
        acc.pos[i] = lerp(acc.pos[i], b.pos[i], t);
        acc.q[i] = quatBlend(acc.q[i], b.q[i], t);
    }
}

void poseSequence(const MdlAnimSet& set, int seqIdx, float cycle, MdlPose& out, const float* poseParams) {
    poseBind(set, out);
    if (seqIdx < 0 || seqIdx >= (int)set.sequences.size()) return;
    const MdlSequence& sq = set.sequences[size_t(seqIdx)];
    if (sq.anims.empty()) return;
    cycle = std::clamp(cycle, 0.f, 1.f);
    // blend grid position from pose parameters (user units, default 0)
    int idx[2] = {0, 0}; float frac[2] = {0, 0};
    for (int d = 0; d < 2; d++) {
        int g = sq.groupSize[d];
        if (g <= 1) continue;
        float v = 0;
        if (sq.param[d] >= 0 && poseParams) v = poseParams[sq.param[d]];
        float span = sq.paramEnd[d] - sq.paramStart[d];
        float t = std::fabs(span) > 1e-6f ? (v - sq.paramStart[d]) / span : 0.f;
        t = std::clamp(t, 0.f, 1.f) * float(g - 1);
        idx[d] = std::min(int(t), g - 2);
        frac[d] = t - float(idx[d]);
    }
    MdlPose acc = out, tmp;
    float accW = 0;
    for (int dy = 0; dy < 2; dy++) {
        for (int dx = 0; dx < 2; dx++) {
            float w = (dx ? frac[0] : 1.f - frac[0]) * (dy ? frac[1] : 1.f - frac[1]);
            if (w <= 1e-5f) continue;
            int x = std::min(idx[0] + dx, sq.groupSize[0] - 1), y = std::min(idx[1] + dy, sq.groupSize[1] - 1);
            int ai = sq.anims[size_t(y * sq.groupSize[0] + x)];
            const MdlAnimFile& f = set.files[size_t(sq.file)];
            if (ai < 0 || ai >= (int)f.anims.size()) continue;
            tmp = out;
            float frame = cycle * float(f.anims[size_t(ai)].numFrames - 1);
            if (!poseAnim(set, sq.file, ai, frame, tmp)) continue;
            if (accW <= 0) acc = tmp; else blendPose(acc, tmp, w / (accW + w));
            accW += w;
        }
    }
    if (accW <= 0) return;   // data unavailable: bind pose
    bool delta = (sq.flags & kMdlDelta) != 0;
    for (size_t i = 0; i < out.pos.size(); i++) {
        Vec3 p = acc.pos[i]; Quat q = acc.q[i];
        if (delta) { p = out.pos[i] + p; q = quatNormalize(quatMul(out.q[i], q)); }
        float w = sq.boneWeights.empty() ? 1.f : (i < sq.boneWeights.size() ? sq.boneWeights[i] : 0.f);
        if (w >= 1.f) { out.pos[i] = p; out.q[i] = q; }
        else if (w > 0.f) { out.pos[i] = lerp(out.pos[i], p, w); out.q[i] = quatBlend(out.q[i], q, w); }
    }
}

void boneToWorld(const std::vector<MdlBone>& bones, const MdlPose& pose, std::vector<Mat34>& world) {
    world.resize(bones.size());
    for (size_t i = 0; i < bones.size(); i++) {
        Mat34 local = i < pose.pos.size() ? Mat34::fromQuatPos(pose.q[i], pose.pos[i]) : Mat34{};
        int p = bones[i].parent;
        world[i] = (p >= 0 && size_t(p) < i) ? world[size_t(p)] * local : local;
    }
}

void skinningMatrices(const std::vector<MdlBone>& bones, const std::vector<Mat34>& world, std::vector<float>& out) {
    out.resize(bones.size() * 12);
    for (size_t i = 0; i < bones.size() && i < world.size(); i++) {
        Mat34 s = world[i] * Mat34::fromArray(bones[i].poseToBone);
        std::memcpy(&out[i * 12], s.m, 48);
    }
}

float sequenceCycleAt(const MdlSequence& s, float seconds, float rate, bool* finished) {
    float dur = s.duration();
    if (finished) *finished = false;
    if (dur <= 0) { if (finished) *finished = true; return 0.f; }
    float c = seconds * rate / dur;
    if (s.looping()) { c -= std::floor(c); return c; }
    if (c >= 1.f) { if (finished) *finished = true; return 1.f; }
    return std::max(0.f, c);
}

} // namespace rf
