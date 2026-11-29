#pragma once
// Imports the user's own game install from a .zip (or an already-extracted folder)
// into Refract's data directory. Nothing from the game is bundled with Refract.
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <mutex>

namespace rf {

struct ImportProgress {
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> bytesDone{0};
    std::atomic<uint64_t> bytesTotal{0};
    std::atomic<int> filesDone{0};
    std::atomic<int> filesTotal{0};
    std::mutex msgMutex;
    std::string message;   // human-readable status / error, guarded by msgMutex
    void setMessage(const std::string& s) { std::lock_guard<std::mutex> l(msgMutex); message = s; }
    std::string getMessage() { std::lock_guard<std::mutex> l(msgMutex); return message; }
};

// Where imported game data lives: <SDL_GetPrefPath("p1e2r","Refract")>/game
std::string defaultDataDir();

// True if `root` looks like a Portal 2 install root: contains "portal2/gameinfo.txt" or
// "portal2/pak01_dir.vpk" (case-insensitive).
bool isValidGameRoot(const std::string& root);

// Start importing on a background thread. `source` may be:
//  - a .zip file (zip64 supported; Windows, Linux or macOS installs; also the non-standard >4 GB
//    zips written by Finder/Archive Utility: no zip64 records, wrapped 32-bit offsets, data
//    descriptors - these are read with a sequential streaming reader instead of the central directory).
//    The install root inside the zip is found by locating "<prefix>portal2/gameinfo.txt" or
//    "<prefix>portal2/pak01_dir.vpk" at any depth (case-insensitive, Unicode NFC/NFD tolerant,
//    '\\' or '/' separators); <prefix> is stripped. Only entries under these top-level game dirs are
//    extracted (top dir names are normalised to lower case):
//      portal2, portal2_dlc1, portal2_dlc2, portal2_dlc3, update, platform
//    and never executables/libraries (.exe .dll .dylib .so), .app/.framework bundles, bin/, osx32/,
//    osx64/, linux32/, linux64/, nor macOS junk (__MACOSX/, "._*", .DS_Store, "Icon\r").
//    Every extracted file's CRC-32 is verified; any failure aborts and removes the partial import.
//    Test hooks: env REFRACT_ZIP_OFFSET_WRAP=<N[K|M|G]> (treat central-directory offsets mod N),
//    REFRACT_IMPORT_SLOW_US=<us> (sleep per written chunk).
//  - a directory: validated with isValidGameRoot, then recorded as-is (no copy). Accepts the install
//    root, its parent (or steamapps/common), the portal2 folder, or the folder holding/inside portal2.app.
// On success writes the root path to <prefPath>/gameroot.txt.
void startImport(const std::string& source, ImportProgress& progress, std::thread& worker);

// Reads <prefPath>/gameroot.txt; empty string if none / invalid.
std::string loadSavedGameRoot();

} // namespace rf
