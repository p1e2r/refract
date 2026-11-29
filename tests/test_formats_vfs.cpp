// Standalone tests for KeyValues + VFS. Build:
//   g++ -std=c++20 -Wall -Isrc -I<miniz> tests/test_formats_vfs.cpp src/core/vfs.cpp src/formats/keyvalues.cpp <miniz libs>
#include "core/vfs.h"
#include "formats/keyvalues.h"
#include "miniz.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace rf;

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testKV() {
    const std::string vmt =
        "\xEF\xBB\xBF// leading comment\r\n"
        "\"LightmappedGeneric\"\r\n{\r\n"
        "  \"$basetexture\" \"dev/dev_measuregeneric01\"\r\n"
        "  \"$basetexture\" \"x360/tex\" [$X360]\r\n"
        "  $surfaceprop concrete // trailing comment\r\n"
        "  \"$color\" \"{ 255 128 0 }\"\r\n"
        "  \"$alpha\" \"0.5\"\r\n"
        "  \"$flags\" \"3\"\r\n"
        "  \"$win\" \"yes\" [$WIN32]\r\n"
        "  \"$notwin\" \"no\" [!$WIN32]\r\n"
        "  \"$ps\" \"1\" [$PS3]\r\n"
        "  \"Proxies\"\r\n  {\r\n"
        "    \"TextureScroll\" { \"texturescrollvar\" \"$tx\" \"texturescrollrate\" 4 }\r\n"
        "    \"Sine\" { \"resultVar\" \"$a\" }\r\n"
        "  }\r\n"
        "  \"console\" { \"a\" \"b\" } [$X360]\r\n"
        "  \"esc\" \"q\\\"uote\\\\n\"\r\n"
        "}\r\n";
    KV root = parseKeyValues(vmt);
    CHECK(root.isBlock);
    CHECK(root.children.size() == 1);
    const KV* shader = root.find("lightmappedgeneric");
    CHECK(shader && shader->isBlock && shader->key == "LightmappedGeneric");
    if (!shader) return;
    CHECK(shader->get("$BASETEXTURE") == "dev/dev_measuregeneric01");
    int bt = 0;
    for (auto& c : shader->children) if (c.key == "$basetexture") ++bt;
    CHECK(bt == 1);  // console dup dropped
    CHECK(shader->get("$surfaceprop") == "concrete");
    CHECK(shader->get("$color") == "{ 255 128 0 }");
    CHECK(shader->getFloat("$alpha") == 0.5f);
    CHECK(shader->getInt("$flags") == 3);
    CHECK(shader->getInt("$missing", 42) == 42);
    CHECK(shader->get("$missing", "d") == "d");
    CHECK(shader->get("$win") == "yes");
    CHECK(shader->find("$notwin") == nullptr);
    CHECK(shader->find("$ps") == nullptr);
    CHECK(shader->find("console") == nullptr);
    CHECK(shader->get("esc") == "q\"uote\\n");
    const KV* prox = shader->find("proxies");
    CHECK(prox && prox->isBlock && prox->children.size() == 2);
    if (prox) {
        const KV* ts = prox->find("texturescroll");
        CHECK(ts && ts->isBlock);
        if (ts) { CHECK(ts->get("texturescrollvar") == "$tx"); CHECK(ts->getInt("texturescrollrate") == 4); }
    }

    // duplicate keys: find returns first
    KV d = parseKeyValues("a 1 a 2 a 3");
    CHECK(d.children.size() == 3 && d.get("a") == "1" && d.children[2].value == "3");

    // unterminated / garbage
    KV u = parseKeyValues("\"root\" { \"k\" \"v\" \"sub\" { \"x\" \"unterminated");
    CHECK(u.find("root") && u.find("root")->get("k") == "v");
    KV g = parseKeyValues("}}} { { \"\" ] [ \"a\"");
    (void)g;
    KV e = parseKeyValues("");
    CHECK(e.children.empty() && e.isBlock);

    // stray value after block key, #base lines, nested comment
    KV s = parseKeyValues("#base \"foo.txt\"\n\"blk\" \"stray\" { \"a\" \"1\" }\n\"after\" \"2\" /* not comment */\n");
    CHECK(s.find("blk") && s.find("blk")->isBlock && s.find("blk")->get("a") == "1");
    CHECK(s.find("#base") == nullptr);
    CHECK(s.get("after") == "2");
}

// ---- VPK builder
struct VEnt { std::string ext, dir, name; uint16_t arch; uint32_t off; uint32_t len; std::string preload; };

static void put32(std::string& s, uint32_t v) { for (int i = 0; i < 4; ++i) s += (char)((v >> (8 * i)) & 0xFF); }
static void put16(std::string& s, uint16_t v) { s += (char)(v & 0xFF); s += (char)(v >> 8); }
static void writeFile(const fs::path& p, const std::string& d) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(d.data(), (std::streamsize)d.size());
}

static void buildVpk(const fs::path& dirFile, const std::string& embedded, const std::string& arch0, const std::vector<VEnt>& ents) {
    std::string tree;
    // group by ext -> dir -> entries (inputs are pre-grouped)
    std::string lastExt, lastDir;
    bool haveExt = false, haveDir = false;
    for (auto& e : ents) {
        if (!haveExt || e.ext != lastExt) {
            if (haveDir) { tree += '\0'; haveDir = false; }
            if (haveExt) tree += '\0';
            tree += e.ext; tree += '\0'; lastExt = e.ext; haveExt = true;
        }
        if (!haveDir || e.dir != lastDir) {
            if (haveDir) tree += '\0';
            tree += e.dir; tree += '\0'; lastDir = e.dir; haveDir = true;
        }
        tree += e.name; tree += '\0';
        put32(tree, 0xDEADBEEF);
        put16(tree, (uint16_t)e.preload.size());
        put16(tree, e.arch);
        put32(tree, e.off);
        put32(tree, e.len);
        put16(tree, 0xFFFF);
        tree += e.preload;
    }
    if (haveDir) tree += '\0';
    if (haveExt) tree += '\0';
    tree += '\0';
    std::string out;
    put32(out, 0x55AA1234); put32(out, 2); put32(out, (uint32_t)tree.size());
    put32(out, (uint32_t)embedded.size()); put32(out, 0); put32(out, 0); put32(out, 0);
    out += tree; out += embedded;
    writeFile(dirFile, out);
    (void)arch0;
}

static std::string str(const std::optional<Bytes>& b) { return b ? std::string(b->begin(), b->end()) : std::string("<none>"); }

static void testVpk(const fs::path& tmp) {
    fs::path vdir = tmp / "vpk";
    std::string emb = "EMBEDDED!";
    std::string a0 = "0123456789abcdefghij";
    // ordered grouped by ext, then dir
    std::vector<VEnt> ents = {
        {"txt", " ", "readme", 0x7FFF, 0, 5, ""},                 // root, embedded in dir.vpk (offset 0, "EMBED")
        {"txt", "scripts", "Hello", 0x7FFF, 5, 4, ""},            // "DED!"
        {"vmt", "materials/foo", "Bar", 0, 10, 10, ""},           // archive 0: "abcdefghij"
        {"vmt", "materials/foo", "pre", 0, 0, 3, "PRE:"},         // preload + "012"
        {"vtf", "materials/foo", "Bar", 0, 3, 4, ""},             // "3456"
        {" ", "misc", "noext", 0, 0, 2, ""},                      // no extension
    };
    // fix the emb so that offsets match: "EMBED"+"DED!" -> emb = "EMBEDDED!" gives [0,5)="EMBED",[5,9)="DED!"
    buildVpk(vdir / "pak01_dir.vpk", emb, a0, ents);
    writeFile(vdir / "PAK01_000.VPK", a0);  // different case on purpose

    auto m = mountVpk((vdir / "pak01_dir.vpk").string());
    CHECK(m != nullptr);
    if (!m) return;
    CHECK(m->exists("readme.txt"));
    CHECK(str(m->read("readme.txt")) == "EMBED");
    CHECK(str(m->read("scripts/hello.txt")) == "DED!");
    CHECK(str(m->read("materials/foo/bar.vmt")) == "abcdefghij");
    CHECK(str(m->read("materials/foo/pre.vmt")) == "PRE:012");
    CHECK(str(m->read("materials/foo/bar.vtf")) == "3456");
    CHECK(str(m->read("misc/noext")) == "01");
    CHECK(!m->exists("nope.txt"));
    CHECK(!m->read("nope.txt").has_value());
    std::vector<std::string> l;
    m->list("materials/foo/", ".vmt", l);
    CHECK(l.size() == 2);
    l.clear(); m->list("materials", "", l);
    CHECK(l.size() == 3);

    Vfs v;
    v.add(std::move(m), "vpk");
    CHECK(str(v.read("Materials\\Foo\\BAR.VMT")) == "abcdefghij");
    CHECK(v.readText("./Scripts//hello.txt").value_or("") == "DED!");
    CHECK(v.exists("/README.TXT"));
    auto lst = v.list("materials/foo", ".vtf");
    CHECK(lst.size() == 1 && lst[0] == "materials/foo/bar.vtf");

    // missing archive
    fs::path vd2 = tmp / "vpk2";
    buildVpk(vd2 / "x_dir.vpk", "", "", {{"txt", " ", "a", 3, 0, 4, ""}});
    auto m2 = mountVpk((vd2 / "x_dir.vpk").string());
    CHECK(m2 && m2->exists("a.txt") && !m2->read("a.txt").has_value());

    CHECK(mountVpk((tmp / "does_not_exist_dir.vpk").string()) == nullptr);
}

static void testDir(const fs::path& tmp) {
    fs::path d = tmp / "loose";
    writeFile(d / "Materials" / "Foo" / "Bar.VMT", "loose-vmt");
    writeFile(d / "maps" / "Test.bsp", "bsp");
    writeFile(d / "maps" / "other.txt", "x");
    auto m = mountDirectory(d.string());
    CHECK(m != nullptr);
    if (!m) return;
    CHECK(m->exists("materials/foo/bar.vmt"));
    CHECK(str(m->read("materials/foo/bar.vmt")) == "loose-vmt");
    std::vector<std::string> l;
    m->list("maps/", ".bsp", l);
    CHECK(l.size() == 1 && l[0] == "maps/test.bsp");

    // priority: first added wins, addFront overrides, removeTag
    Vfs v;
    v.add(std::move(m), "loose");
    CHECK(v.readText("MATERIALS/FOO/BAR.vmt").value_or("") == "loose-vmt");
    fs::path d2 = tmp / "loose2";
    writeFile(d2 / "materials" / "foo" / "bar.vmt", "second");
    v.add(mountDirectory(d2.string()), "second");
    CHECK(v.readText("materials/foo/bar.vmt").value_or("") == "loose-vmt");
    v.addFront(mountDirectory(d2.string()), "front");
    CHECK(v.readText("materials/foo/bar.vmt").value_or("") == "second");
    v.removeTag("front"); v.removeTag("second");
    CHECK(v.readText("materials/foo/bar.vmt").value_or("") == "loose-vmt");
    CHECK(!v.exists("nothing"));
}

static void testZip() {
    mz_zip_archive z; std::memset(&z, 0, sizeof z);
    void* buf = nullptr; size_t sz = 0;
    CHECK(mz_zip_writer_init_heap(&z, 0, 0));
    std::string a = "hello zip", b = "second file data data data data";
    CHECK(mz_zip_writer_add_mem(&z, "Materials/Maps/Pak.VMT", a.data(), a.size(), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&z, "sound/x.wav", b.data(), b.size(), MZ_NO_COMPRESSION));
    CHECK(mz_zip_writer_finalize_heap_archive(&z, &buf, &sz));
    Bytes zb((uint8_t*)buf, (uint8_t*)buf + sz);
    mz_zip_writer_end(&z);
    std::free(buf);

    auto m = mountZipMemory(std::move(zb));
    CHECK(m != nullptr);
    if (!m) return;
    CHECK(str(m->read("materials/maps/pak.vmt")) == a);
    CHECK(str(m->read("sound/x.wav")) == b);
    std::vector<std::string> l; m->list("materials", ".vmt", l);
    CHECK(l.size() == 1);
    Vfs v; v.addFront(std::move(m), "pak");
    CHECK(v.exists("Sound\\X.WAV"));
    CHECK(mountZipMemory(Bytes{1, 2, 3}) == nullptr);
}

static void testGameRoot(const fs::path& tmp) {
    fs::path root = tmp / "game";
    writeFile(root / "Portal2" / "scripts" / "a.txt", "p2-loose");
    writeFile(root / "Portal2" / "scripts" / "dup.txt", "p2-dup");
    writeFile(root / "portal2_dlc1" / "scripts" / "dup.txt", "dlc1-dup");
    fs::create_directories(root / "platform");
    buildVpk(root / "Portal2" / "PAK01_DIR.VPK", "VPKDATA", "", {{"txt", "scripts", "vpkonly", 0x7FFF, 0, 7, ""}});
    Vfs v;
    int n = v.mountGameRoot(root.string());
    CHECK(n == 4);  // dlc1 dir, portal2 dir, portal2 vpk, platform dir
    CHECK(v.readText("scripts/dup.txt").value_or("") == "dlc1-dup");
    CHECK(v.readText("scripts/a.txt").value_or("") == "p2-loose");
    CHECK(v.readText("scripts/vpkonly.txt").value_or("") == "VPKDATA");
    auto l = v.list("scripts", ".txt");
    CHECK(l.size() == 3);
}

int main() {
    fs::path tmp = fs::temp_directory_path() / ("refract_test_" + std::to_string((unsigned long long)std::rand()) );
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    CHECK(normalizePath(".\\\\Foo//Bar\\BAZ.vmt") == "foo/bar/baz.vmt");
    CHECK(normalizePath("/a/B") == "a/b");
    testKV();
    testVpk(tmp);
    testDir(tmp);
    testZip();
    testGameRoot(tmp);
    fs::remove_all(tmp);
    std::printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
