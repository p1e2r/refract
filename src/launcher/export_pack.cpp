#include "launcher/export_pack.h"
#include "formats/bsp.h"
#include "formats/bsp_extra.h"
#include "formats/keyvalues.h"
#include "formats/mdl.h"
#include "core/log.h"
#include "miniz.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>
#include <deque>
#include <memory>
#include <optional>

namespace rf {

namespace {

std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
bool endsWith(const std::string& s, const std::string& e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }

struct Collector {
    Vfs& vfs;
    std::set<std::string> files;      // normalized paths to export
    std::set<std::string> seenMat, seenMdl;
    std::vector<std::string> missing;
    std::set<std::string> missingSet;
    std::unique_ptr<Mount> pak;          // current map's embedded pakfile (files there ship inside the .bsp)

    bool inPak(const std::string& p) { return pak && pak->exists(p); }
    std::optional<std::string> readText(const std::string& p) {
        if (inPak(p)) { auto b = pak->read(p); if (b) return std::string(b->begin(), b->end()); }
        return vfs.readText(p);
    }
    bool add(const std::string& pathIn) {
        std::string p = normalizePath(pathIn);
        if (p.empty()) return false;
        if (inPak(p)) return true;       // already inside the map's .bsp
        if (files.count(p)) return true;
        if (!vfs.exists(p)) { if (missingSet.insert(p).second) missing.push_back(p); return false; }
        files.insert(p);
        return true;
    }
    void addOptional(const std::string& p) { std::string n = normalizePath(p); if (vfs.exists(n)) files.insert(n); }

    void texture(std::string name) {
        name = normalizePath(name);
        if (name.empty() || name == "env_cubemap") return;
        if (endsWith(name, ".vtf")) name.resize(name.size() - 4);
        if (name.rfind("materials/", 0) == 0) name = name.substr(10);
        add("materials/" + name + ".vtf");
        addOptional("materials/" + name + ".hdr.vtf");
    }

    void collectKV(const KV& kv) {
        for (const KV& c : kv.children) {
            if (c.isBlock) { collectKV(c); continue; }
            std::string k = lower(c.key);
            if (k == "include") { material(c.value); continue; }
            if (k.empty() || k[0] != '$') continue;
            // any parameter whose value names an existing texture
            std::string v = normalizePath(c.value);
            if (v.empty() || v.find(' ') != std::string::npos || v[0] == '[' || v[0] == '{') continue;
            if (std::isdigit((unsigned char)v[0]) || v[0] == '-' || v[0] == '.') continue;
            if (vfs.exists("materials/" + v + ".vtf") || vfs.exists("materials/" + v) || inPak("materials/" + v + ".vtf")) texture(v);
        }
    }

    void material(std::string name) {
        name = normalizePath(name);
        if (endsWith(name, ".vmt")) name.resize(name.size() - 4);
        if (name.rfind("materials/", 0) == 0) name = name.substr(10);
        if (name.empty() || !seenMat.insert(name).second) return;
        std::string path = "materials/" + name + ".vmt";
        if (!add(path)) return;
        auto txt = readText(path);
        if (txt) collectKV(parseKeyValues(*txt));
    }

    void model(std::string path) {
        path = normalizePath(path);
        if (!endsWith(path, ".mdl") || !seenMdl.insert(path).second) return;
        if (!add(path)) return;
        std::string base = path.substr(0, path.size() - 4);
        for (const char* ext : {".vvd", ".dx90.vtx", ".vtx", ".dx80.vtx", ".sw.vtx", ".phy", ".ani"}) addOptional(base + ext);
        MdlModel m; std::string err;
        if (loadMdl(vfs, path, m, err)) for (auto& mat : m.materials) material(mat);
    }

    void sound(std::string s) {
        s = normalizePath(s);
        while (!s.empty() && (s[0] == '*' || s[0] == '#' || s[0] == '@' || s[0] == ')' || s[0] == '(' || s[0] == '^' || s[0] == '<' || s[0] == '>' || s[0] == '}' || s[0] == '$' || s[0] == '!' || s[0] == '?' || s[0] == '&' || s[0] == '~')) s.erase(0, 1);
        if (s.empty()) return;
        if (s.rfind("sound/", 0) != 0) s = "sound/" + s;
        add(s);
    }
};

}

bool exportPack(Vfs& vfs, const std::vector<std::string>& maps, const std::string& outZip, const ExportOptions& opt, ExportReport& rep) {
    Collector c{vfs};
    c.addOptional("portal2/gameinfo.txt");
    c.addOptional("gameinfo.txt");

    for (const std::string& mapName : maps) {
        std::string bspPath = "maps/" + lower(mapName) + ".bsp";
        auto data = vfs.read(bspPath);
        if (!data) { c.missing.push_back(bspPath); continue; }
        c.files.insert(bspPath);
        for (const char* ext : {".nav", "_particles.txt", "_level_sounds.txt", "_commentary.txt", ".txt"}) c.addOptional("maps/" + lower(mapName) + ext);
        Bsp bsp; std::string err;
        if (!loadBsp(*data, bsp, err)) { rep.error = mapName + ": " + err; continue; }
        c.pak = bsp.pakfile.empty() ? nullptr : mountZipMemory(bsp.pakfile);
        c.seenMat.clear();   // per-map: the same name may resolve to a different pakfile material

        // world + overlay materials (overlays use texinfo names too)
        for (auto& n : bsp.texNames) c.material(n);

        // static props
        BspExtra ex; std::string e2;
        if (loadBspExtra(*data, ex, e2)) for (auto& m : ex.staticProps.models) c.model(m);

        // entities: models, materials, sounds, sky, particles
        for (auto& e : bsp.entities) {
            for (auto& [k, v] : e.all) {
                std::string lv = lower(v);
                if (endsWith(lv, ".mdl")) c.model(lv);
                else if (endsWith(lv, ".vmt") || k == "material" || k == "texture" || k == "texturename" || k == "spritename" || k == "rendermaterial")
                    { if (endsWith(lv, ".spr") || endsWith(lv, ".vmt")) c.material(lv); else if (!lv.empty()) c.material(lv); }
                else if (opt.withSounds && (endsWith(lv, ".wav") || endsWith(lv, ".mp3"))) c.sound(lv);
                if (k == "skyname" && !v.empty())
                    for (const char* s : {"ft", "bk", "lf", "rt", "up", "dn"})
                        for (std::string nm : {"skybox/" + lv + s, "skybox/" + lv + "_hdr" + s})
                            if (vfs.exists("materials/" + nm + ".vmt")) c.material(nm);
            }
        }
    }

    auto addTree = [&](const std::string& dir, const std::string& ext) { for (auto& p : vfs.list(dir, ext)) c.files.insert(p); };
    if (opt.withSounds) { addTree("scripts/", ".txt"); }
    if (opt.withScripts) { addTree("scripts/vscripts/", ".nut"); addTree("scripts/vscripts/", ".nuc"); }
    if (opt.withParticles) {
        c.addOptional("particles/particles_manifest.txt");
        addTree("particles/", ".pcf");
        // particle materials are referenced inside .pcf files; include the common particle material folder
        for (auto& p : vfs.list("materials/particle/", ".vmt")) c.material(p);
        for (auto& p : vfs.list("materials/effects/", ".vmt")) c.material(p);
    }
    if (opt.withUI) {
        addTree("resource/", ".res"); addTree("resource/", ".txt"); addTree("resource/", ".ttf"); addTree("resource/", ".otf");
        addTree("resource/", ".vfont");
        addTree("cfg/", ".cfg");
        for (auto& p : vfs.list("materials/vgui/", ".vmt")) c.material(p);
        // common game-wide materials the engine/UI always needs
        for (const char* m : {"tools/toolsnodraw", "tools/toolsskybox", "tools/toolsblack"})
            if (vfs.exists(std::string("materials/") + m + ".vmt")) c.material(m);
    }
    // portal visuals come from the game's own materials/particles
    for (auto& p : vfs.list("materials/models/portals/", ".vmt")) c.material(p);

    // write the zip
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file_v2(&zip, outZip.c_str(), 0, MZ_ZIP_FLAG_WRITE_ZIP64)) { rep.error = "cannot create " + outZip; return false; }
    bool ok = true;
    for (const std::string& p : c.files) {
        auto b = vfs.read(p);
        if (!b) continue;
        bool compress = !(endsWith(p, ".vtf") || endsWith(p, ".mp3") || endsWith(p, ".wav"));
        std::string name = "Refract Pack/portal2/" + p;
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), b->data(), b->size(), compress ? MZ_BEST_SPEED : MZ_NO_COMPRESSION)) { ok = false; rep.error = "zip write failed at " + p; break; }
        rep.files++; rep.bytes += b->size();
    }
    // marker so the importer recognises the pack as a game root
    if (ok && !c.files.count("gameinfo.txt") && !c.files.count("portal2/gameinfo.txt")) {
        const char* gi = "\"GameInfo\"\n{\n\t\"game\" \"Refract test pack\"\n}\n";
        mz_zip_writer_add_mem(&zip, "Refract Pack/portal2/gameinfo.txt", gi, std::strlen(gi), MZ_BEST_SPEED);
    }
    if (!mz_zip_writer_finalize_archive(&zip)) { ok = false; if (rep.error.empty()) rep.error = "zip finalize failed"; }
    mz_zip_writer_end(&zip);
    rep.missing = c.missing;
    RF_LOG("export-pack: %d files, %.1f MB, %zu missing refs", rep.files, rep.bytes / 1048576.0, rep.missing.size());
    return ok;
}

} // namespace rf
