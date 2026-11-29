#pragma once
// Virtual filesystem over the user's own game files: loose directories + VPK archives
// + in-memory zips (BSP pakfile lump). Paths are case-insensitive, '/' separated,
// relative to a game root, e.g. "materials/foo/bar.vmt".
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rf {

using Bytes = std::vector<uint8_t>;

std::string normalizePath(std::string p);   // lowercase, '\\'->'/', strip leading "./" and '/', collapse "//"

class Mount {
public:
    virtual ~Mount() = default;
    virtual std::optional<Bytes> read(const std::string& normPath) = 0;
    virtual bool exists(const std::string& normPath) = 0;
    // Append every file path (normalized) under directory prefix `dir` (e.g. "maps/") ending with `ext` (e.g. ".bsp").
    virtual void list(const std::string& dir, const std::string& ext, std::vector<std::string>& out) = 0;
};

// Loose directory on disk. Lookup must be case-insensitive (game files mix case); build an index at construction.
std::unique_ptr<Mount> mountDirectory(const std::string& diskPath);
// VPK v1 or v2 directory file, e.g. ".../portal2/pak01_dir.vpk". Archive parts pak01_NNN.vpk are opened lazily.
std::unique_ptr<Mount> mountVpk(const std::string& dirVpkPath);
// Zip held in memory (BSP pakfile lump). Uses miniz.
std::unique_ptr<Mount> mountZipMemory(Bytes zipData);

class Vfs {
public:
    // Mounts are searched in the order added (first added = highest priority), except
    // addFront which inserts at highest priority (used for the map's pakfile).
    void add(std::unique_ptr<Mount> m, const std::string& tag);
    void addFront(std::unique_ptr<Mount> m, const std::string& tag);
    void removeTag(const std::string& tag);

    std::optional<Bytes> read(const std::string& path);
    std::optional<std::string> readText(const std::string& path);
    bool exists(const std::string& path);
    std::vector<std::string> list(const std::string& dir, const std::string& ext); // de-duplicated, sorted

    // Mount a Source game install root (the folder containing "portal2/"):
    // search order: update, portal2_dlc3, portal2_dlc2, portal2_dlc1, portal2, platform.
    // For each existing game dir: loose directory first, then <dir>/pak01_dir.vpk if present.
    // Returns number of mounts added.
    int mountGameRoot(const std::string& root);

private:
    struct Entry { std::unique_ptr<Mount> m; std::string tag; };
    std::vector<Entry> mounts_;
};

} // namespace rf
