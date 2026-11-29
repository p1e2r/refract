// Particle systems (.pcf DmeParticleSystemDefinition). Clean-room implementation: every operator below is
// written from its function name and parameter names as found in the files, not from Valve code.
#include "render/particles.h"
#include "core/log.h"
#include "formats/keyvalues.h"
#include "render/lights.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>

namespace rf {

static std::string lowerStr(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }

// =============================================================================================== VTF sheet
bool parseVtfSheet(const uint8_t* d, size_t size, SpriteSheet& out) {
    out = SpriteSheet{};
    auto rd32 = [&](size_t o) -> uint32_t { return (uint32_t)d[o] | ((uint32_t)d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24); };
    if (!d || size < 80 || std::memcmp(d, "VTF\0", 4) != 0) return false;
    uint32_t major = rd32(4), minor = rd32(8);
    if (major != 7 || minor < 3) return false;
    uint32_t numRes = rd32(68);
    if (numRes > 256 || 80 + (uint64_t)numRes * 8 > size) return false;
    for (uint32_t i = 0; i < numRes; i++) {
        size_t e = 80 + (size_t)i * 8;
        if (!(d[e] == 0x10 && d[e + 1] == 0 && d[e + 2] == 0)) continue;
        if (d[e + 3] & 0x2) return false;   // "no data chunk" flag: sheets always carry data
        uint64_t off = rd32(e + 4);
        if (off + 4 > size) return false;
        uint32_t len = rd32((size_t)off);
        if (off + 4 + (uint64_t)len > size) return false;
        const uint8_t* p = d + off + 4; const uint8_t* end = p + len;
        // two layouts are tried: frames directly after the sequence header, or a stored total time first
        for (int variant = 0; variant < 2; variant++) {
            SpriteSheet s;
            const uint8_t* q = p;
            auto ri = [&](int32_t& v) { if (end - q < 4) return false; std::memcpy(&v, q, 4); q += 4; return true; };
            auto rf_ = [&](float& v) { if (end - q < 4) return false; std::memcpy(&v, q, 4); q += 4; return std::isfinite(v); };
            int32_t ver, nseq;
            if (!ri(ver) || !ri(nseq) || ver < 0 || ver > 1 || nseq < 0 || nseq > 1024) return false;
            s.samples = ver == 0 ? 1 : 4;
            bool ok = true;
            for (int32_t k = 0; k < nseq && ok; k++) {
                int32_t num, clamp, nframes; float total = 0;
                if (!ri(num) || !ri(clamp) || !ri(nframes) || num < 0 || num > 1023 || nframes < 0 ||
                    (size_t)nframes > (size_t)(end - q) / 4) { ok = false; break; }
                if (variant == 1 && !rf_(total)) { ok = false; break; }
                if ((size_t)num >= s.seqs.size()) s.seqs.resize((size_t)num + 1);
                SpriteSheet::Sequence& sq = s.seqs[(size_t)num];
                sq.clamp = clamp != 0; sq.frames.clear(); sq.total = 0;
                for (int32_t f = 0; f < nframes && ok; f++) {
                    SpriteSheet::Frame fr;
                    if (!rf_(fr.duration)) { ok = false; break; }
                    for (int smp = 0; smp < s.samples && ok; smp++)
                        for (int c = 0; c < 4; c++) if (!rf_(fr.rect[smp][c])) { ok = false; break; }
                    sq.total += std::max(fr.duration, 0.f);
                    sq.frames.push_back(fr);
                }
            }
            if (ok && q == end) { out = std::move(s); return !out.seqs.empty(); }
        }
        return false;
    }
    return false;
}

// =============================================================================================== definitions
enum class Fn : uint8_t {
    Unknown,
    EmitContinuously, EmitInstantaneously, EmitNoise,
    PosSphere, PosBox, PosOffset, PosRing, PosFromParent, Lifetime, ColorRandom, RadiusRandom, AlphaRandom, RotRandom,
    RotSpeedRandom, SeqRandom, VelRandom, VelNoise, RemapInitScalar, TrailLenRandom,
    MoveBasic, FadeInRandom, FadeOutRandom, FadeInSimple, FadeOutSimple, FadeAndDecay, RadiusScale, ColorFade,
    RotBasic, SpinRoll, LifespanDecay, MinVelDecay, OscScalar, OscVector, CullPlane, LockToCP, SetCPPositions,
    RenderSprites, RenderTrail, RenderRope, RenderScreenVelRotate,
};

static Fn lookupFn(const std::string& nameIn) {
    static const std::unordered_map<std::string, Fn> M = {
        {"emit_continuously", Fn::EmitContinuously}, {"emit_instantaneously", Fn::EmitInstantaneously},
        {"emit noise", Fn::EmitNoise}, {"emit_noise", Fn::EmitNoise},
        {"position within sphere random", Fn::PosSphere}, {"position within box random", Fn::PosBox},
        {"position modify offset random", Fn::PosOffset}, {"position along ring", Fn::PosRing},
        {"position from parent particles", Fn::PosFromParent},
        {"lifetime random", Fn::Lifetime}, {"color random", Fn::ColorRandom}, {"radius random", Fn::RadiusRandom},
        {"alpha random", Fn::AlphaRandom}, {"rotation random", Fn::RotRandom}, {"rotation speed random", Fn::RotSpeedRandom},
        {"sequence random", Fn::SeqRandom}, {"velocity random", Fn::VelRandom}, {"velocity noise", Fn::VelNoise},
        {"initial velocity noise", Fn::VelNoise}, {"remap initial scalar", Fn::RemapInitScalar},
        {"trail length random", Fn::TrailLenRandom},
        {"movement basic", Fn::MoveBasic}, {"alpha fade in random", Fn::FadeInRandom}, {"alpha fade out random", Fn::FadeOutRandom},
        {"alpha fade in simple", Fn::FadeInSimple}, {"alpha fade out simple", Fn::FadeOutSimple},
        {"alpha fade and decay", Fn::FadeAndDecay}, {"radius scale", Fn::RadiusScale}, {"color fade", Fn::ColorFade},
        {"rotation basic", Fn::RotBasic}, {"rotation spin roll", Fn::SpinRoll}, {"lifespan decay", Fn::LifespanDecay},
        {"lifespan minimum velocity decay", Fn::MinVelDecay}, {"oscillate scalar", Fn::OscScalar},
        {"oscillate vector", Fn::OscVector}, {"cull when crossing plane", Fn::CullPlane},
        {"movement lock to control point", Fn::LockToCP}, {"set control point positions", Fn::SetCPPositions},
        {"render_animated_sprites", Fn::RenderSprites}, {"render_sprite_trail", Fn::RenderTrail},
        {"render_rope", Fn::RenderRope}, {"render_screen_velocity_rotate", Fn::RenderScreenVelRotate},
    };
    auto it = M.find(lowerStr(nameIn));
    return it == M.end() ? Fn::Unknown : it->second;
}

// Particle field ids as used by "field" parameters in the files.
enum Field { F_POS = 0, F_LIFE = 1, F_PREV = 2, F_RADIUS = 3, F_ROLL = 4, F_ROLLSPEED = 5, F_COLOR = 6, F_ALPHA = 7,
             F_CREATION = 8, F_SEQ = 9, F_TRAIL = 10, F_ID = 11, F_YAW = 12, F_SEQ1 = 13, F_ALPHA2 = 16, F_SVEC = 17,
             F_SCALAR = 18, F_NORMAL = 21 };

struct Op {
    Fn fn = Fn::Unknown;
    float f[16] = {};
    Vec3 v[8];
    int i[8] = {};
    uint32_t salt = 0;
};

struct ParticleManager::Def {
    std::string name;
    std::shared_ptr<dmx::Document> doc;
    const dmx::Element* el = nullptr;
    bool compiled = false, ready = false;
    // compiled
    int maxParticles = 1000, initialParticles = 0;
    Vec3 color{1, 1, 1}; float alpha = 1, radius = 5, rotation = 0, rotationSpeed = 0; int sequence = 0, sequence1 = 0;
    bool sort = true; float maxDrawDist = 100000;
    std::vector<Op> emitters, initializers, operators, renderers;
    struct Child { Def* def; float delay; bool endCap; };
    std::vector<Child> children;
    std::string materialName;
    Material* mat = nullptr;
    std::shared_ptr<SpriteSheet> sheet;
    bool additive = false, blendFrames = true, translucent = true;
    float overbright = 1, addSelf = 0;
};

struct CP { Vec3 pos, f{1, 0, 0}, l{0, 1, 0}, u{0, 0, 1}; bool set = false; };

struct Particle {
    Vec3 pos, prev, vel;
    float life = 1, age = 0;
    float radius = 5, radius0 = 5, roll = 0, rollSpeed = 0, alpha = 1, alpha0 = 1, alpha2 = 1;
    Vec3 color{1, 1, 1}, color0{1, 1, 1};
    float seq = 0, seq1 = 0, trail = 0.1f, yaw = 0, scalar = 0, creation = 0;
    Vec3 svec, normal{0, 0, 1};
    uint32_t id = 0;
    bool dead = false;
};

struct ParticleManager::Instance {
    Def* def = nullptr;
    ParticleManager::Handle handle = 0;
    Instance* parent = nullptr;
    std::vector<Instance*> children;
    struct Pending { Def* def; float delay; };
    std::vector<Pending> pendingChildren;
    CP cps[64];
    Vec3 cpPrev[64];
    std::vector<Particle> ps;
    std::vector<float> emitAccum;     // per emitter
    std::vector<uint8_t> emitDone;    // per emitter
    float time = 0, delay = 0;
    bool emitting = true, started = false;
    uint32_t rng = 1, nextId = 1;
    float rand() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng >> 8) * (1.f / 16777216.f); }
    float range(float a, float b, float e = 1) { float r = rand(); if (e != 1) r = std::pow(r, e); return a + (b - a) * r; }
    const CP& cp(int i) const { return (i >= 0 && i < 64 && cps[i].set) ? cps[i] : cps[0]; }
};

static float hashRand(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (h >> 8) * (1.f / 16777216.f);
}

// Smooth value noise in [0,1] (own simple lattice noise).
static float lattice(int x, int y, int z) { return hashRand((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u, (uint32_t)z * 83492791u); }
static float noise3(Vec3 p) {
    int x0 = (int)std::floor(p.x), y0 = (int)std::floor(p.y), z0 = (int)std::floor(p.z);
    float fx = p.x - x0, fy = p.y - y0, fz = p.z - z0;
    auto s = [](float t) { return t * t * (3 - 2 * t); };
    float sx = s(fx), sy = s(fy), sz = s(fz);
    float c[2][2][2];
    for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) c[i][j][k] = lattice(x0 + i, y0 + j, z0 + k);
    auto L = [](float a, float b, float t) { return a + (b - a) * t; };
    float x00 = L(c[0][0][0], c[1][0][0], sx), x10 = L(c[0][1][0], c[1][1][0], sx);
    float x01 = L(c[0][0][1], c[1][0][1], sx), x11 = L(c[0][1][1], c[1][1][1], sx);
    return L(L(x00, x10, sy), L(x01, x11, sy), sz);
}

static Vec3 randUnit(ParticleManager::Instance& in) {
    for (int k = 0; k < 16; k++) {
        Vec3 v{in.rand() * 2 - 1, in.rand() * 2 - 1, in.rand() * 2 - 1};
        float l = dot(v, v);
        if (l > 1e-4f && l <= 1) return v / std::sqrt(l);
    }
    return {0, 0, 1};
}

static Vec3 toLinear(const float c[3]) { return {std::pow(c[0], 2.2f), std::pow(c[1], 2.2f), std::pow(c[2], 2.2f)}; }

static void basisFromAngles(Vec3 a, Vec3& f, Vec3& l, Vec3& u) {
    float sp = std::sin(deg2rad(a.x)), cp = std::cos(deg2rad(a.x));
    float sy = std::sin(deg2rad(a.y)), cy = std::cos(deg2rad(a.y));
    float sr = std::sin(deg2rad(a.z)), cr = std::cos(deg2rad(a.z));
    f = {cp * cy, cp * sy, -sp};
    l = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp};
    u = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
}

static Vec3 localToWorldDir(const CP& c, Vec3 v) { return c.f * v.x + c.l * v.y + c.u * v.z; }

// ---- compile one operator element into an Op
namespace {
struct OpReader {
    const dmx::Document& d; const dmx::Element& e;
    float F(const char* n, float def) const { return d.getFloat(e, n, def); }
    int I(const char* n, int def) const { return d.getInt(e, n, def); }
    bool B(const char* n, bool def) const { return d.getBool(e, n, def); }
    Vec3 V(const char* n, Vec3 def) const { float o[3]; return d.getVec(e, n, o, 3) ? Vec3{o[0], o[1], o[2]} : def; }
    Vec3 C(const char* n, Vec3 def) const {   // color attribute -> linear rgb
        uint8_t c[4];
        if (!d.getColor(e, n, c)) return def;
        float f[3] = {c[0] / 255.f, c[1] / 255.f, c[2] / 255.f};
        return toLinear(f);
    }
};
}

static bool compileOp(const dmx::Document& d, const dmx::Element& e, Op& op, std::string& fname) {
    fname = d.getString(e, "functionName", e.name);
    op.fn = lookupFn(fname);
    OpReader r{d, e};
    float* f = op.f; Vec3* v = op.v; int* i = op.i;
    switch (op.fn) {
    case Fn::EmitContinuously:
        f[0] = r.F("emission_start_time", 0); f[1] = r.F("emission_rate", 100); f[2] = r.F("emission_duration", 0); break;
    case Fn::EmitInstantaneously:
        f[0] = r.F("emission_start_time", 0); i[0] = r.I("num_to_emit", 100); i[1] = r.I("num_to_emit_minimum", -1);
        i[2] = r.I("maximum emission per frame", -1); break;
    case Fn::EmitNoise:
        f[0] = r.F("emission_start_time", 0); f[1] = r.F("emission_duration", 0); f[2] = r.F("emission minimum", 0);
        f[3] = r.F("emission maximum", 100); f[4] = r.F("time noise coordinate scale", 0.1f); f[5] = r.F("time coordinate offset", 0); break;
    case Fn::PosSphere:
        f[0] = r.F("distance_min", 0); f[1] = r.F("distance_max", 0); f[2] = r.F("speed_min", 0); f[3] = r.F("speed_max", 0);
        f[4] = r.F("speed_random_exponent", 1);
        i[0] = r.I("control_point_number", 0); i[1] = r.B("bias in local system", false); i[2] = r.B("randomly distribute to highest supplied Control Point", false);
        v[0] = r.V("distance_bias", {1, 1, 1}); v[1] = r.V("distance_bias_absolute_value", {0, 0, 0});
        v[2] = r.V("speed_in_local_coordinate_system_min", {0, 0, 0}); v[3] = r.V("speed_in_local_coordinate_system_max", {0, 0, 0});
        break;
    case Fn::PosBox:
        v[0] = r.V("min", {0, 0, 0}); v[1] = r.V("max", {0, 0, 0}); i[0] = r.I("control point number", r.I("control_point_number", 0)); break;
    case Fn::PosOffset:
        v[0] = r.V("offset min", {0, 0, 0}); v[1] = r.V("offset max", {0, 0, 0}); i[0] = r.I("control_point_number", 0);
        i[1] = r.B("offset in local space 0/1", false); i[2] = r.B("offset proportional to radius 0/1", false); break;
    case Fn::PosRing:
        i[0] = r.I("control point number", r.I("control_point_number", 0)); f[0] = r.F("initial radius", 0); f[1] = r.F("thickness", 0);
        f[2] = r.F("min initial speed", 0); f[3] = r.F("max initial speed", 0); i[1] = r.B("XY velocity only", true);
        i[2] = r.B("even distribution", false); f[4] = r.F("even distribution count", -1); break;
    case Fn::PosFromParent:
        f[0] = r.F("Inherited Velocity Scale", 0); f[1] = r.F("Random Parent Particle Distribution", 0); break;
    case Fn::Lifetime:
        f[0] = r.F("lifetime_min", 0); f[1] = r.F("lifetime_max", 0); f[2] = r.F("lifetime_random_exponent", 1); break;
    case Fn::ColorRandom:
        v[0] = r.C("color1", {1, 1, 1}); v[1] = r.C("color2", {1, 1, 1}); break;
    case Fn::RadiusRandom:
        f[0] = r.F("radius_min", 1); f[1] = r.F("radius_max", 1); f[2] = r.F("radius_random_exponent", 1); break;
    case Fn::AlphaRandom:
        f[0] = r.F("alpha_min", 255) / 255.f; f[1] = r.F("alpha_max", 255) / 255.f; f[2] = r.F("alpha_random_exponent", 1); break;
    case Fn::RotRandom:
        f[0] = r.F("rotation_initial", 0); f[1] = r.F("rotation_offset_min", 0); f[2] = r.F("rotation_offset_max", 360);
        f[3] = r.F("rotation_random_exponent", 1); i[0] = r.B("randomly_flip_direction", false); i[1] = r.I("rotation_field", F_ROLL); break;
    case Fn::RotSpeedRandom:
        f[0] = r.F("rotation_speed_constant", 0); f[1] = r.F("rotation_speed_random_min", 0); f[2] = r.F("rotation_speed_random_max", 360);
        f[3] = r.F("rotation_speed_random_exponent", 1); i[0] = r.B("randomly_flip_direction", true); break;
    case Fn::SeqRandom:
        i[0] = r.I("sequence_min", 0); i[1] = r.I("sequence_max", 0); i[2] = r.B("shuffle", false); break;
    case Fn::VelRandom:
        i[0] = r.I("control_point_number", 0); f[0] = r.F("random_speed_min", 0); f[1] = r.F("random_speed_max", 0);
        v[0] = r.V("speed_in_local_coordinate_system_min", {0, 0, 0}); v[1] = r.V("speed_in_local_coordinate_system_max", {0, 0, 0}); break;
    case Fn::VelNoise:
        i[0] = r.I("Control Point Number", 0); f[0] = r.F("Time Noise Coordinate Scale", 1); f[1] = r.F("Spatial Noise Coordinate Scale", 0.01f);
        f[2] = r.F("Time Coordinate Offset", 0); v[0] = r.V("Spatial Coordinate Offset", {0, 0, 0});
        v[1] = r.V("output minimum", {0, 0, 0}); v[2] = r.V("output maximum", {1, 1, 1});
        i[1] = r.B("Apply Velocity in Local Space (0/1)", false);
        v[3] = r.V("Absolute Value", {0, 0, 0}); v[4] = r.V("Invert Abs Value", {0, 0, 0}); break;
    case Fn::RemapInitScalar:
        i[0] = r.I("input field", F_CREATION); f[0] = r.F("input minimum", 0); f[1] = r.F("input maximum", 1);
        i[1] = r.I("output field", F_RADIUS); f[2] = r.F("output minimum", 0); f[3] = r.F("output maximum", 1);
        i[2] = r.B("output is scalar of initial random range", false);
        f[4] = r.F("emitter lifetime start time (seconds)", -1); f[5] = r.F("emitter lifetime end time (seconds)", -1);
        i[3] = r.B("only active within specified input range", false); break;
    case Fn::TrailLenRandom:
        f[0] = r.F("length_min", 0.1f); f[1] = r.F("length_max", 0.1f); f[2] = r.F("length_random_exponent", 1); break;
    case Fn::MoveBasic:
        v[0] = r.V("gravity", {0, 0, 0}); f[0] = r.F("drag", 0); break;
    case Fn::FadeInRandom:
        f[0] = r.F("fade in time min", 0.25f); f[1] = r.F("fade in time max", 0.25f); f[2] = r.F("fade in time exponent", 1);
        i[0] = r.B("proportional 0/1", true); break;
    case Fn::FadeOutRandom:
        f[0] = r.F("fade out time min", 0.25f); f[1] = r.F("fade out time max", 0.25f); f[2] = r.F("fade out time exponent", 1);
        i[0] = r.B("proportional 0/1", true); i[1] = r.B("ease in and out", true); f[3] = r.F("fade bias", 0.5f); break;
    case Fn::FadeInSimple: f[0] = r.F("proportional fade in time", 0.25f); break;
    case Fn::FadeOutSimple: f[0] = r.F("proportional fade out time", 0.25f); break;
    case Fn::FadeAndDecay:
        f[0] = r.F("start_alpha", 1); f[1] = r.F("end_alpha", 0); f[2] = r.F("start_fade_in_time", 0); f[3] = r.F("end_fade_in_time", 0.5f);
        f[4] = r.F("start_fade_out_time", 0.5f); f[5] = r.F("end_fade_out_time", 1); break;
    case Fn::RadiusScale:
        f[0] = r.F("start_time", 0); f[1] = r.F("end_time", 1); f[2] = r.F("radius_start_scale", 1); f[3] = r.F("radius_end_scale", 1);
        i[0] = r.B("ease_in_and_out", false); f[4] = r.F("scale_bias", 0.5f); break;
    case Fn::ColorFade:
        v[0] = r.C("color_fade", {1, 1, 1}); f[0] = r.F("fade_start_time", 0); f[1] = r.F("fade_end_time", 1); i[0] = r.B("ease_in_and_out", true); break;
    case Fn::SpinRoll:
        f[0] = r.F("spin_rate_degrees", 0); f[1] = r.F("spin_stop_time", 0); f[2] = r.F("spin_rate_min", 0); break;
    case Fn::MinVelDecay: f[0] = r.F("minimum velocity", 1); break;
    case Fn::OscScalar:
        i[0] = r.I("oscillation field", F_ALPHA); f[0] = r.F("oscillation rate min", 0); f[1] = r.F("oscillation rate max", 0);
        f[2] = r.F("oscillation frequency min", 1); f[3] = r.F("oscillation frequency max", 1); i[1] = r.B("proportional 0/1", true);
        f[4] = r.F("start time min", 0); f[5] = r.F("start time max", 0); f[6] = r.F("end time min", 1); f[7] = r.F("end time max", 1);
        i[2] = r.B("start/end proportional", true); f[8] = r.F("oscillation multiplier", 2); f[9] = r.F("oscillation start phase", 0.5f); break;
    case Fn::OscVector:
        i[0] = r.I("oscillation field", F_COLOR); v[0] = r.V("oscillation rate min", {0, 0, 0}); v[1] = r.V("oscillation rate max", {0, 0, 0});
        v[2] = r.V("oscillation frequency min", {1, 1, 1}); v[3] = r.V("oscillation frequency max", {1, 1, 1}); i[1] = r.B("proportional 0/1", true);
        f[4] = r.F("start time min", 0); f[5] = r.F("start time max", 0); f[6] = r.F("end time min", 1); f[7] = r.F("end time max", 1);
        i[2] = r.B("start/end proportional", true); f[8] = r.F("oscillation multiplier", 2); f[9] = r.F("oscillation start phase", 0.5f); break;
    case Fn::CullPlane:
        i[0] = r.I("Control Point for point on plane", 0); f[0] = r.F("Cull plane offset", 0); v[0] = r.V("Plane Normal", {0, 0, 1}); break;
    case Fn::LockToCP: i[0] = r.I("control_point_number", 0); break;
    case Fn::SetCPPositions: {
        static const char* nums[4] = {"First Control Point Number", "Second Control Point Number", "Third Control Point Number", "Fourth Control Point Number"};
        static const char* locs[4] = {"First Control Point Location", "Second Control Point Location", "Third Control Point Location", "Fourth Control Point Location"};
        const Vec3 defs[4] = {{128, 0, 0}, {0, 128, 0}, {-128, 0, 0}, {0, -128, 0}};
        for (int k = 0; k < 4; k++) { i[k] = r.I(nums[k], k + 1); v[k] = r.V(locs[k], defs[k]); }
        i[4] = r.I("Control Point to offset positions from", 0); i[5] = r.B("Set positions in world space", false); break;
    }
    case Fn::RenderSprites:
        f[0] = r.F("animation rate", 0.1f); i[0] = r.B("animation_fit_lifetime", false); i[1] = r.I("orientation_type", 0);
        i[2] = r.B("use animation rate as FPS", false); break;
    case Fn::RenderTrail:
        f[0] = r.F("animation rate", 0.1f); f[1] = r.F("length fade in time", 0); f[2] = r.F("max length", 2000); f[3] = r.F("min length", 0);
        i[0] = r.B("animation_fit_lifetime", false); break;
    case Fn::RenderRope:
        f[0] = r.F("texel_size", 4); f[1] = r.F("texture_scroll_rate", 0); i[0] = r.I("subdivision_count", 3); break;
    case Fn::RenderScreenVelRotate:
        f[0] = r.F("rotate_rate(dps)", 0); f[1] = r.F("forward_angle", -90); break;
    default: break;
    }
    return op.fn != Fn::Unknown;
}

// =============================================================================================== manager
ParticleManager::ParticleManager() = default;
ParticleManager::~ParticleManager() { clear(); }

void ParticleManager::init(Vfs* vfs, MaterialSystem* ms) {
    vfs_ = vfs; ms_ = ms;
    if (prog_) return;
    rhi::VertexLayout L; L.stride = 48; L.count = 5;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    L.attrs[2] = {2, rhi::AttrFmt::F2, 20};
    L.attrs[3] = {3, rhi::AttrFmt::F4, 28};
    L.attrs[4] = {4, rhi::AttrFmt::F1, 44};
    static const char* const samplers[8] = {"tBase"};
    prog_ = rhi::dev().createShader("particle", "particle", L, samplers);
}

int ParticleManager::loadManifest(const std::string& path) {
    if (!vfs_) return 0;
    auto txt = vfs_->readText(path);
    if (!txt) return 0;
    KV root = parseKeyValues(*txt);
    int n = 0;
    std::function<void(const KV&)> walk = [&](const KV& k) {
        for (const KV& c : k.children) {
            if (c.isBlock) { walk(c); continue; }
            if (lowerStr(c.key) != "file") continue;
            std::string f = c.value;
            while (!f.empty() && (f[0] == '!' || f[0] == ' ')) f.erase(f.begin());
            if (!f.empty() && loadFile(f)) n++;
        }
    };
    walk(root);
    RF_LOG("particles: %s: %d files, %zu definitions total", path.c_str(), n, defs_.size());
    return n;
}

bool ParticleManager::loadFile(const std::string& pathIn) {
    if (!vfs_) return false;
    std::string path = normalizePath(pathIn);
    if (loadedFiles_.count(path)) return true;
    loadedFiles_.insert(path);
    setActivity("loading particles %s", path.c_str());
    auto data = vfs_->read(path);
    if (!data) { RF_LOG("particles: missing %s", path.c_str()); return false; }
    auto doc = std::make_shared<dmx::Document>();
    std::string err;
    if (!dmx::parse(data->data(), data->size(), *doc, err)) { RF_LOG("particles: %s: %s", path.c_str(), err.c_str()); return false; }
    docs_.push_back(doc);
    int n = 0;
    for (const dmx::Element& e : doc->elements) {
        if (e.type != "DmeParticleSystemDefinition" || e.name.empty()) continue;
        auto d = std::make_unique<Def>();
        d->name = e.name; d->doc = doc; d->el = &e;
        defs_[lowerStr(e.name)] = std::move(d);   // later files (map manifests) override
        n++;
    }
    stats_.files++;
    if (n == 0) RF_LOG("particles: %s has no particle system definitions", path.c_str());
    return true;
}

void ParticleManager::loadMap(const std::string& map) {
    clear();
    for (auto& [k, d] : defs_) { d->mat = nullptr; d->ready = false; d->compiled = false; d->children.clear(); }
    sheets_.clear();
    if (!globalLoaded_) {
        globalLoaded_ = true;
        if (!loadManifest("particles/particles_manifest.txt")) {
            // no manifest: index every .pcf there is
            if (vfs_) for (auto& f : vfs_->list("particles/", ".pcf")) loadFile(f);
        }
    }
    loadManifest("maps/" + map + "_particles.txt");
}

bool ParticleManager::has(const std::string& name) const { return defs_.count(lowerStr(name)) != 0; }

std::vector<std::string> ParticleManager::definitionNames() const {
    std::vector<std::string> r;
    for (auto& [k, d] : defs_) r.push_back(d->name);
    std::sort(r.begin(), r.end());
    return r;
}

ParticleManager::Def* ParticleManager::find(const std::string& name) {
    auto it = defs_.find(lowerStr(name));
    return it == defs_.end() ? nullptr : it->second.get();
}

// Reads the material's VMT for SpriteCard parameters (the shared Material has no fields for these).
static KV readVmtShader(Vfs& vfs, const std::string& name, int depth = 0) {
    KV empty;
    if (depth > 4) return empty;
    auto txt = vfs.readText("materials/" + name + ".vmt");
    if (!txt) return empty;
    KV root = parseKeyValues(*txt);
    if (root.children.empty()) return empty;
    KV s = root.children[0];
    if (lowerStr(s.key) == "patch") {
        std::string inc = normalizePath(s.get("include"));
        if (inc.rfind("materials/", 0) == 0) inc = inc.substr(10);
        if (inc.size() > 4 && inc.ends_with(".vmt")) inc.resize(inc.size() - 4);
        KV base = readVmtShader(vfs, inc, depth + 1);
        for (auto& ch : s.children) {
            std::string k = lowerStr(ch.key);
            if (k != "replace" && k != "insert") continue;
            for (auto& kv : ch.children) {
                bool found = false;
                for (auto& b : base.children) if (lowerStr(b.key) == lowerStr(kv.key)) { b = kv; found = true; break; }
                if (!found) base.children.push_back(kv);
            }
        }
        return base;
    }
    return s;
}

bool ParticleManager::precache(Def& d) {
    if (d.compiled) return d.ready;
    d.compiled = true;
    const dmx::Document& doc = *d.doc;
    const dmx::Element& e = *d.el;
    d.maxParticles = std::clamp(doc.getInt(e, "max_particles", 1000), 1, 20000);
    d.initialParticles = std::clamp(doc.getInt(e, "initial_particles", 0), 0, d.maxParticles);
    uint8_t c[4];
    if (doc.getColor(e, "color", c)) { float f[3] = {c[0] / 255.f, c[1] / 255.f, c[2] / 255.f}; d.color = toLinear(f); d.alpha = c[3] / 255.f; }
    d.radius = doc.getFloat(e, "radius", 5);
    d.rotation = doc.getFloat(e, "rotation", 0);
    d.rotationSpeed = doc.getFloat(e, "rotation_speed", 0);
    d.sequence = doc.getInt(e, "sequence_number", 0);
    d.sequence1 = doc.getInt(e, "sequence_number 1", 0);
    d.sort = doc.getBool(e, "Sort particles", true);
    d.maxDrawDist = doc.getFloat(e, "maximum draw distance", 100000);
    d.materialName = doc.getString(e, "material", "");
    auto list = [&](const char* attr, std::vector<Op>& out) {
        for (const dmx::Element* oe : doc.getElementArray(e, attr)) {
            Op op; std::string fname;
            op.salt = (uint32_t)(out.size() * 7919 + std::hash<std::string>{}(attr));
            if (compileOp(doc, *oe, op, fname)) out.push_back(op);
            else if (unknownLogged_.insert(lowerStr(fname)).second) {
                stats_.unknownFunctions++;
                RF_LOG("particles: unsupported function '%s' (%s, first seen in %s)", fname.c_str(), attr, d.name.c_str());
            }
        }
    };
    d.emitters.clear(); d.initializers.clear(); d.operators.clear(); d.renderers.clear();
    list("emitters", d.emitters);
    list("initializers", d.initializers);
    list("operators", d.operators);
    list("forces", d.operators);       // forces/constraints: unsupported ones are logged
    list("constraints", d.operators);
    list("renderers", d.renderers);
    d.children.clear();
    for (const dmx::Element* ce : doc.getElementArray(e, "children")) {
        const dmx::Element* cd = doc.getElement(*ce, "child");
        if (!cd) continue;
        Def* child = nullptr;
        for (auto& [k, x] : defs_) if (x->el == cd) { child = x.get(); break; }
        if (!child && !cd->name.empty()) child = find(cd->name);
        if (child && child != &d) d.children.push_back({child, doc.getFloat(*ce, "delay", 0), doc.getBool(*ce, "end cap effect", false)});
    }
    // material + SpriteCard parameters + sprite sheet
    if (ms_ && !d.materialName.empty()) {
        std::string mn = normalizePath(d.materialName);
        if (mn.rfind("materials/", 0) == 0) mn = mn.substr(10);
        if (mn.size() > 4 && mn.ends_with(".vmt")) mn.resize(mn.size() - 4);
        d.mat = ms_->get(mn);
        d.additive = d.mat->additive;
        if (vfs_) {
            KV s = readVmtShader(*vfs_, mn);
            d.overbright = s.getFloat("$overbrightfactor", 1.f);
            d.addSelf = s.getFloat("$addself", 0.f);
            d.blendFrames = s.getInt("$blendframes", 1) != 0;
            if (s.getInt("$additive", 0)) d.additive = true;
            std::string bt = normalizePath(s.get("$basetexture"));
            if (bt.rfind("materials/", 0) == 0) bt = bt.substr(10);
            if (bt.size() > 4 && bt.ends_with(".vtf")) bt.resize(bt.size() - 4);
            if (!bt.empty()) {
                auto it = sheets_.find(bt);
                if (it == sheets_.end()) {
                    std::shared_ptr<SpriteSheet> sh;
                    if (auto data = vfs_->read("materials/" + bt + ".vtf")) {
                        auto tmp = std::make_shared<SpriteSheet>();
                        if (parseVtfSheet(data->data(), data->size(), *tmp)) sh = tmp;
                    }
                    it = sheets_.emplace(bt, sh).first;
                }
                d.sheet = it->second;
            }
        }
    }
    d.ready = true;
    for (auto& ch : d.children) precache(*ch.def);
    return true;
}

ParticleManager::Instance* ParticleManager::get(Handle h) const {
    auto it = byHandle_.find(h);
    return it == byHandle_.end() ? nullptr : it->second;
}

ParticleManager::Instance* ParticleManager::create(Def& d, Instance* parent, float delay) {
    auto in = std::make_unique<Instance>();
    in->def = &d; in->parent = parent; in->delay = delay;
    seed_ = seed_ * 1664525u + 1013904223u;
    in->rng = seed_ | 1;
    in->emitAccum.assign(d.emitters.size(), 0.f);
    in->emitDone.assign(d.emitters.size(), 0);
    for (auto& ch : d.children) in->pendingChildren.push_back({ch.def, ch.delay});
    if (parent) for (int i = 0; i < 64; i++) { in->cps[i] = parent->cps[i]; in->cpPrev[i] = parent->cps[i].pos; }
    Instance* raw = in.get();
    instances_.push_back(std::move(in));
    if (parent) parent->children.push_back(raw);
    return raw;
}

ParticleManager::Handle ParticleManager::spawn(const std::string& name, Vec3 origin, Vec3 angles) {
    Def* d = find(name);
    if (!d) { RF_LOG("particles: unknown system '%s'", name.c_str()); return 0; }
    if (!precache(*d)) return 0;
    Instance* in = create(*d, nullptr, 0);
    in->cps[0].pos = origin; in->cps[0].set = true;
    basisFromAngles(angles, in->cps[0].f, in->cps[0].l, in->cps[0].u);
    for (auto& c : in->cpPrev) c = origin;
    in->handle = nextHandle_++;
    if (nextHandle_ == 0) nextHandle_ = 1;
    byHandle_[in->handle] = in;
    return in->handle;
}

static void stopTree(ParticleManager::Instance* in) {
    in->emitting = false;
    in->pendingChildren.clear();
    for (auto* c : in->children) stopTree(c);
}

void ParticleManager::stop(Handle h) { if (Instance* in = get(h)) stopTree(in); }

void ParticleManager::destroyInstance(Instance* in) {
    std::vector<Instance*> kill{in};
    for (size_t k = 0; k < kill.size(); k++) for (auto* c : kill[k]->children) kill.push_back(c);
    if (in->parent) { auto& v = in->parent->children; v.erase(std::remove(v.begin(), v.end(), in), v.end()); }
    for (auto* k : kill) if (k->handle) byHandle_.erase(k->handle);
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(), [&](const std::unique_ptr<Instance>& p) {
        return std::find(kill.begin(), kill.end(), p.get()) != kill.end(); }), instances_.end());
}

void ParticleManager::destroy(Handle h) { if (Instance* in = get(h)) destroyInstance(in); }
void ParticleManager::stopAll() { for (auto& in : instances_) in->emitting = false; for (auto& in : instances_) in->pendingChildren.clear(); }
void ParticleManager::clear() { instances_.clear(); byHandle_.clear(); }
bool ParticleManager::alive(Handle h) const { return get(h) != nullptr; }

static void propagateCP(ParticleManager::Instance* in, int i) {
    for (auto* c : in->children) { c->cps[i] = in->cps[i]; propagateCP(c, i); }
}
void ParticleManager::setControlPoint(Handle h, int i, Vec3 pos) {
    Instance* in = get(h);
    if (!in || i < 0 || i >= 64) return;
    if (!in->cps[i].set) { in->cpPrev[i] = pos; in->cps[i].f = in->cps[0].f; in->cps[i].l = in->cps[0].l; in->cps[i].u = in->cps[0].u; }
    in->cps[i].pos = pos; in->cps[i].set = true;
    propagateCP(in, i);
}
void ParticleManager::setControlPointOrientation(Handle h, int i, Vec3 angles) {
    Instance* in = get(h);
    if (!in || i < 0 || i >= 64) return;
    basisFromAngles(angles, in->cps[i].f, in->cps[i].l, in->cps[i].u);
    propagateCP(in, i);
}

ParticleManager::Stats ParticleManager::stats() const {
    Stats s = stats_;
    s.definitions = (int)defs_.size();
    s.systems = (int)instances_.size();
    s.particles = 0;
    for (auto& in : instances_) s.particles += (int)in->ps.size();
    return s;
}

// =============================================================================================== simulation
void ParticleManager::emit(Instance& in, int count) {
    Def& d = *in.def;
    for (int n = 0; n < count && (int)in.ps.size() < d.maxParticles; n++) {
        Particle p;
        p.pos = in.cp(0).pos;
        p.radius = d.radius; p.color = d.color; p.alpha = d.alpha;
        p.roll = deg2rad(d.rotation); p.rollSpeed = deg2rad(d.rotationSpeed);
        p.seq = (float)d.sequence; p.seq1 = (float)d.sequence1;
        p.id = in.nextId++;
        p.creation = in.time;
        for (const Op& op : d.initializers) {
            const float* f = op.f; const Vec3* v = op.v; const int* i = op.i;
            switch (op.fn) {
            case Fn::PosSphere: {
                int cpi = i[0];
                if (i[2]) { int hi = 0; for (int k = 0; k < 64; k++) if (in.cps[k].set) hi = k; cpi = (int)std::min(in.rand() * (hi + 1), (float)hi); }
                const CP& c = in.cp(cpi);
                Vec3 dir = randUnit(in);
                dir = Vec3{dir.x * v[0].x, dir.y * v[0].y, dir.z * v[0].z};
                for (int k = 0; k < 3; k++) if (v[1][k] != 0) dir[k] = std::fabs(dir[k]);
                if (i[1]) dir = localToWorldDir(c, dir);
                float dist = in.range(f[0], f[1]);
                p.pos = c.pos + dir * dist;
                Vec3 nd = normalize(dir);
                p.vel += nd * in.range(f[2], f[3], f[4]);
                Vec3 lv{in.range(v[2].x, v[3].x), in.range(v[2].y, v[3].y), in.range(v[2].z, v[3].z)};
                p.vel += localToWorldDir(c, lv);
                break;
            }
            case Fn::PosBox: {
                const CP& c = in.cp(i[0]);
                p.pos = c.pos + Vec3{in.range(v[0].x, v[1].x), in.range(v[0].y, v[1].y), in.range(v[0].z, v[1].z)};
                break;
            }
            case Fn::PosOffset: {
                const CP& c = in.cp(i[0]);
                Vec3 o{in.range(v[0].x, v[1].x), in.range(v[0].y, v[1].y), in.range(v[0].z, v[1].z)};
                if (i[2]) o *= p.radius;
                if (i[1]) o = localToWorldDir(c, o);
                p.pos += o;
                break;
            }
            case Fn::PosRing: {
                const CP& c = in.cp(i[0]);
                float t = (i[2] && f[4] > 0) ? (float)((p.id - 1) % (uint32_t)f[4]) / f[4] : in.rand();
                if (i[2] && f[4] <= 0) t = (float)((p.id - 1) % (uint32_t)std::max(1, d.maxParticles)) / std::max(1, d.maxParticles);
                float a = t * 2 * kPi;
                Vec3 dir = c.f * std::cos(a) + c.l * std::sin(a);
                float rr = f[0] + in.range(-f[1], f[1]) * 0.5f;
                p.pos = c.pos + dir * rr;
                Vec3 vd = dir;
                if (!i[1]) vd = normalize(dir + c.u * in.range(-1, 1) * 0.5f);
                p.vel += vd * in.range(f[2], f[3]);
                break;
            }
            case Fn::PosFromParent: {
                if (!in.parent || in.parent->ps.empty()) break;
                const auto& pp = in.parent->ps;
                const Particle& src = pp[(size_t)std::min<float>(in.rand() * pp.size(), (float)pp.size() - 1)];
                p.pos = src.pos;
                p.vel += src.vel * f[0];
                break;
            }
            case Fn::Lifetime: p.life = in.range(f[0], f[1], f[2]); break;
            case Fn::ColorRandom: p.color = lerp(v[0], v[1], in.rand()); break;
            case Fn::RadiusRandom: p.radius = in.range(f[0], f[1], f[2]); break;
            case Fn::AlphaRandom: p.alpha = in.range(f[0], f[1], f[2]); break;
            case Fn::RotRandom: {
                float a = f[0] + in.range(f[1], f[2], f[3]);
                if (i[0] && in.rand() < 0.5f) a = -a;
                if (i[1] == F_YAW) p.yaw = deg2rad(a); else p.roll = deg2rad(a);
                break;
            }
            case Fn::RotSpeedRandom: {
                float s = f[0] + in.range(f[1], f[2], f[3]);
                if (i[0] && in.rand() < 0.5f) s = -s;
                p.rollSpeed = deg2rad(s);
                break;
            }
            case Fn::SeqRandom: {
                int lo = std::min(i[0], i[1]), hi = std::max(i[0], i[1]);
                int s = i[2] ? lo + (int)(p.id % (uint32_t)(hi - lo + 1)) : lo + (int)std::min(in.rand() * (hi - lo + 1), (float)(hi - lo));
                p.seq = (float)s;
                break;
            }
            case Fn::VelRandom: {
                const CP& c = in.cp(i[0]);
                p.vel += randUnit(in) * in.range(f[0], f[1]);
                Vec3 lv{in.range(v[0].x, v[1].x), in.range(v[0].y, v[1].y), in.range(v[0].z, v[1].z)};
                p.vel += localToWorldDir(c, lv);
                break;
            }
            case Fn::VelNoise: {
                const CP& c = in.cp(i[0]);
                Vec3 q = p.pos * f[1] + v[0];
                float t = in.time * f[0] + f[2];
                Vec3 nv;
                for (int k = 0; k < 3; k++) {
                    float nz = noise3(Vec3{q.x + t + k * 31.7f, q.y - t * 0.7f + k * 17.3f, q.z + k * 7.1f});
                    if (v[3][k] != 0) { nz = std::fabs(nz * 2 - 1); if (v[4][k] != 0) nz = 1 - nz; }
                    nv[k] = v[1][k] + (v[2][k] - v[1][k]) * nz;
                }
                p.vel += i[1] ? localToWorldDir(c, nv) : nv;
                break;
            }
            case Fn::RemapInitScalar: {
                if (f[4] >= 0 && (in.time < f[4] || (f[5] >= 0 && in.time > f[5]))) break;
                float x = 0;
                switch (i[0]) {
                case F_CREATION: x = in.time; break; case F_LIFE: x = p.life; break; case F_RADIUS: x = p.radius; break;
                case F_ALPHA: x = p.alpha; break; case F_ROLL: x = p.roll; break; case F_SEQ: x = p.seq; break;
                case F_ID: x = (float)p.id; break; case F_TRAIL: x = p.trail; break; default: x = p.scalar; break;
                }
                if (i[3] && (x < std::min(f[0], f[1]) || x > std::max(f[0], f[1]))) break;
                float t = f[1] != f[0] ? std::clamp((x - f[0]) / (f[1] - f[0]), 0.f, 1.f) : 0.f;
                float y = f[2] + (f[3] - f[2]) * t;
                auto set = [&](float& dst) { dst = i[2] ? dst * y : y; };
                switch (i[1]) {
                case F_LIFE: set(p.life); break; case F_RADIUS: set(p.radius); break; case F_ALPHA: set(p.alpha); break;
                case F_ROLL: set(p.roll); break; case F_ROLLSPEED: set(p.rollSpeed); break; case F_SEQ: set(p.seq); break;
                case F_TRAIL: set(p.trail); break; case F_YAW: set(p.yaw); break; case F_ALPHA2: set(p.alpha2); break;
                default: set(p.scalar); break;
                }
                break;
            }
            case Fn::TrailLenRandom: p.trail = in.range(f[0], f[1], f[2]); break;
            default: break;
            }
        }
        p.prev = p.pos;
        p.radius0 = p.radius; p.alpha0 = p.alpha; p.color0 = p.color;
        in.ps.push_back(p);
    }
}

static float easeInOut(float t) { return t * t * (3 - 2 * t); }
static float bias(float t, float b) { b = std::clamp(b, 0.001f, 0.999f); return t / ((1.f / b - 2.f) * (1.f - t) + 1.f); }

void ParticleManager::simulate(Instance& in, float dt) {
    Def& d = *in.def;
    if (in.delay > 0) { in.delay -= dt; if (in.delay > 0) return; dt = -in.delay; in.delay = 0; }
    if (!in.started) {
        in.started = true;
        emit(in, d.initialParticles);
    }
    in.time += dt;
    // operators that drive control points run first
    for (const Op& op : d.operators) {
        if (op.fn != Fn::SetCPPositions) continue;
        const CP& base = in.cp(op.i[4]);
        for (int k = 0; k < 4; k++) {
            int idx = op.i[k];
            if (idx < 0 || idx >= 64) continue;
            Vec3 p = op.i[5] ? op.v[k] : base.pos + localToWorldDir(base, op.v[k]);
            if (!in.cps[idx].set) in.cpPrev[idx] = p;
            in.cps[idx].pos = p; in.cps[idx].f = base.f; in.cps[idx].l = base.l; in.cps[idx].u = base.u; in.cps[idx].set = true;
        }
    }
    // emitters
    if (in.emitting) {
        for (size_t k = 0; k < d.emitters.size(); k++) {
            const Op& op = d.emitters[k];
            if (in.emitDone[k]) continue;
            float t0 = in.time - dt, t1 = in.time;
            float start = op.f[0];
            if (t1 < start) continue;
            switch (op.fn) {
            case Fn::EmitInstantaneously: {
                int n = op.i[1] >= 0 ? (int)in.range((float)op.i[1], (float)op.i[0] + 0.999f) : op.i[0];
                if (op.i[2] > 0) n = std::min(n, op.i[2]);
                emit(in, std::max(n, 0));
                in.emitDone[k] = 1;
                break;
            }
            case Fn::EmitContinuously: case Fn::EmitNoise: {
                float dur = op.fn == Fn::EmitContinuously ? op.f[2] : op.f[1];
                float a = std::max(t0, start), b = dur > 0 ? std::min(t1, start + dur) : t1;
                if (b > a) {
                    float rate = op.f[1];
                    if (op.fn == Fn::EmitNoise) {
                        float nz = noise3(Vec3{in.time * op.f[4] + op.f[5], 0.5f, 0.25f});
                        rate = op.f[2] + (op.f[3] - op.f[2]) * nz;
                    }
                    in.emitAccum[k] += std::max(rate, 0.f) * (b - a);
                    int n = (int)in.emitAccum[k];
                    in.emitAccum[k] -= (float)n;
                    emit(in, n);
                }
                if (dur > 0 && t1 >= start + dur) in.emitDone[k] = 1;
                break;
            }
            default: in.emitDone[k] = 1; break;
            }
        }
    }
    // per particle: age, reset modulated fields from their initial values
    for (Particle& p : in.ps) {
        p.age += dt;
        p.prev = p.pos;
        p.alpha = p.alpha0; p.radius = p.radius0; p.color = p.color0;
    }
    for (const Op& op : d.operators) {
        const float* f = op.f; const Vec3* v = op.v; const int* i = op.i;
        switch (op.fn) {
        case Fn::MoveBasic: {
            float keep = f[0] > 0 ? std::pow(std::max(0.f, 1.f - f[0]), dt * 30.f) : 1.f;
            for (Particle& p : in.ps) { p.vel = (p.vel + v[0] * dt) * keep; p.pos += p.vel * dt; }
            break;
        }
        case Fn::FadeInRandom:
            for (Particle& p : in.ps) {
                float ft = f[0] + (f[1] - f[0]) * std::pow(hashRand(p.id, op.salt), f[2]);
                float t = i[0] ? p.age / std::max(p.life, 1e-4f) : p.age;
                if (ft > 0 && t < ft) p.alpha *= t / ft;
            }
            break;
        case Fn::FadeOutRandom:
            for (Particle& p : in.ps) {
                float ft = f[0] + (f[1] - f[0]) * std::pow(hashRand(p.id, op.salt + 1), f[2]);
                float t = i[0] ? p.age / std::max(p.life, 1e-4f) : p.age;
                float end = i[0] ? 1.f : p.life;
                float s = end - ft;
                if (ft > 0 && t > s) {
                    float x = std::clamp(1.f - (t - s) / ft, 0.f, 1.f);
                    if (i[1]) x = easeInOut(x);
                    x = bias(x, f[3]);
                    p.alpha *= x;
                }
            }
            break;
        case Fn::FadeInSimple:
            for (Particle& p : in.ps) { float t = p.age / std::max(p.life, 1e-4f); if (f[0] > 0 && t < f[0]) p.alpha *= t / f[0]; }
            break;
        case Fn::FadeOutSimple:
            for (Particle& p : in.ps) { float t = p.age / std::max(p.life, 1e-4f); if (f[0] > 0 && t > 1 - f[0]) p.alpha *= std::max(0.f, (1 - t) / f[0]); }
            break;
        case Fn::FadeAndDecay:
            for (Particle& p : in.ps) {
                float t = p.age / std::max(p.life, 1e-4f);
                float a = 1;
                if (t < f[2]) a = f[0];
                else if (t < f[3]) a = f[0] + (1 - f[0]) * (t - f[2]) / std::max(f[3] - f[2], 1e-4f);
                if (t > f[4]) a *= 1 + (f[1] - 1) * std::clamp((t - f[4]) / std::max(f[5] - f[4], 1e-4f), 0.f, 1.f);
                p.alpha *= a;
                if (t >= 1) p.dead = true;
            }
            break;
        case Fn::RadiusScale:
            for (Particle& p : in.ps) {
                float t = p.age / std::max(p.life, 1e-4f);
                if (t < f[0]) continue;
                float x = std::clamp((t - f[0]) / std::max(f[1] - f[0], 1e-4f), 0.f, 1.f);
                if (i[0]) x = easeInOut(x);
                x = bias(x, f[4]);
                p.radius *= f[2] + (f[3] - f[2]) * x;
            }
            break;
        case Fn::ColorFade:
            for (Particle& p : in.ps) {
                float t = p.age / std::max(p.life, 1e-4f);
                if (t < f[0]) continue;
                float x = std::clamp((t - f[0]) / std::max(f[1] - f[0], 1e-4f), 0.f, 1.f);
                if (i[0]) x = easeInOut(x);
                p.color = lerp(p.color, v[0], x);
            }
            break;
        case Fn::RotBasic:
            for (Particle& p : in.ps) p.roll += p.rollSpeed * dt;
            break;
        case Fn::SpinRoll:
            for (Particle& p : in.ps) {
                float rate = f[0];
                if (f[1] > 0) rate = f[0] + (f[2] - f[0]) * std::min(p.age / f[1], 1.f);
                p.roll += deg2rad(rate) * dt;
            }
            break;
        case Fn::LifespanDecay:
            for (Particle& p : in.ps) if (p.age >= p.life) p.dead = true;
            break;
        case Fn::MinVelDecay:
            for (Particle& p : in.ps) if (p.age > dt && length(p.vel) < f[0]) p.dead = true;
            break;
        case Fn::OscScalar: case Fn::OscVector: {
            bool vec = op.fn == Fn::OscVector;
            for (Particle& p : in.ps) {
                float lt = std::max(p.life, 1e-4f);
                float ts = f[4] + (f[5] - f[4]) * hashRand(p.id, op.salt), te = f[6] + (f[7] - f[6]) * hashRand(p.id, op.salt + 1);
                float t = i[2] ? p.age / lt : p.age;
                if (t < ts || t > te) continue;
                float tt = i[1] ? p.age / lt : p.age;
                float r0 = hashRand(p.id, op.salt + 2), r1 = hashRand(p.id, op.salt + 3);
                auto wave = [&](float freq) { return std::sin((tt * freq * f[8] + f[9]) * kPi); };
                if (!vec) {
                    float rate = f[0] + (f[1] - f[0]) * r0, freq = f[2] + (f[3] - f[2]) * r1;
                    float w = rate * wave(freq);
                    switch (i[0]) {   // modulated fields are reset every frame: offset is absolute there
                    case F_ALPHA: p.alpha = std::clamp(p.alpha + w, 0.f, 1.f); break;
                    case F_RADIUS: p.radius = std::max(0.f, p.radius + w); break;
                    case F_ROLL: p.roll += w * dt; break;
                    case F_ROLLSPEED: p.rollSpeed += w * dt; break;
                    case F_TRAIL: p.trail = std::max(0.f, p.trail + w * dt); break;
                    case F_YAW: p.yaw += w * dt; break;
                    default: p.scalar += w * dt; break;
                    }
                } else {
                    Vec3 w;
                    for (int k = 0; k < 3; k++) w[k] = (v[0][k] + (v[1][k] - v[0][k]) * r0) * wave(v[2][k] + (v[3][k] - v[2][k]) * r1);
                    if (i[0] == F_COLOR) p.color = vmax(p.color + w, Vec3{0, 0, 0});
                    else if (i[0] == F_POS) p.pos += w * dt;
                    else if (i[0] == F_NORMAL) p.normal = normalize(p.normal + w * dt);
                    else p.svec += w * dt;
                }
            }
            break;
        }
        case Fn::CullPlane: {
            Vec3 n = normalize(v[0]);
            Vec3 pt = in.cp(i[0]).pos + n * f[0];
            for (Particle& p : in.ps) if (dot(p.pos - pt, n) < 0) p.dead = true;
            break;
        }
        case Fn::LockToCP: {
            int c = std::clamp(i[0], 0, 63);
            Vec3 delta = in.cp(c).pos - in.cpPrev[c];
            if (dot(delta, delta) > 0) for (Particle& p : in.ps) { p.pos += delta; p.prev += delta; }
            break;
        }
        default: break;
        }
    }
    in.ps.erase(std::remove_if(in.ps.begin(), in.ps.end(), [](const Particle& p) { return p.dead; }), in.ps.end());
    for (int c = 0; c < 64; c++) in.cpPrev[c] = in.cp(c).pos;
    // children
    for (size_t k = 0; k < in.pendingChildren.size();) {
        if (in.time >= in.pendingChildren[k].delay) {
            Def* cd = in.pendingChildren[k].def;
            in.pendingChildren.erase(in.pendingChildren.begin() + (long)k);
            create(*cd, &in, 0);
        } else k++;
    }
}

void ParticleManager::update(float dt) {
    if (dt <= 0) return;
    dt = std::min(dt, 0.1f);
    stats_.drawn = 0;
    // simulate in creation order (parents before children); new children created this step start next step
    size_t n = instances_.size();
    for (size_t k = 0; k < n; k++) simulate(*instances_[k], dt);
    // remove finished systems (bottom-up: a system is finished when it can't emit anymore and nothing is left)
    for (bool again = true; again;) {
        again = false;
        for (size_t k = 0; k < instances_.size(); k++) {
            Instance* in = instances_[k].get();
            if (!in->started || !in->ps.empty() || !in->children.empty() || !in->pendingChildren.empty()) continue;
            bool canEmit = false;
            if (in->emitting)
                for (size_t e = 0; e < in->def->emitters.size(); e++) if (!in->emitDone[e]) canEmit = true;
            if (canEmit) continue;
            destroyInstance(in);
            again = true;
            break;
        }
    }
}

// =============================================================================================== rendering
namespace {
struct UvRect { float u0 = 0, v0 = 0, u1 = 1, v1 = 1; };
struct FrameSel { UvRect a, b; float blend = 0; };

FrameSel selectFrame(const SpriteSheet* sh, int seq, float phase) {
    FrameSel s;
    if (!sh || sh->seqs.empty()) return s;
    if (seq < 0 || seq >= (int)sh->seqs.size() || sh->seqs[(size_t)seq].frames.empty()) seq = 0;
    while (seq < (int)sh->seqs.size() && sh->seqs[(size_t)seq].frames.empty()) seq++;
    if (seq >= (int)sh->seqs.size()) return s;
    const auto& sq = sh->seqs[(size_t)seq];
    float total = sq.total > 0 ? sq.total : (float)sq.frames.size();
    if (sq.clamp) phase = std::clamp(phase, 0.f, 0.9999f);
    else { phase -= std::floor(phase); }
    float t = phase * total;
    size_t i = 0; float acc = 0;
    for (; i + 1 < sq.frames.size(); i++) {
        float dur = sq.frames[i].duration > 0 ? sq.frames[i].duration : total / sq.frames.size();
        if (t < acc + dur) break;
        acc += dur;
    }
    float dur = sq.frames[i].duration > 0 ? sq.frames[i].duration : total / sq.frames.size();
    s.blend = std::clamp((t - acc) / std::max(dur, 1e-5f), 0.f, 1.f);
    size_t j = i + 1 < sq.frames.size() ? i + 1 : (sq.clamp ? i : 0);
    const float* ra = sq.frames[i].rect[0]; const float* rb = sq.frames[j].rect[0];
    s.a = {ra[0], ra[1], ra[2], ra[3]};
    s.b = {rb[0], rb[1], rb[2], rb[3]};
    return s;
}
}

void ParticleManager::draw(const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base, float exposure) {
    if (!prog_ || instances_.empty()) return;
    // camera basis from the view-projection rows (perspective without skew): row0 ~ right, row1 ~ up, row3 ~ forward
    Vec3 right = normalize(Vec3{vp.at(0, 0), vp.at(0, 1), vp.at(0, 2)});
    Vec3 up = normalize(Vec3{vp.at(1, 0), vp.at(1, 1), vp.at(1, 2)});
    Vec3 fwd = normalize(Vec3{-vp.at(3, 0), -vp.at(3, 1), -vp.at(3, 2)});
    if (length(right) < 0.5f || length(up) < 0.5f) return;
    std::vector<std::pair<float, Instance*>> order;
    for (auto& in : instances_) {
        if (in->ps.empty() || !in->def->ready) continue;
        Vec3 c = in->cp(0).pos;
        float dd = length(c - eye);
        if (dd > in->def->maxDrawDist) continue;
        order.push_back({dd, in.get()});
    }
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first > b.first; });
    auto& D = rhi::dev();
    D.setShader(prog_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, eye, exposure, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    for (auto& [dist, in] : order) drawInstance(*in, vp, eye, right, up, fwd, clip, base, exposure);
}

void ParticleManager::drawInstance(Instance& in, const Mat4& vp, Vec3 eye, Vec3 right, Vec3 up, Vec3 fwd, Vec4 clip,
                                   const rhi::RenderState& base, float exposure) {
    Def& d = *in.def;
    if (d.renderers.empty()) return;
    auto& D = rhi::dev();
    const Vec3 cn{clip.x, clip.y, clip.z};
    // back-to-front for blended systems
    std::vector<uint32_t> idx(in.ps.size());
    for (uint32_t k = 0; k < idx.size(); k++) idx[k] = k;
    bool blended = !d.additive;
    if (blended && d.sort) {
        std::vector<float> dist(in.ps.size());
        for (size_t k = 0; k < in.ps.size(); k++) dist[k] = dot(in.ps[k].pos - eye, fwd);
        std::sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) { return dist[a] > dist[b]; });
    }
    const size_t kMaxQuads = 6000;
    for (const Op& r : d.renderers) {
        verts_.clear();
        auto vtx = [&](Vec3 p, float u, float v, float u2, float v2, const float col[4], float bl) {
            verts_.insert(verts_.end(), {p.x, p.y, p.z, u, v, u2, v2, col[0], col[1], col[2], col[3], bl});
        };
        // corners: p0 (u0,v1) p1 (u1,v1) p2 (u1,v0) p3 (u0,v0) -- p0/p1 bottom edge
        auto quad = [&](Vec3 p0, Vec3 p1, Vec3 p2, Vec3 p3, const FrameSel& fs, const float col[4]) {
            const UvRect& a = fs.a; const UvRect& b = fs.b;
            float c0[2][2] = {{a.u0, a.v1}, {b.u0, b.v1}}, c1[2][2] = {{a.u1, a.v1}, {b.u1, b.v1}};
            float c2[2][2] = {{a.u1, a.v0}, {b.u1, b.v0}}, c3[2][2] = {{a.u0, a.v0}, {b.u0, b.v0}};
            vtx(p0, c0[0][0], c0[0][1], c0[1][0], c0[1][1], col, fs.blend);
            vtx(p1, c1[0][0], c1[0][1], c1[1][0], c1[1][1], col, fs.blend);
            vtx(p2, c2[0][0], c2[0][1], c2[1][0], c2[1][1], col, fs.blend);
            vtx(p0, c0[0][0], c0[0][1], c0[1][0], c0[1][1], col, fs.blend);
            vtx(p2, c2[0][0], c2[0][1], c2[1][0], c2[1][1], col, fs.blend);
            vtx(p3, c3[0][0], c3[0][1], c3[1][0], c3[1][1], col, fs.blend);
        };
        auto phaseOf = [&](const Particle& p, float rate, bool fit, bool fps) {
            if (fit) return p.age / std::max(p.life, 1e-4f);
            int seq = (int)p.seq;
            float nfr = 1;
            if (d.sheet && seq >= 0 && seq < (int)d.sheet->seqs.size()) nfr = (float)std::max<size_t>(1, d.sheet->seqs[(size_t)seq].frames.size());
            return fps ? p.age * rate / nfr : p.age * rate;
        };
        size_t quads = 0;
        if (r.fn == Fn::RenderRope) {
            // strip through the particles in creation order (ids ascend through the array)
            const auto& ps = in.ps;
            float vacc = 0;
            for (size_t k = 0; k + 1 < ps.size() && quads < kMaxQuads; k++) {
                const Particle& a = ps[k]; const Particle& b = ps[k + 1];
                Vec3 seg = b.pos - a.pos; float len = length(seg);
                if (len < 1e-3f) continue;
                Vec3 mid = (a.pos + b.pos) * 0.5f;
                Vec3 side = normalize(cross(seg, mid - eye));
                if (length(side) < 0.5f) continue;
                float v0 = vacc / std::max(r.f[0] * 16.f, 1e-3f) + in.time * r.f[1] / 64.f;
                vacc += len;
                float v1 = vacc / std::max(r.f[0] * 16.f, 1e-3f) + in.time * r.f[1] / 64.f;
                float ca[4] = {a.color.x, a.color.y, a.color.z, std::clamp(a.alpha, 0.f, 1.f)};
                FrameSel fs; fs.a = {0, v0, 1, v1}; fs.b = fs.a;
                Vec3 sa = side * a.radius, sb = side * b.radius;
                quad(a.pos - sa, a.pos + sa, b.pos + sb, b.pos - sb, fs, ca);
                quads++;
            }
        } else {
            for (uint32_t k : idx) {
                if (quads >= kMaxQuads) break;
                const Particle& p = in.ps[k];
                float a = std::clamp(p.alpha, 0.f, 1.f);
                if (a <= 0.f || p.radius <= 0.f) continue;
                if (dot(cn, p.pos) + p.radius < clip.w) continue;
                float col[4] = {p.color.x, p.color.y, p.color.z, a};
                if (r.fn == Fn::RenderTrail) {
                    float sp = length(p.vel);
                    if (sp < 1e-3f) continue;
                    Vec3 dir = p.vel / sp;
                    float len = sp * p.trail;
                    if (r.f[1] > 0 && p.age < r.f[1]) len *= p.age / r.f[1];
                    len = std::clamp(len, r.f[3], r.f[2]);
                    Vec3 tail = p.pos - dir * len;
                    Vec3 side = normalize(cross(dir, p.pos - eye));
                    if (length(side) < 0.5f) continue;
                    side = side * p.radius;
                    FrameSel fs = selectFrame(d.sheet.get(), (int)p.seq, phaseOf(p, r.f[0], r.i[0], false));
                    // head at v0, tail at v1
                    quad(tail - side, tail + side, p.pos + side, p.pos - side, fs, col);
                    quads++;
                    continue;
                }
                Vec3 R = right, U = up;
                float roll = p.roll;
                bool fps = false, fit = false; float rate = 0.1f;
                if (r.fn == Fn::RenderSprites) {
                    rate = r.f[0]; fit = r.i[0]; fps = r.i[2];
                    switch (r.i[1]) {
                    case 1: {   // screen-aligned, rotating about world z
                        Vec3 toEye = eye - p.pos; toEye.z = 0;
                        if (length(toEye) > 1e-3f) { Vec3 n = normalize(toEye); R = normalize(cross(Vec3{0, 0, 1}, n)); U = {0, 0, 1}; }
                        break;
                    }
                    case 2: R = {1, 0, 0}; U = {0, 1, 0}; break;   // lying in the world XY plane
                    case 3: case 4: {   // aligned to the particle normal (velocity when moving)
                        Vec3 n = length(p.vel) > 1e-3f ? normalize(p.vel) : normalize(p.normal);
                        Vec3 t = std::fabs(n.z) < 0.99f ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
                        R = normalize(cross(t, n)); U = cross(n, R);
                        break;
                    }
                    default: break;
                    }
                } else if (r.fn == Fn::RenderScreenVelRotate) {
                    Vec3 v = p.vel;
                    float sx = dot(v, right), sy = dot(v, up);
                    if (sx * sx + sy * sy > 1e-6f) roll = std::atan2(sy, sx) + deg2rad(r.f[1]);
                    roll += deg2rad(r.f[0]) * p.age;
                }
                float cr = std::cos(roll), sr = std::sin(roll);
                Vec3 R2 = (R * cr + U * sr) * p.radius, U2 = (U * cr - R * sr) * p.radius;
                FrameSel fs = selectFrame(d.sheet.get(), (int)p.seq, phaseOf(p, rate, fit, fps));
                quad(p.pos - R2 - U2, p.pos + R2 - U2, p.pos + R2 + U2, p.pos - R2 + U2, fs, col);
                quads++;
            }
        }
        if (verts_.empty()) continue;
        rhi::RenderState st = base;
        st.depthWrite = false;
        st.blend = d.additive ? rhi::Blend::Additive : rhi::Blend::Alpha;
        D.setState(st);
        D.setTexture(0, d.mat && d.mat->base ? d.mat->base : (ms_ ? ms_->whiteTex() : rhi::dev().white()));
        struct { float params[4]; int32_t flags[4]; } u{};
        u.params[0] = d.overbright; u.params[1] = d.addSelf; u.params[2] = d.mat ? d.mat->alpha : 1.f;
        u.flags[0] = d.additive ? 1 : 0; u.flags[1] = d.blendFrames && d.sheet ? 1 : 0;
        D.setUniforms(1, &u, sizeof u);
        D.drawTransient(verts_.data(), verts_.size() * sizeof(float), (int)(verts_.size() / 12));
        stats_.drawn += (int)quads;
    }
}

} // namespace rf
