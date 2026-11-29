// `refract --check`: headless pass over the user's install that exercises every parser on every map and
// reports what fails to load. Used to find format edge cases on real data without rendering anything.
#include "launcher/validate.h"
#include "formats/bsp.h"
#include "formats/bsp_extra.h"
#include "formats/bsp_tree.h"
#include "formats/keyvalues.h"
#include "formats/mdl.h"
#include "formats/vtf.h"
#include "core/log.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <set>

namespace rf {

namespace {
struct Tally {
    int ok = 0, fail = 0;
    std::map<std::string, std::vector<std::string>> reasons;   // reason -> example items
    void good() { ok++; }
    void bad(const std::string& reason, const std::string& item) {
        fail++;
        auto& v = reasons[reason];
        if (v.size() < 5) v.push_back(item);
    }
    void report(const char* what) const {
        RF_LOG("  %-10s ok %d, failed %d", what, ok, fail);
        for (auto& [r, ex] : reasons) {
            std::string list;
            for (auto& e : ex) list += (list.empty() ? "" : ", ") + e;
            RF_LOG("    - %s  (e.g. %s)", r.c_str(), list.c_str());
        }
    }
};
std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
}

int validateInstall(Vfs& vfs, const std::vector<std::string>& onlyMaps) {
    auto t0 = std::chrono::steady_clock::now();
    std::vector<std::string> maps = onlyMaps;
    if (maps.empty()) for (auto& m : vfs.list("maps/", ".bsp")) maps.push_back(m.substr(5, m.size() - 9));
    RF_LOG("check: %zu maps", maps.size());

    Tally tBsp, tExtra, tTree, tMat, tTex, tMdl;
    std::set<std::string> seenMat, seenTex, seenMdl;

    auto checkTexture = [&](const std::string& nameIn) {
        std::string name = normalizePath(nameIn);
        if (name.empty() || name == "env_cubemap" || !seenTex.insert(name).second) return;
        auto d = vfs.read("materials/" + name + ".vtf");
        if (!d) { tTex.bad("missing .vtf", name); return; }
        auto img = loadVtf(d->data(), d->size(), 64, true);   // small maxDim: we only need it to decode
        if (!img) {
            char why[64]; std::snprintf(why, sizeof why, "undecodable (format %d, v7.%d)",
                d->size() > 56 ? (int)(int32_t)((*d)[52] | (*d)[53] << 8 | (*d)[54] << 16 | (*d)[55] << 24) : -1,
                d->size() > 12 ? (int)(*d)[8] : -1);
            tTex.bad(why, name);
        } else tTex.good();
    };
    std::function<void(const std::string&, int)> checkMaterial = [&](const std::string& nameIn, int depth) {
        std::string name = normalizePath(nameIn);
        if (name.size() > 4 && name.ends_with(".vmt")) name.resize(name.size() - 4);
        if (name.rfind("materials/", 0) == 0) name = name.substr(10);
        if (name.empty() || depth > 8 || !seenMat.insert(name).second) return;
        auto txt = vfs.readText("materials/" + name + ".vmt");
        if (!txt) { tMat.bad("missing .vmt", name); return; }
        KV root = parseKeyValues(*txt);
        if (root.children.empty()) { tMat.bad("unparseable .vmt", name); return; }
        const KV& sh = root.children[0];
        tMat.good();
        if (lower(sh.key) == "patch") { checkMaterial(sh.get("include"), depth + 1); return; }
        for (const char* k : {"$basetexture", "$basetexture2", "$bumpmap", "$normalmap", "$detail", "$envmapmask", "$selfillummask"}) {
            std::string v = sh.get(k);
            if (!v.empty()) checkTexture(v);
        }
    };

    for (const std::string& map : maps) {
        setActivity("check: %s", map.c_str());
        auto data = vfs.read("maps/" + map + ".bsp");
        if (!data) { tBsp.bad("unreadable", map); continue; }
        Bsp bsp; std::string err;
        if (!loadBsp(*data, bsp, err)) { tBsp.bad(err, map); continue; }
        tBsp.good();
        if (bsp.faces.empty() || bsp.models.empty()) tBsp.bad("no faces/models", map);

        // pakfile overrides (patched materials, cubemaps) for this map only
        vfs.removeTag("check-pak");
        if (!bsp.pakfile.empty()) { auto m = mountZipMemory(bsp.pakfile); if (m) vfs.addFront(std::move(m), "check-pak"); else tBsp.bad("bad pakfile zip", map); }
        seenMat.clear();   // pakfile can change what a material name resolves to

        BspExtra ex; std::string e2;
        if (!loadBspExtra(*data, ex, e2)) tExtra.bad(e2, map); else tExtra.good();
        if (!ex.staticProps.props.empty() && ex.staticProps.models.empty()) tExtra.bad("props without model dictionary", map);

        BspTree tree; std::string e3;
        if (!loadBspTree(*data, tree, e3)) tTree.bad(e3, map);
        else {
            // sanity: the player start must be inside a non-solid leaf
            Vec3 spawn{};
            for (auto& e : bsp.entities) if (e.get("classname") == "info_player_start") { spawn = e.vec("origin") + Vec3{0, 0, 32}; break; }
            if (tree.nodes.empty()) tTree.bad("map has no BSP tree (uncompiled/synthetic map?)", map);
            else if (tree.pointLeaf(spawn) < 0) tTree.bad("pointLeaf failed at spawn", map);
            else tTree.good();
        }

        for (auto& n : bsp.texNames) checkMaterial(n, 0);
        for (auto& m : ex.staticProps.models) {
            if (!seenMdl.insert(m).second) continue;
            MdlModel mdl; std::string e4;
            if (!loadMdl(vfs, m, mdl, e4)) tMdl.bad(e4.substr(0, 80), m);
            else { tMdl.good(); for (auto& mat : mdl.materials) checkMaterial(mat, 0); }
        }
        for (auto& e : bsp.entities) {
            std::string v = lower(e.get("model"));
            if (v.size() > 4 && v.ends_with(".mdl") && seenMdl.insert(v).second) {
                MdlModel mdl; std::string e4;
                if (!loadMdl(vfs, v, mdl, e4)) tMdl.bad(e4.substr(0, 80), v);
                else { tMdl.good(); for (auto& mat : mdl.materials) checkMaterial(mat, 0); }
            }
        }
    }
    vfs.removeTag("check-pak");
    auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
    RF_LOG("check finished in %llds:", (long long)secs);
    tBsp.report("maps"); tExtra.report("props/ovl"); tTree.report("bsp tree");
    tMat.report("materials"); tTex.report("textures"); tMdl.report("models");
    int failures = tBsp.fail + tExtra.fail + tTree.fail + tMat.fail + tTex.fail + tMdl.fail;
    RF_LOG("check: %d problem(s). Send refract.log from the data folder if anything failed.", failures);
    return failures;
}

} // namespace rf
