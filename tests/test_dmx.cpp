// DMX reader + VTF sheet tests: binary round trips (encodings 1-5, every attribute type, arrays, element refs),
// keyvalues2 text, truncation/mutation fuzz (built with ASan/UBSan where available), and optionally the
// procedural .pcf / sheet files from tools/make_test_particles.py (argv[1] = its output dir).
#include "formats/dmx.h"
#include "formats/vtf_sheet.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace rf;
using namespace rf::dmx;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

// ------------------------------------------------------------------------------------------- tiny writer (test only)
namespace {
struct W {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void i16(int v) { u8((uint8_t)(v & 255)); u8((uint8_t)((v >> 8) & 255)); }
    void i32(int32_t v) { for (int k = 0; k < 4; k++) u8((uint8_t)(((uint32_t)v >> (8 * k)) & 255)); }
    void f32(float f) { int32_t i; std::memcpy(&i, &f, 4); i32(i); }
    void str(const std::string& s) { b.insert(b.end(), s.begin(), s.end()); u8(0); }
};

struct TAttr { std::string name; int type; bool array; std::vector<int32_t> ints; std::vector<float> floats;
               std::vector<std::string> strs; std::vector<uint8_t> bytes; std::string externalGuid; };
struct TElem { std::string type, name; uint8_t guid[16]; std::vector<TAttr> attrs; };

int comps(int t) { return t == 8 || t == 11 || t == 13 ? 4 : t == 9 ? 2 : t == 10 || t == 12 ? 3 : t == 14 ? 16 : 1; }

std::vector<uint8_t> writeBinary(const std::vector<TElem>& es, int ver) {
    std::vector<std::string> dict;
    auto idx = [&](const std::string& s) {
        for (size_t i = 0; i < dict.size(); i++) if (dict[i] == s) return (int)i;
        dict.push_back(s); return (int)dict.size() - 1;
    };
    for (auto& e : es) {
        idx(e.type);
        if (ver >= 4) idx(e.name);
        for (auto& a : e.attrs) { idx(a.name); if (ver >= 4 && a.type == 5 && !a.array) idx(a.strs[0]); }
    }
    W w;
    std::string hdr = "<!-- dmx encoding binary " + std::to_string(ver) + " format pcf 2 -->\n";
    w.b.assign(hdr.begin(), hdr.end()); w.u8(0);
    auto si = [&](const std::string& s) { int i = idx(s); if (ver >= 5) w.i32(i); else w.i16(i); };
    auto name = [&](const std::string& s, bool viaDict) { if (viaDict) si(s); else w.str(s); };
    if (ver >= 2) { if (ver >= 4) w.i32((int)dict.size()); else w.i16((int)dict.size()); for (auto& s : dict) w.str(s); }
    w.i32((int)es.size());
    for (auto& e : es) { name(e.type, ver >= 2); name(e.name, ver >= 4); for (uint8_t g : e.guid) w.u8(g); }
    for (auto& e : es) {
        w.i32((int)e.attrs.size());
        for (auto& a : e.attrs) {
            name(a.name, ver >= 2);
            w.u8((uint8_t)(a.type + (a.array ? 14 : 0)));
            size_t n = a.type == 5 ? a.strs.size() : a.type == 6 ? 1 : (a.type == 1 || a.type == 2 || a.type == 4 || a.type == 8) ? a.ints.size() / comps(a.type) : a.floats.size() / comps(a.type);
            if (a.type == 7 && ver < 3) n = 1;   // object id
            if (a.array) w.i32((int)n);
            for (size_t k = 0; k < n; k++) {
                switch (a.type) {
                case 1: w.i32(a.ints[k]); if (a.ints[k] == -2) w.str(a.externalGuid); break;
                case 2: w.i32(a.ints[k]); break;
                case 4: w.u8((uint8_t)a.ints[k]); break;
                case 8: for (int c = 0; c < 4; c++) w.u8((uint8_t)a.ints[k * 4 + c]); break;
                case 3: w.f32(a.floats[k]); break;
                case 7: if (ver >= 3) w.i32((int32_t)std::lround(a.floats[k] * 10000)); else for (uint8_t g : a.bytes) w.u8(g); break;
                case 5: if (ver >= 4 && !a.array) si(a.strs[k]); else w.str(a.strs[k]); break;
                case 6: w.i32((int)a.bytes.size()); for (uint8_t x : a.bytes) w.u8(x); break;
                default: for (int c = 0; c < comps(a.type); c++) w.f32(a.floats[k * comps(a.type) + c]); break;
                }
            }
        }
    }
    return w.b;
}

TAttr A(const std::string& n, int t, bool arr = false) { TAttr a; a.name = n; a.type = t; a.array = arr; return a; }

std::vector<TElem> sampleDoc(int ver) {
    std::vector<TElem> es(4);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 16; k++) es[i].guid[k] = (uint8_t)(i * 31 + k * 7);
    es[0].type = "DmElement"; es[0].name = "untitled";
    es[1].type = "DmeParticleSystemDefinition"; es[1].name = "rf_alpha";
    es[2].type = "DmeParticleOperator"; es[2].name = "Movement Basic";
    es[3].type = "DmeParticleSystemDefinition"; es[3].name = "rf_beta";
    { TAttr a = A("particleSystemDefinitions", 1, true); a.ints = {1, 3, -1}; es[0].attrs.push_back(a); }
    { TAttr a = A("external", 1); a.ints = {-2}; a.externalGuid = "01234567-89ab-cdef-0123-456789abcdef"; es[0].attrs.push_back(a); }
    { TAttr a = A("max_particles", 2); a.ints = {123}; es[1].attrs.push_back(a); }
    { TAttr a = A("radius", 3); a.floats = {4.5f}; es[1].attrs.push_back(a); }
    { TAttr a = A("Sort particles", 4); a.ints = {1}; es[1].attrs.push_back(a); }
    { TAttr a = A("material", 5); a.strs = {"particle/rf_spark.vmt"}; es[1].attrs.push_back(a); }
    { TAttr a = A("blob", 6); a.bytes = {0, 1, 2, 250, 255}; es[1].attrs.push_back(a); }
    if (ver >= 3) { TAttr a = A("duration", 7); a.floats = {1.25f}; es[1].attrs.push_back(a); }
    else { TAttr a = A("oid", 7); for (int k = 0; k < 16; k++) a.bytes.push_back((uint8_t)(200 + k)); es[1].attrs.push_back(a); }
    { TAttr a = A("color", 8); a.ints = {255, 128, 7, 200}; es[1].attrs.push_back(a); }
    { TAttr a = A("v2", 9); a.floats = {1, 2}; es[1].attrs.push_back(a); }
    { TAttr a = A("v3", 10); a.floats = {1, 2, 3}; es[1].attrs.push_back(a); }
    { TAttr a = A("v4", 11); a.floats = {1, 2, 3, 4}; es[1].attrs.push_back(a); }
    { TAttr a = A("ang", 12); a.floats = {10, 20, 30}; es[1].attrs.push_back(a); }
    { TAttr a = A("q", 13); a.floats = {0, 0, 0, 1}; es[1].attrs.push_back(a); }
    { TAttr a = A("m", 14); for (int k = 0; k < 16; k++) a.floats.push_back((float)k); es[1].attrs.push_back(a); }
    { TAttr a = A("operators", 1, true); a.ints = {2}; es[1].attrs.push_back(a); }
    { TAttr a = A("ints", 2, true); a.ints = {1, -2, 3}; es[1].attrs.push_back(a); }
    { TAttr a = A("floats", 3, true); a.floats = {0.5f, -1}; es[1].attrs.push_back(a); }
    { TAttr a = A("bools", 4, true); a.ints = {0, 1, 1}; es[1].attrs.push_back(a); }
    { TAttr a = A("strings", 5, true); a.strs = {"a", "", "longer string"}; es[1].attrs.push_back(a); }
    { TAttr a = A("colors", 8, true); a.ints = {1, 2, 3, 4, 5, 6, 7, 8}; es[1].attrs.push_back(a); }
    { TAttr a = A("vecs", 10, true); a.floats = {1, 2, 3, 4, 5, 6}; es[1].attrs.push_back(a); }
    if (ver >= 3) { TAttr a = A("times", 7, true); a.floats = {0.5f, 2.f}; es[1].attrs.push_back(a); }
    { TAttr a = A("functionName", 5); a.strs = {"Movement Basic"}; es[2].attrs.push_back(a); }
    { TAttr a = A("gravity", 10); a.floats = {0, 0, -600}; es[2].attrs.push_back(a); }
    { TAttr a = A("material", 5); a.strs = {"particle/rf_smoke.vmt"}; es[3].attrs.push_back(a); }
    return es;
}

void compareDoc(const Document& d, const std::vector<TElem>& es, int ver) {
    CHECK(d.encoding == "binary"); CHECK(d.encodingVersion == ver); CHECK(d.format == "pcf"); CHECK(d.formatVersion == 2);
    CHECK(d.elements.size() == es.size());
    if (d.elements.size() != es.size()) return;
    for (size_t i = 0; i < es.size(); i++) {
        const Element& e = d.elements[i]; const TElem& t = es[i];
        CHECK(e.type == t.type); CHECK(e.name == t.name); CHECK(std::memcmp(e.guid, t.guid, 16) == 0);
        CHECK(e.attrs.size() == t.attrs.size());
        if (e.attrs.size() != t.attrs.size()) continue;
        for (size_t k = 0; k < t.attrs.size(); k++) {
            const Attribute& a = e.attrs[k]; const TAttr& x = t.attrs[k];
            CHECK(a.name == x.name); CHECK(a.array == x.array);
            AttrType want = x.type == 7 ? (ver >= 3 ? AttrType::Time : AttrType::ObjectId) : (AttrType)x.type;
            CHECK(a.type == want);
            switch (x.type) {
            case 1: { std::vector<int32_t> w = x.ints; for (auto& v : w) if (v < 0) v = -1; CHECK(a.ints == w); break; }
            case 2: case 4: case 8: CHECK(a.ints == x.ints); break;
            case 5: CHECK(a.strings == x.strs); break;
            case 6: CHECK(a.bytes == x.bytes); break;
            case 7: if (ver >= 3) { CHECK(a.floats.size() == x.floats.size()); for (size_t q = 0; q < a.floats.size() && q < x.floats.size(); q++) CHECK(std::fabs(a.floats[q] - x.floats[q]) < 1e-4f); }
                    else CHECK(a.bytes == x.bytes);
                    break;
            default: CHECK(a.floats == x.floats); break;
            }
        }
    }
    // typed getters
    const Element& def = d.elements[1];
    CHECK(d.getInt(def, "max_particles") == 123);
    CHECK(d.getFloat(def, "max_particles") == 123.f);
    CHECK(d.getFloat(def, "RADIUS") == 4.5f);   // case-insensitive fallback
    CHECK(d.getBool(def, "sort particles"));
    CHECK(d.getString(def, "material") == "particle/rf_spark.vmt");
    uint8_t c[4]; CHECK(d.getColor(def, "color", c) && c[0] == 255 && c[1] == 128 && c[2] == 7 && c[3] == 200);
    float v[3]; CHECK(d.getVec(def, "v3", v, 3) && v[2] == 3.f);
    CHECK(d.getVec(def, "radius", v, 3) && v[1] == 4.5f);   // scalar broadcast
    auto ops = d.getElementArray(def, "operators");
    CHECK(ops.size() == 1 && ops[0]->name == "Movement Basic" && d.getString(*ops[0], "functionName") == "Movement Basic");
    CHECK(d.getElementArray(d.elements[0], "particleSystemDefinitions").size() == 2);   // null skipped
    CHECK(d.getElement(d.elements[0], "external") == nullptr);
    CHECK(d.getInt(def, "missing", 7) == 7);
}

uint32_t g_rng = 12345;
uint32_t rnd() { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return g_rng; }

int fuzz(const std::vector<uint8_t>& src, int mutations) {
    int parsed = 0;
    Document d; std::string err;
    for (size_t n = 0; n < src.size(); n++) {   // every truncation
        if (parse(src.data(), n, d, err)) parsed++;
    }
    for (int it = 0; it < mutations; it++) {   // random byte edits (header kept mostly intact)
        std::vector<uint8_t> m = src;
        int edits = 1 + (int)(rnd() % 4);
        for (int k = 0; k < edits; k++) {
            size_t at = 40 + rnd() % (m.size() - 40);
            switch (rnd() % 4) {
            case 0: m[at] = (uint8_t)rnd(); break;
            case 1: m[at] = 0xFF; break;
            case 2: m[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
            default: m.resize(at); break;
            }
            if (m.size() <= 41) break;
        }
        std::vector<uint8_t> exact(m.begin(), m.end());   // exact-size heap copy: ASan catches overreads
        if (parse(exact.data(), exact.size(), d, err)) parsed++;
    }
    return parsed;
}

std::vector<uint8_t> readFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ------------------------------------------------------------------------------------------- VTF sheet
std::vector<uint8_t> sheetVtf(bool withTotal, int ver) {
    W s;
    s.i32(ver); s.i32(2);
    for (int q = 0; q < 2; q++) {
        s.i32(q == 0 ? 0 : 3); s.i32(q); s.i32(3);
        if (withTotal) s.f32(3.f);
        for (int f = 0; f < 3; f++) {
            s.f32(1.f);
            for (int smp = 0; smp < (ver ? 4 : 1); smp++) { s.f32(f / 3.f); s.f32(0); s.f32((f + 1) / 3.f); s.f32(1); }
        }
    }
    W v;
    v.b = {'V', 'T', 'F', 0}; v.i32(7); v.i32(3); v.i32(96);
    while (v.b.size() < 68) v.u8(0);
    v.i32(2); while (v.b.size() < 80) v.u8(0);
    v.u8(0x10); v.u8(0); v.u8(0); v.u8(0); v.i32(96);
    v.u8(0x30); v.u8(0); v.u8(0); v.u8(0); v.i32((int)(96 + 4 + s.b.size()));
    v.i32((int)s.b.size()); v.b.insert(v.b.end(), s.b.begin(), s.b.end());
    for (int k = 0; k < 64; k++) v.u8(0);
    return v.b;
}
} // namespace

int main(int argc, char** argv) {
    // binary round trips
    for (int ver = 1; ver <= 5; ver++) {
        auto es = sampleDoc(ver);
        auto bin = writeBinary(es, ver);
        Document d; std::string err;
        bool ok = parse(bin.data(), bin.size(), d, err);
        if (!ok) std::printf("encoding %d: %s\n", ver, err.c_str());
        CHECK(ok);
        if (ok) compareDoc(d, es, ver);
        int p = fuzz(bin, 3000);
        std::printf("encoding %d: %zu bytes, fuzz parsed %d inputs without error\n", ver, bin.size(), p);
    }
    // bad element reference
    {
        auto es = sampleDoc(5);
        es[1].attrs.back().ints.clear();
        TAttr a = A("bad", 1); a.ints = {99}; es[2].attrs.push_back(a);
        auto bin = writeBinary(es, 5);
        Document d; std::string err;
        CHECK(!parse(bin.data(), bin.size(), d, err));
    }
    // header problems
    {
        Document d; std::string err;
        const char* h = "<!-- dmx encoding binary 9 format pcf 1 -->\n";
        CHECK(!parse((const uint8_t*)h, std::strlen(h) + 1, d, err));
        const char* g = "garbage garbage garbage";
        CHECK(!parse((const uint8_t*)g, std::strlen(g), d, err));
        CHECK(!parse(nullptr, 0, d, err));
    }
    // keyvalues2 text
    {
        const char* t =
            "<!-- dmx encoding keyvalues2 1 format pcf 1 -->\n"
            "\"DmElement\"\n{\n \"id\" \"elementid\" \"00000000-0000-0000-0000-000000000001\"\n \"name\" \"string\" \"untitled\"\n"
            " \"particleSystemDefinitions\" \"element_array\" [ \"element\" \"00000000-0000-0000-0000-000000000002\" ]\n}\n"
            "\"DmeParticleSystemDefinition\"\n{\n \"id\" \"elementid\" \"00000000-0000-0000-0000-000000000002\"\n"
            " \"name\" \"string\" \"rf_text\"\n \"max_particles\" \"int\" \"77\"\n \"color\" \"color\" \"1 2 3 4\"\n"
            " \"radius\" \"float\" \"2.5\"\n \"operators\" \"element_array\" [\n  \"DmeParticleOperator\" {\n"
            "   \"name\" \"string\" \"Movement Basic\"\n   \"functionName\" \"string\" \"Movement Basic\"\n"
            "   \"gravity\" \"vector3\" \"0 0 -100\"\n  }\n ]\n}\n";
        Document d; std::string err;
        bool ok = parse((const uint8_t*)t, std::strlen(t), d, err);
        if (!ok) std::printf("kv2: %s\n", err.c_str());
        CHECK(ok);
        if (ok) {
            auto defs = d.getElementArray(*d.root(), "particleSystemDefinitions");
            CHECK(defs.size() == 1);
            if (!defs.empty()) {
                CHECK(defs[0]->name == "rf_text"); CHECK(d.getInt(*defs[0], "max_particles") == 77);
                auto ops = d.getElementArray(*defs[0], "operators");
                CHECK(ops.size() == 1);
                float g[3]; CHECK(!ops.empty() && d.getVec(*ops[0], "gravity", g, 3) && g[2] == -100.f);
            }
        }
        std::vector<uint8_t> tv(t, t + std::strlen(t));
        fuzz(tv, 2000);
    }
    // VTF sheets: both sequence layouts, versions 0 and 1, truncations
    for (int ver = 0; ver <= 1; ver++)
        for (int total = 0; total <= 1; total++) {
            auto v = sheetVtf(total != 0, ver);
            SpriteSheet s;
            CHECK(parseVtfSheet(v.data(), v.size(), s));
            CHECK(s.seqs.size() == 4);   // sequence numbers 0 and 3
            CHECK(s.samples == (ver ? 4 : 1));
            if (s.seqs.size() == 4) {
                CHECK(s.seqs[0].frames.size() == 3 && !s.seqs[0].clamp);
                CHECK(s.seqs[1].frames.empty());
                CHECK(s.seqs[3].frames.size() == 3 && s.seqs[3].clamp && std::fabs(s.seqs[3].total - 3.f) < 1e-5f);
                CHECK(std::fabs(s.seqs[0].frames[1].rect[0][0] - 1 / 3.f) < 1e-6f);
            }
            for (size_t n = 0; n < v.size(); n++) { std::vector<uint8_t> c(v.begin(), v.begin() + (long)n); parseVtfSheet(c.data(), c.size(), s); }
            for (int it = 0; it < 2000; it++) {
                std::vector<uint8_t> m = v; m[rnd() % m.size()] = (uint8_t)rnd();
                parseVtfSheet(m.data(), m.size(), s);
            }
        }
    // generated test pack
    if (argc > 1) {
        std::string dir = argv[1];
        std::vector<std::string> names[6];
        for (int ver = 2; ver <= 5; ver++) {
            auto data = readFile(dir + "/particles/rf_test_v" + std::to_string(ver) + ".pcf");
            Document d; std::string err;
            bool ok = parse(data.data(), data.size(), d, err);
            if (!ok) std::printf("rf_test_v%d.pcf: %s\n", ver, err.c_str());
            CHECK(ok);
            std::vector<std::string>& n = names[ver];
            for (const Element& e : d.elements)
                if (e.type == "DmeParticleSystemDefinition") {
                    n.push_back(e.name);
                    for (const char* list : {"emitters", "initializers", "operators", "renderers"})
                        for (const Element* o : d.getElementArray(e, list)) n.push_back(std::string(list) + ":" + d.getString(*o, "functionName"));
                    for (const Element* c : d.getElementArray(e, "children")) {
                        const Element* ce = d.getElement(*c, "child");
                        n.push_back("child:" + (ce ? ce->name : std::string("?")) + "@" + std::to_string(d.getFloat(*c, "delay")));
                    }
                }
            CHECK(n.size() > 40);
            if (ver > 2) CHECK(n == names[2]);
            fuzz(data, 500);
        }
        std::printf("generated pack: %zu definition/operator entries per encoding\n", names[2].size());
        auto vtf = readFile(dir + "/materials/particle/rf_sheet.vtf");
        SpriteSheet s;
        CHECK(parseVtfSheet(vtf.data(), vtf.size(), s));
        CHECK(s.seqs.size() == 2 && s.seqs[0].frames.size() == 4 && s.seqs[1].frames.size() == 4);
        auto plain = readFile(dir + "/materials/particle/rf_spark.vtf");
        CHECK(!parseVtfSheet(plain.data(), plain.size(), s));
    }
    std::printf(g_fail ? "test_dmx: %d FAILURES\n" : "test_dmx: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
