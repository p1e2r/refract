// Tests for the MDL/VVD/VTX reader using procedurally generated models (tools/make_test_model.py).
#include "formats/mdl.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>

using namespace rf;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

// In-memory mount to allow truncation fuzzing.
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

static size_t triCount(const MdlModel& m) { size_t n = 0; for (auto& me : m.meshes) n += me.indices.size() / 3; return n; }

int main() {
    const std::string dir = "/tmp/refract_test_model_mdl";
    if (std::system(("python3 tools/make_test_model.py " + dir + " > /dev/null").c_str()) != 0) {
        std::printf("FAIL: could not run make_test_model.py (run from repo root)\n");
        return 1;
    }
    Vfs vfs;
    vfs.add(mountDirectory(dir), "test");

    for (int two = 0; two < 2; two++) {
        std::string path = two ? "models/test/box2.mdl" : "Models/Test/Box.mdl";
        MdlModel m; std::string err;
        bool ok = loadMdl(vfs, path, m, err);
        if (!ok) std::printf("err: %s\n", err.c_str());
        CHECK(ok);
        if (!ok) continue;
        CHECK(m.version == 49);
        CHECK(m.vertices.size() == 72);
        CHECK(triCount(m) == 36);
        CHECK(m.meshes.size() == 2);
        CHECK(m.meshes[0].material == 0 && m.meshes[0].indices.size() == 4 * 3);
        CHECK(m.meshes[1].material == 1 && m.meshes[1].indices.size() == 32 * 3);
        for (auto& me : m.meshes) for (auto i : me.indices) CHECK(i < m.vertices.size());
        CHECK(m.materials.size() == 2);
        CHECK(m.materials.size() == 2 && m.materials[0] == "models/test/box_top" && m.materials[1] == "models/test/box_side");
        CHECK(m.skins.size() == 2 && m.skins[0] == (std::vector<int>{0, 1}) && m.skins[1] == (std::vector<int>{1, 0}));
        CHECK(m.bones.size() == (two ? 2u : 1u));
        CHECK(m.isStatic() == !two);
        CHECK(m.bones[0].name == "root" && m.bones[0].parent == -1);
        if (two) { CHECK(m.bones[1].name == "top" && m.bones[1].parent == 0 && std::fabs(m.bones[1].pos.z - 8) < 1e-5f); }
        CHECK(m.sequences.size() == 1 && m.sequences[0] == "idle");
        Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
        for (auto& v : m.vertices) { Vec3 p{v.pos[0], v.pos[1], v.pos[2]}; lo = vmin(lo, p); hi = vmax(hi, p); }
        CHECK(std::fabs(lo.x + 16) < 1e-4f && std::fabs(hi.x - 16) < 1e-4f);
        CHECK(std::fabs(lo.y + 16) < 1e-4f && std::fabs(hi.y - 16) < 1e-4f);
        CHECK(std::fabs(lo.z + 24) < 1e-4f && std::fabs(hi.z - 24) < 1e-4f);
        CHECK(m.hullMax.z == 24.f && m.hullMin.x == -16.f);
        CHECK(m.vertices[0].tangent[0] == 1.f && m.vertices[0].tangent[3] == 1.f);
        if (two) {
            int two_b = 0; for (auto& v : m.vertices) if (v.numBones == 2) two_b++;
            CHECK(two_b > 0);
        }
    }

    // missing vtx / bad checksum
    {
        MdlModel m; std::string err;
        CHECK(!loadMdl(vfs, "models/test/nope.mdl", m, err) && !err.empty());
    }

    // Truncation fuzz + byte-flip fuzz
    const char* names[3] = {"models/test/box2.mdl", "models/test/box2.vvd", "models/test/box2.dx90.vtx"};
    Bytes orig[3];
    for (int i = 0; i < 3; i++) orig[i] = slurp(dir + "/" + names[i]);
    int rejected = 0, tried = 0;
    for (int which = 0; which < 3; which++) {
        size_t n = orig[which].size();
        for (size_t len = 0; len < n; len += (n > 600 ? 7 : 1)) {
            auto mm = std::make_unique<MemMount>();
            for (int i = 0; i < 3; i++) {
                mm->files[names[i]] = orig[i];
                if (i == which) mm->files[names[i]].resize(len);
            }
            Vfs v; v.add(std::move(mm), "mem");
            MdlModel m; std::string err;
            tried++;
            if (!loadMdl(v, "models/test/box2.mdl", m, err)) { rejected++; CHECK(!err.empty()); }
        }
    }
    CHECK(rejected > 0 && rejected >= tried - 1);  // only the 2 trailing alignment-pad bytes of the mdl may be cut
    std::srand(1234);
    for (int it = 0; it < 4000; it++) {
        int which = std::rand() % 3;
        auto mm = std::make_unique<MemMount>();
        for (int i = 0; i < 3; i++) mm->files[names[i]] = orig[i];
        auto& b = mm->files[names[which]];
        int flips = 1 + std::rand() % 4;
        for (int k = 0; k < flips; k++) b[size_t(std::rand()) % b.size()] = uint8_t(std::rand());
        Vfs v; v.add(std::move(mm), "mem");
        MdlModel m; std::string err;
        bool ok = loadMdl(v, "models/test/box2.mdl", m, err);   // must not crash; result may be either
        if (ok) for (auto& me : m.meshes) for (auto i : me.indices) CHECK(i < m.vertices.size());
    }

    std::printf(g_fail ? "FAILED (%d)\n" : "all mdl tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
