// Exports a pack from the synthetic install and re-imports it: the pack must load as a game root.
#include "launcher/export_pack.h"
#include "core/vfs.h"
#include "formats/bsp.h"
#include <cstdio>
#include <filesystem>
int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: test_export <install root> <out.zip>\n"); return 2; }
    rf::Vfs vfs; vfs.mountGameRoot(argv[1]);
    rf::ExportReport rep; rf::ExportOptions opt;
    bool ok = rf::exportPack(vfs, {"rf_test_chamber"}, argv[2], opt, rep);
    std::printf("ok=%d files=%d bytes=%llu missing=%zu err=%s\n", ok, rep.files, (unsigned long long)rep.bytes, rep.missing.size(), rep.error.c_str());
    for (auto& m : rep.missing) std::printf("  missing %s\n", m.c_str());
    // reopen: mount the zip and check the map + its materials resolve
    std::FILE* f = std::fopen(argv[2], "rb"); std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    rf::Bytes z(n); std::fread(z.data(), 1, n, f); std::fclose(f);
    auto m = rf::mountZipMemory(z);
    std::vector<std::string> all; m->list("refract pack/portal2/", "", all);
    std::printf("zip entries: %zu\n", all.size());
    int need = 0, have = 0;
    for (const char* p : {"maps/rf_test_chamber.bsp", "materials/rftest/white_panel.vmt", "materials/rftest/white_panel.vtf",
                          "materials/rftest/floor.vmt", "materials/rftest/black_metal.vtf"}) {
        need++; if (m->exists(std::string("refract pack/portal2/") + p)) have++; else std::printf("  NOT IN PACK: %s\n", p);
    }
    std::printf("%d/%d required files present\n", have, need);
    return ok && have == need ? 0 : 1;
}
