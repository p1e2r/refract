#pragma once
// Closed captions - clean-room, MIT. All caption text comes from the user's own resource files at runtime.
//
//  * resource/closecaption_<lang>.dat (compiled):
//      header { char id[4] "VCCD"; int version; int numBlocks; int blockSize; int directorySize; int dataOffset; }
//      directory[directorySize] { u32 crc32(lowercase token); int block; u16 offset; u16 length(bytes) }
//      data @dataOffset + block*blockSize + offset: UCS-2 LE text (NUL-terminated within `length`)
//  * resource/closecaption_<lang>.txt (source): UTF-16LE (or UTF-8) KeyValues "lang" { "Tokens" { "tok" "text" } }
// Markup tags inside a caption are parsed into styled runs: <clr:r,g,b> <playerclr:r,g,b:r,g,b> <b> <i> <cr>
// <sfx> <len:secs> <delay:secs> <norepeat:secs> <linger:secs>/<persist:secs> <sameline>; unknown tags are dropped.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

class Vfs;

std::string ucs2ToUtf8(const uint8_t* p, size_t bytes);   // stops at NUL; handles surrogate pairs
std::string textFileToUtf8(const std::vector<uint8_t>& raw); // BOM-aware: UTF-16LE/BE or UTF-8

class CaptionDictionary {
public:
    bool loadDat(std::vector<uint8_t> data, std::string* err = nullptr);
    bool loadTxt(const std::vector<uint8_t>& raw, std::string* err = nullptr);
    // Loads resource/closecaption_<lang>.dat, then merges resource/closecaption_<lang>.txt entries missing from it.
    bool load(Vfs& vfs, const std::string& language = "english");
    void clear();
    // Raw caption text (UTF-8, markup included) for a token (case-insensitive). False if unknown.
    bool lookup(const std::string& token, std::string& out) const;
    bool has(const std::string& token) const { std::string s; return lookup(token, s); }
    size_t size() const { return dir_.size() + txt_.size(); }
    int datVersion() const { return version_; }

private:
    struct DirEntry { int block; uint16_t offset, length; };
    std::vector<uint8_t> dat_;
    int version_ = 0, numBlocks_ = 0, blockSize_ = 0, dataOffset_ = 0;
    std::unordered_map<uint32_t, DirEntry> dir_;
    std::unordered_map<std::string, std::string> txt_;   // lowercase token -> utf8 text
};

struct CaptionRun {
    std::string text;              // UTF-8, no markup
    uint8_t r = 255, g = 255, b = 255;
    bool bold = false, italic = false;
    bool lineBreak = false;        // run is a forced line break (<cr>)
};

struct CaptionMarkup {
    std::vector<CaptionRun> runs;
    bool sfx = false;              // <sfx>: shown only with "all captions"
    float len = -1;                // <len:x> explicit display duration
    float delay = 0;               // <delay:x>
    float noRepeat = 0;            // <norepeat:x>
    float linger = 0;              // <linger:x>/<persist:x>
    bool sameLine = false;
    std::string plain() const;     // concatenated text (line breaks as '\n')
};
CaptionMarkup parseCaptionMarkup(const std::string& utf8);

// Active captions with timing; rendering is in captions_ui.cpp (ImGui).
class CaptionQueue {
public:
    struct Item {
        std::string token;
        CaptionMarkup markup;
        float startIn = 0;         // seconds until it shows (delay)
        float life = 0;            // remaining display seconds
        float total = 0;
        float age = 0;             // seconds shown so far
    };
    float lingerTime = 1.0f;       // extra time after the sound ends
    float minTime = 1.5f;
    size_t maxItems = 6;
    // Add a caption for `token` (looked up in `dict`) shown for about `duration` seconds. Returns false if the
    // token has no caption or was suppressed by <norepeat>. `dialog` = from a scene speak event (forces non-sfx).
    bool add(const CaptionDictionary& dict, const std::string& token, float duration, bool fromScene = false);
    bool addText(const std::string& token, const std::string& utf8, float duration);
    void update(float dt);
    void clear() { items_.clear(); lastShown_.clear(); time_ = 0; }
    const std::vector<Item>& items() const { return items_; }
    float time() const { return time_; }

private:
    std::vector<Item> items_;
    std::unordered_map<std::string, float> lastShown_;   // token -> time shown
    float time_ = 0;
};

} // namespace rf
