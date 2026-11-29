#pragma once
// scenes/scenes.image reader (compiled choreography bundle) - clean-room, MIT.
//
// Layout (little endian):
//   header   { char id[4] "VSIF"; int version (2|3); int numScenes; int numStrings; int sceneEntryOffset; }
//   int stringOffsets[numStrings]              (right after the header; file offsets of NUL-terminated strings)
//   entries  @sceneEntryOffset: numScenes * { u32 crcFilename; int dataOffset; int dataLength; int summaryOffset; }
//   summary  @summaryOffset: { u32 msecs; [v3: u32 extra]; int numSounds; int soundStringIndex[numSounds] }
//   data     @dataOffset: "LZMA"-wrapped (Valve header) or raw "bvcd" blob; its strings index the pool above.
// crcFilename = CRC-32 of the lowercased scene path (e.g. "scenes\npc\x\y.vcd"); both '\' and '/' spellings
// are tried on lookup.
#include "scenes/vcd.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

uint32_t crc32(const void* data, size_t len, uint32_t crc = 0);   // standard CRC-32 (IEEE, reflected)
uint32_t crc32(const std::string& s);

struct SceneSummary {
    uint32_t msecs = 0;
    std::vector<std::string> sounds;
};

class SceneImage {
public:
    struct Entry { uint32_t crc = 0; int32_t dataOffset = 0, dataLength = 0, summaryOffset = 0; };

    bool load(std::vector<uint8_t> data, std::string* err = nullptr);
    bool loaded() const { return !data_.empty(); }
    int version() const { return version_; }
    int numScenes() const { return (int)entries_.size(); }
    int numStrings() const { return (int)strings_.size(); }
    const std::string& string(int i) const;
    const std::vector<Entry>& entries() const { return entries_; }

    // Lookup by scene path (any case/separator, with or without the leading "scenes/").
    const Entry* find(const std::string& scenePath) const;
    const Entry* findCrc(uint32_t crc) const;
    bool summary(const Entry& e, SceneSummary& out) const;
    // Decompress (if needed) the raw blob for an entry.
    bool rawData(const Entry& e, std::vector<uint8_t>& out, std::string* err = nullptr) const;
    // Decompress + parse the bvcd for `scenePath`.
    bool loadScene(const std::string& scenePath, Scene& out, std::string* err = nullptr) const;

    // Hash candidates for a path: lowercased with '\' and with '/', with and without "scenes/" prefix.
    static std::vector<uint32_t> nameCrcs(const std::string& scenePath);

private:
    std::vector<uint8_t> data_;
    int version_ = 0;
    int summaryExtra_ = 0;   // extra u32 fields between msecs and numSounds (detected for v3)
    std::vector<std::string> strings_;
    std::vector<Entry> entries_;
    std::unordered_map<uint32_t, size_t> byCrc_;
    bool readSummary(const Entry& e, int extra, SceneSummary& out) const;
};

} // namespace rf
