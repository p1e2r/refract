#pragma once
// Builds a small zip containing only the files the given maps need, taken from the user's own
// mounted install. Used to share a minimal test pack for debugging. Nothing is ever bundled.
#include "core/vfs.h"
#include <string>
#include <vector>

namespace rf {

struct ExportOptions {
    bool withUI = true;          // menu/UI data: resource/, cfg/chapter*.cfg, chapter thumbnails, fonts
    bool withSounds = true;      // sounds referenced by the maps' entities + all soundscripts
    bool withParticles = true;   // particle manifests + the .pcf files they list
    bool withScripts = true;     // scripts/vscripts (small text files)
};

struct ExportReport {
    int files = 0;
    uint64_t bytes = 0;
    std::vector<std::string> missing;   // referenced but not found in the install
    std::string error;
};

// maps: names without "maps/" and ".bsp". Writes `outZip` (zip64-capable). Returns false on fatal errors.
bool exportPack(Vfs& vfs, const std::vector<std::string>& maps, const std::string& outZip,
                const ExportOptions& opt, ExportReport& report);

} // namespace rf
