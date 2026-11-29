// Skeletal animation tests: sequences, animation descs, RLE/raw bone tracks, sections, external .ani blocks,
// blend grids, bodygroups and pose evaluation, on the original procedural hinge model from
// tools/make_test_model.py (build_hinge) - checked against analytic values.
#include "formats/mdl.h"
#include "formats/mdl_anim.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>

using namespace rf;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)
#define NEAR(a, b, eps) do { double _a = (a), _b = (b); if (!(std::fabs(_a - _b) <= (eps))) { \
    std::printf("FAIL %s:%d: %s = %.6f, expected %.6f\n", __FILE__, __LINE__, #a, _a, _b); g_fail++; } } while (0)

class MemMount : public Mount {
public:
    std::map<std::string, Bytes> files;
    std::optional<Bytes> read(const std::string& p) override {
        auto it = files.find(p); if (it == files.end()) return std::nullopt; return it->second;
    }
    bool exists(const std::string& p) override { return files.count(p) != 0; }
    void list(const std::string&, const std::string&, std::vector<std::string>&) override {}
};

static Bytes slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static const double kPiD = 3.14159265358979323846;
// analytic content of build_hinge()
static double openAngle(double f) { return -0.5 * kPiD * f / 30.0; }
static double openLift(double f) { return 4.0 * f / 30.0; }
static double closeAngle(double f) { return -0.5 * kPiD * (1.0 - std::min(f, 24.0) / 24.0); }

// Angle of a quaternion that should be a pure rotation about `axis` (signed).
static double angleAbout(Quat q, Vec3 axis) {
    double s = q.x * axis.x + q.y * axis.y + q.z * axis.z;
    return 2.0 * std::atan2(s, (double)q.w);
}

static void checkLidSkin(const MdlModel& m, const MdlPose& pose, double angle, double lift, const char* what) {
    std::vector<Mat34> world; std::vector<float> pal;
    boneToWorld(m.bones, pose, world);
    skinningMatrices(m.bones, world, pal);
    // lid far top edge (32, 0, 12) in the bind pose -> rotate about the hinge (0,0,8+lift) by Ry(angle)
    Mat34 s1 = Mat34::fromArray(&pal[12]);
    Vec3 p = s1.point({32, 0, 12});
    double x = 32, z = 4;
    double ex = x * std::cos(angle) + z * std::sin(angle), ez = -x * std::sin(angle) + z * std::cos(angle) + 8 + lift;
    if (std::fabs(p.x - ex) > 2e-2 || std::fabs(p.z - ez) > 2e-2 || std::fabs(p.y) > 1e-3) {
        std::printf("FAIL %s: lid tip (%.3f %.3f %.3f) expected (%.3f 0 %.3f)\n", what, p.x, p.y, p.z, ex, ez);
        g_fail++;
    }
    // base bone stays put
    Mat34 s0 = Mat34::fromArray(&pal[0]);
    Vec3 b = s0.point({16, 16, 8});
    NEAR(b.x, 16, 1e-4); NEAR(b.y, 16, 1e-4); NEAR(b.z, 8, 1e-4);
}

int main() {
    // ---- packed decoders
    NEAR(halfToFloat(0x3c00), 1.0, 0); NEAR(halfToFloat(0xc000), -2.0, 0); NEAR(halfToFloat(0x3555), 0.333251953125, 0);
    NEAR(halfToFloat(0x0001), 5.960464477539063e-08, 1e-15);
    {
        const uint8_t id48[6] = {0x00, 0x80, 0x00, 0x80, 0x00, 0x40};   // x=y=z=0, w=+1
        Quat q = decodeQuat48(id48);
        NEAR(q.x, 0, 1e-6); NEAR(q.y, 0, 1e-6); NEAR(q.z, 0, 1e-6); NEAR(q.w, 1, 1e-6);
        const uint8_t neg48[6] = {0x00, 0x80, 0x00, 0x80, 0x00, 0xC0};  // wneg bit
        NEAR(decodeQuat48(neg48).w, -1, 1e-6);
        // Quaternion64: z = 0.5 -> bits = 0.5*1048576.5 + 1048576
        uint64_t zb = (uint64_t)std::llround(0.5 * 1048576.5 + 1048576.0);
        uint64_t v = 1048576ull | (1048576ull << 21) | (zb << 42);
        uint8_t b64[8]; for (int i = 0; i < 8; i++) b64[i] = uint8_t(v >> (8 * i));
        Quat q2 = decodeQuat64(b64);
        NEAR(q2.x, 0, 1e-6); NEAR(q2.z, 0.5, 1e-6); NEAR(q2.w, std::sqrt(0.75), 1e-6);
    }
    {
        // euler -> quat convention: (0, pitch, 0) is a rotation about +Y
        Quat q = quatFromEuler({0, 0.3f, 0});
        NEAR(angleAbout(q, {0, 1, 0}), 0.3, 1e-6);
        Quat r = quatFromEuler({0.2f, 0.3f, 0.4f});
        Quat e = quatMul(quatFromAxisAngle({0, 0, 1}, 0.4f), quatMul(quatFromAxisAngle({0, 1, 0}, 0.3f), quatFromAxisAngle({1, 0, 0}, 0.2f)));
        NEAR(r.x, e.x, 1e-6); NEAR(r.y, e.y, 1e-6); NEAR(r.z, e.z, 1e-6); NEAR(r.w, e.w, 1e-6);
    }

    const std::string dir = "/tmp/refract_test_model_anim";
    if (std::system(("python3 tools/make_test_model.py " + dir + " > /dev/null").c_str()) != 0) {
        std::printf("FAIL: could not run make_test_model.py (run from repo root)\n");
        return 1;
    }
    Vfs vfs;
    vfs.add(mountDirectory(dir), "test");
    MdlModel m; std::string err;
    bool ok = loadMdl(vfs, "models/test/hinge.mdl", m, err);
    if (!ok) std::printf("err: %s\n", err.c_str());
    CHECK(ok);
    if (!ok) { std::printf("FAILED\n"); return 1; }

    // ---- structure
    CHECK(m.bones.size() == 2 && m.bones[1].name == "lid" && m.bones[1].parent == 0);
    NEAR(m.bones[1].rotScale.y, kPiD / 32768.0, 1e-9);
    CHECK(m.bodyParts.size() == 2);
    CHECK(m.bodyParts.size() == 2 && m.bodyParts[1].name == "knob" && m.bodyParts[1].models.size() == 2 && m.bodyParts[1].base == 1);
    CHECK(m.bodyParts.size() == 2 && m.bodyParts[1].models[0] == "blank" && m.bodyParts[1].models[1] == "knob");
    CHECK(m.meshes.size() == 3);
    if (m.meshes.size() == 3) {
        CHECK(m.meshes[0].bodyPart == 0 && m.meshes[1].bodyPart == 0 && m.meshes[2].bodyPart == 1 && m.meshes[2].model == 1);
        CHECK(m.meshes[2].indices.size() == 36);
        for (auto i : m.meshes[2].indices) CHECK(i >= 48 && i < 72);   // knob vertices
    }
    CHECK(m.bodyPartModel(0, 1) == 0 && m.bodyPartModel(1, 1) == 1 && m.bodyPartModel(2, 1) == 0 && m.bodyPartModel(1, 0) == 0);
    int twoWeights = 0; for (auto& v : m.vertices) if (v.numBones == 2) { twoWeights++; NEAR(v.weight[0], 0.5, 1e-6); }
    CHECK(twoWeights == 12);   // lid vertices on the hinge edge x = 0 (4 face + 2x4 shared with the side faces)

    CHECK(m.anim != nullptr);
    if (!m.anim) { std::printf("FAILED (%d)\n", g_fail); return 1; }
    const MdlAnimSet& A = *m.anim;
    CHECK(A.warnings.empty());
    for (auto& w : A.warnings) std::printf("warning: %s\n", w.c_str());
    CHECK(A.sequences.size() == 4);
    CHECK(A.files.size() == 1 && A.files[0].anims.size() == 5 && A.files[0].ani != nullptr);
    CHECK(A.findSequence("IDLE") == 0 && A.findSequence("act_idle") == 0 && A.findSequence("open") == 1);
    CHECK(A.findSequence("close") == 2 && A.findSequence("nope") == -1 && A.findSequenceContaining("los") == 2);
    CHECK(A.sequences[0].looping() && !A.sequences[1].looping() && A.sequences[0].activity == "ACT_IDLE");
    CHECK(A.sequences[1].numFrames == 31 && A.sequences[1].fps == 30.f);
    NEAR(A.sequences[1].duration(), 1.0, 1e-6);
    CHECK(A.sequences[1].events.size() == 1);
    if (A.sequences[1].events.size() == 1) {
        CHECK(A.sequences[1].events[0].name == "AE_TEST" && A.sequences[1].events[0].options == "hello" && A.sequences[1].events[0].event == 5004);
        NEAR(A.sequences[1].events[0].cycle, 0.5, 1e-6);
    }
    CHECK(A.poseParams.size() == 1 && A.poseParams[0].name == "aim_yaw");
    CHECK(A.sequences[3].groupSize[0] == 2 && A.sequences[3].param[0] == 0 && A.sequences[3].anims == (std::vector<int>{3, 4}));
    CHECK(A.files[0].anims[2].sectionFrames == 10 && A.files[0].anims[2].animBlock == 1);
    CHECK(A.hasMotion());

    // ---- cycle helpers
    bool fin = false;
    NEAR(sequenceCycleAt(A.sequences[1], 0.25f, 1.f, &fin), 0.25, 1e-6); CHECK(!fin);
    NEAR(sequenceCycleAt(A.sequences[1], 0.25f, 2.f), 0.5, 1e-6);
    NEAR(sequenceCycleAt(A.sequences[1], 3.f, 1.f, &fin), 1.0, 0); CHECK(fin);
    NEAR(sequenceCycleAt(A.sequences[0], 3.f), 0.0, 0);   // 1-frame looping idle

    // ---- bind / idle
    MdlPose pose;
    poseSequence(A, 0, 0.5f, pose);
    NEAR(pose.pos[1].z, 8, 1e-6); NEAR(pose.q[1].w, 1, 1e-6);
    checkLidSkin(m, pose, 0, 0, "idle");

    // ---- "open" (inline): RLE with 2 runs (boundary at frame 10), ANIMPOS, raw root quat48 + vector48
    for (double c : {0.0, 0.1, 0.25, 1.0 / 3.0, 0.3 + 1e-3, 0.35, 0.5, 0.7, 0.99, 1.0}) {
        poseSequence(A, 1, float(c), pose);
        double f = c * 30.0;
        NEAR(angleAbout(pose.q[1], {0, 1, 0}), openAngle(f), 2e-4);
        NEAR(pose.pos[1].z, 8 + openLift(f), 4e-3);
        NEAR(pose.pos[0].x, 0, 1e-6); NEAR(pose.q[0].w, 1, 1e-4);
        char what[64]; std::snprintf(what, sizeof what, "open cycle %.3f", c);
        checkLidSkin(m, pose, openAngle(f), openLift(f), what);
    }
    // direct frame access
    {
        MdlPose p; poseBind(A, p);
        CHECK(poseAnim(A, 0, 1, 20.f, p));
        NEAR(angleAbout(p.q[1], {0, 1, 0}), openAngle(20), 1e-4);
        CHECK(!poseAnim(A, 0, 99, 0.f, p) && !poseAnim(A, 3, 0, 0.f, p));
    }

    // ---- "close" (external .ani block, sections of 10 frames, RLE repeats, raw quat64 root)
    for (double f : {0.0, 2.5, 9.0, 9.5, 10.0, 10.5, 15.0, 19.75, 20.0, 23.5, 24.0, 26.0, 29.0, 29.5, 30.0}) {
        poseSequence(A, 2, float(f / 30.0), pose);
        double expect = f <= 24 ? closeAngle(std::floor(f)) + (closeAngle(std::ceil(f)) - closeAngle(std::floor(f))) * (f - std::floor(f)) : 0.0;
        NEAR(angleAbout(pose.q[1], {0, 1, 0}), expect, 2e-4);
        NEAR(pose.pos[1].z, 8, 1e-6);
        char what[64]; std::snprintf(what, sizeof what, "close frame %.2f", f);
        checkLidSkin(m, pose, expect, 0, what);
    }

    // ---- "aim": 2x1 blend grid over pose parameter aim_yaw (-45..45); left = quat64, right = quat48
    {
        float pp = -45; poseSequence(A, 3, 0, pose, &pp);
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), -kPiD / 4, 1e-4);
        pp = 45; poseSequence(A, 3, 0, pose, &pp);
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), kPiD / 4, 1e-4);
        pp = 0; poseSequence(A, 3, 0, pose, &pp);
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), 0, 1e-4);
        poseSequence(A, 3, 0, pose);   // no pose params: default 0
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), 0, 1e-4);
        pp = 22.5f; poseSequence(A, 3, 0, pose, &pp);   // normalized lerp between -45 and +45 at t = 0.75
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), 2 * std::atan(0.5 * std::tan(kPiD / 8)), 1e-4);
        pp = 1000; poseSequence(A, 3, 0, pose, &pp);    // clamped
        NEAR(angleAbout(pose.q[1], {0, 0, 1}), kPiD / 4, 1e-4);
    }

    // ---- missing .ani: model still loads, "close" falls back to the bind pose, "open" still animates
    const char* names[4] = {"models/test/hinge.mdl", "models/test/hinge.vvd", "models/test/hinge.dx90.vtx", "models/test/hinge.ani"};
    Bytes orig[4];
    for (int i = 0; i < 4; i++) orig[i] = slurp(dir + "/" + names[i]);
    {
        auto mm = std::make_unique<MemMount>();
        for (int i = 0; i < 3; i++) mm->files[names[i]] = orig[i];
        for (auto& [k, v] : std::map<std::string, std::string>{{"materials/models/test/hinge_base.vmt", "x"}}) mm->files[k] = Bytes(v.begin(), v.end());
        Vfs v; v.add(std::move(mm), "mem");
        MdlModel m2; std::string e2;
        CHECK(loadMdl(v, "models/test/hinge.mdl", m2, e2));
        CHECK(m2.anim && !m2.anim->warnings.empty() && !m2.anim->files[0].ani);
        if (m2.anim) {
            poseSequence(*m2.anim, 2, 0.f, pose);
            NEAR(angleAbout(pose.q[1], {0, 1, 0}), 0, 1e-6);
            poseSequence(*m2.anim, 1, 1.f, pose);
            NEAR(angleAbout(pose.q[1], {0, 1, 0}), openAngle(30), 2e-4);
        }
    }

    // ---- truncation + byte-flip fuzz over all four files: must never crash; pose output stays finite
    int tried = 0;
    auto evalAll = [&](const MdlModel& mm) {
        if (!mm.anim) return;
        MdlPose p; std::vector<Mat34> w; std::vector<float> pal;
        for (int s = 0; s < (int)mm.anim->sequences.size(); s++) {
            for (float c : {0.f, 0.37f, 1.f}) {
                poseSequence(*mm.anim, s, c, p);
                boneToWorld(mm.bones, p, w);
                skinningMatrices(mm.bones, w, pal);
            }
        }
    };
    for (int which = 0; which < 4; which++) {
        size_t n = orig[which].size();
        for (size_t len = 0; len < n; len += (n > 600 ? 5 : 1)) {
            auto mm = std::make_unique<MemMount>();
            for (int i = 0; i < 4; i++) { mm->files[names[i]] = orig[i]; if (i == which) mm->files[names[i]].resize(len); }
            Vfs v; v.add(std::move(mm), "mem");
            MdlModel m3; std::string e3;
            tried++;
            if (loadMdl(v, "models/test/hinge.mdl", m3, e3)) evalAll(m3);
        }
    }
    std::srand(4321);
    for (int it = 0; it < 6000; it++) {
        int which = std::rand() % 4;
        auto mm = std::make_unique<MemMount>();
        for (int i = 0; i < 4; i++) mm->files[names[i]] = orig[i];
        auto& b = mm->files[names[which]];
        int flips = 1 + std::rand() % 6;
        for (int k = 0; k < flips; k++) b[size_t(std::rand()) % b.size()] = uint8_t(std::rand());
        Vfs v; v.add(std::move(mm), "mem");
        MdlModel m4; std::string e4;
        if (loadMdl(v, "models/test/hinge.mdl", m4, e4)) evalAll(m4);
    }
    CHECK(tried > 100);

    std::printf(g_fail ? "FAILED (%d)\n" : "all mdl anim tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
