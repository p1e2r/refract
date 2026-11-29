// scenes.image reader - clean-room implementation, MIT.
#include "scenes/scenes_image.h"
#include "core/lzma.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace rf {

uint32_t crc32(const void* data, size_t len, uint32_t crc) {
    static uint32_t table[256];
    static bool init = [] {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)init;
    const uint8_t* p = (const uint8_t*)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
uint32_t crc32(const std::string& s) { return crc32(s.data(), s.size()); }

static int32_t rd32(const std::vector<uint8_t>& d, size_t at) {
    int32_t v; std::memcpy(&v, d.data() + at, 4); return v;
}

bool SceneImage::load(std::vector<uint8_t> data, std::string* err) {
    auto fail = [&](const char* m) { if (err) *err = m; data_.clear(); strings_.clear(); entries_.clear(); byCrc_.clear(); return false; };
    data_ = std::move(data);
    strings_.clear(); entries_.clear(); byCrc_.clear();
    const size_t n = data_.size();
    if (n < 20 || std::memcmp(data_.data(), "VSIF", 4) != 0) return fail("not a scenes.image (missing VSIF)");
    version_ = rd32(data_, 4);
    int numScenes = rd32(data_, 8), numStrings = rd32(data_, 12), entryOff = rd32(data_, 16);
    if (version_ < 2 || version_ > 3) return fail("unsupported scenes.image version");
    if (numScenes < 0 || numStrings < 0 || (size_t)numStrings > (n - 20) / 4) return fail("bad scenes.image counts");
    if (entryOff < 0 || (size_t)entryOff + (size_t)numScenes * 16 > n) return fail("bad scene entry table");
    strings_.reserve(numStrings);
    for (int i = 0; i < numStrings; i++) {
        int32_t o = rd32(data_, 20 + (size_t)i * 4);
        if (o < 0 || (size_t)o >= n) { strings_.emplace_back(); continue; }
        const char* s = (const char*)data_.data() + o;
        size_t len = strnlen(s, n - (size_t)o);
        strings_.emplace_back(s, len);
    }
    entries_.resize(numScenes);
    for (int i = 0; i < numScenes; i++) {
        size_t at = (size_t)entryOff + (size_t)i * 16;
        Entry& e = entries_[i];
        e.crc = (uint32_t)rd32(data_, at);
        e.dataOffset = rd32(data_, at + 4);
        e.dataLength = rd32(data_, at + 8);
        e.summaryOffset = rd32(data_, at + 12);
        byCrc_.emplace(e.crc, (size_t)i);
    }
    // Summary layout: v2 = {msecs, numSounds, idx...}. v3 may carry an extra u32 after msecs; pick the layout under
    // which every summary is consistent (sound count sane, indices inside the pool).
    // Returns -1 if some summary is inconsistent under this layout, else the total number of sounds listed.
    auto score = [&](int extra) {
        long total = 0;
        for (auto& e : entries_) { SceneSummary s; if (!readSummary(e, extra, s)) return -1L; total += (long)s.sounds.size(); }
        return total;
    };
    summaryExtra_ = 0;
    if (version_ >= 3) {
        long a = score(0), b = score(1);
        // Prefer the plain layout; switch only if it is inconsistent or lists no sounds at all while the other does.
        if (a < 0 && b >= 0) summaryExtra_ = 1;
        else if (a == 0 && b > 0) summaryExtra_ = 1;
    }
    return true;
}

const std::string& SceneImage::string(int i) const {
    static const std::string none;
    return i >= 0 && i < (int)strings_.size() ? strings_[i] : none;
}

bool SceneImage::readSummary(const Entry& e, int extra, SceneSummary& out) const {
    const size_t n = data_.size();
    size_t at = (size_t)(uint32_t)e.summaryOffset;
    if (e.summaryOffset < 0 || at + 8 + 4 * (size_t)extra > n) return false;
    out.msecs = (uint32_t)rd32(data_, at);
    at += 4 + 4 * (size_t)extra;
    int32_t ns = rd32(data_, at); at += 4;
    if (ns < 0 || ns > 4096 || at + (size_t)ns * 4 > n) return false;
    out.sounds.clear();
    for (int i = 0; i < ns; i++) {
        int32_t si = rd32(data_, at + (size_t)i * 4);
        if (si < 0 || si >= (int)strings_.size()) return false;
        out.sounds.push_back(strings_[si]);
    }
    return true;
}

bool SceneImage::summary(const Entry& e, SceneSummary& out) const { return readSummary(e, summaryExtra_, out); }

std::vector<uint32_t> SceneImage::nameCrcs(const std::string& scenePath) {
    std::string s = scenePath;
    for (char& c : s) { c = (char)std::tolower((unsigned char)c); if (c == '\\') c = '/'; }
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    if (s.size() < 4 || s.compare(s.size() - 4, 4, ".vcd") != 0) s += ".vcd";
    std::vector<std::string> v;
    v.push_back(s);
    if (s.rfind("scenes/", 0) == 0) v.push_back(s.substr(7)); else v.push_back("scenes/" + s);
    std::vector<uint32_t> out;
    for (auto& x : v) {
        std::string bs = x; std::replace(bs.begin(), bs.end(), '/', '\\');
        out.push_back(crc32(bs));
        out.push_back(crc32(x));
    }
    return out;
}

const SceneImage::Entry* SceneImage::findCrc(uint32_t crc) const {
    auto it = byCrc_.find(crc);
    return it == byCrc_.end() ? nullptr : &entries_[it->second];
}

const SceneImage::Entry* SceneImage::find(const std::string& scenePath) const {
    for (uint32_t c : nameCrcs(scenePath)) if (const Entry* e = findCrc(c)) return e;
    return nullptr;
}

bool SceneImage::rawData(const Entry& e, std::vector<uint8_t>& out, std::string* err) const {
    if (e.dataOffset < 0 || e.dataLength <= 0 || (size_t)e.dataOffset + (size_t)e.dataLength > data_.size()) {
        if (err) *err = "scene data out of range";
        return false;
    }
    const uint8_t* p = data_.data() + e.dataOffset;
    if (e.dataLength >= 17 && std::memcmp(p, "LZMA", 4) == 0) {
        if (!decompressValveLzma(p, (size_t)e.dataLength, out)) { if (err) *err = "LZMA decode failed"; return false; }
        return true;
    }
    out.assign(p, p + e.dataLength);
    return true;
}

bool SceneImage::loadScene(const std::string& scenePath, Scene& out, std::string* err) const {
    const Entry* e = find(scenePath);
    if (!e) { if (err) *err = "scene not in scenes.image"; return false; }
    std::vector<uint8_t> raw;
    if (!rawData(*e, raw, err)) return false;
    out = Scene{};
    out.file = scenePath;
    return parseBinaryVcd(raw.data(), raw.size(), [this](int i) { return string(i); }, out, err);
}

} // namespace rf
