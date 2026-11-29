// Closed captions - clean-room implementation, MIT.
#include "scenes/captions.h"
#include "scenes/scenes_image.h"   // crc32
#include "core/vfs.h"
#include "core/log.h"
#include "formats/keyvalues.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace rf {

static void putUtf8(std::string& s, uint32_t cp) {
    if (cp < 0x80) s += (char)cp;
    else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
}

static std::string utf16ToUtf8(const uint8_t* p, size_t bytes, bool bigEndian, bool stopAtNul) {
    std::string s;
    s.reserve(bytes / 2);
    auto at = [&](size_t i) -> uint32_t { return bigEndian ? (p[i] << 8 | p[i + 1]) : (p[i] | p[i + 1] << 8); };
    for (size_t i = 0; i + 1 < bytes; i += 2) {
        uint32_t c = at(i);
        if (c == 0 && stopAtNul) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < bytes) {
            uint32_t d = at(i + 2);
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        putUtf8(s, c);
    }
    return s;
}

std::string ucs2ToUtf8(const uint8_t* p, size_t bytes) { return utf16ToUtf8(p, bytes, false, true); }

std::string textFileToUtf8(const std::vector<uint8_t>& raw) {
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) return utf16ToUtf8(raw.data() + 2, raw.size() - 2, false, false);
    if (raw.size() >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) return utf16ToUtf8(raw.data() + 2, raw.size() - 2, true, false);
    if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) return std::string(raw.begin() + 3, raw.end());
    // BOM-less UTF-16LE heuristic: many zero high bytes
    if (raw.size() >= 4 && raw[1] == 0 && raw[3] == 0) return utf16ToUtf8(raw.data(), raw.size(), false, false);
    return std::string(raw.begin(), raw.end());
}

static std::string lowerStr(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

void CaptionDictionary::clear() { dat_.clear(); dir_.clear(); txt_.clear(); version_ = 0; }

bool CaptionDictionary::loadDat(std::vector<uint8_t> data, std::string* err) {
    auto fail = [&](const char* m) { if (err) *err = m; dat_.clear(); dir_.clear(); return false; };
    dat_ = std::move(data);
    dir_.clear();
    const size_t n = dat_.size();
    auto rd = [&](size_t at) { int32_t v; std::memcpy(&v, dat_.data() + at, 4); return v; };
    if (n < 24 || std::memcmp(dat_.data(), "VCCD", 4) != 0) return fail("not a compiled caption file (missing VCCD)");
    version_ = rd(4); numBlocks_ = rd(8); blockSize_ = rd(12);
    int dirSize = rd(16); dataOffset_ = rd(20);
    if (numBlocks_ < 0 || blockSize_ <= 0 || dirSize < 0 || dataOffset_ < 24 || (size_t)dataOffset_ > n)
        return fail("bad caption header");
    // Directory entries are 12 bytes {crc, block, offset, length}. Be tolerant of a 16-byte variant
    // (extra u32 per entry) if the 12-byte reading is inconsistent.
    auto tryStride = [&](size_t stride) {
        if (24 + (size_t)dirSize * stride > (size_t)dataOffset_) return false;
        std::unordered_map<uint32_t, DirEntry> d;
        for (int i = 0; i < dirSize; i++) {
            size_t at = 24 + (size_t)i * stride;
            uint32_t crc = (uint32_t)rd(at);
            size_t extra = stride - 12;
            int block = rd(at + 4 + extra);
            uint16_t off, len;
            std::memcpy(&off, dat_.data() + at + 8 + extra, 2);
            std::memcpy(&len, dat_.data() + at + 10 + extra, 2);
            if (block < 0 || block >= numBlocks_ || (size_t)off + len > (size_t)blockSize_) return false;
            d[crc] = {block, off, len};
        }
        dir_ = std::move(d);
        return true;
    };
    if (!tryStride(12) && !tryStride(16)) return fail("caption directory inconsistent");
    return true;
}

bool CaptionDictionary::loadTxt(const std::vector<uint8_t>& raw, std::string* err) {
    std::string text = textFileToUtf8(raw);
    KV root = parseKeyValues(text);
    const KV* tokens = nullptr;
    // "lang" { "Language" "english" "Tokens" { ... } }  (search two levels for a "Tokens" block)
    for (const KV& top : root.children) {
        if (!top.isBlock) continue;
        if (lowerStr(top.key) == "tokens") { tokens = &top; break; }
        if (const KV* t = top.find("Tokens"); t && t->isBlock) { tokens = t; break; }
    }
    if (!tokens) { if (err) *err = "no Tokens block in caption text file"; return false; }
    size_t before = txt_.size();
    for (const KV& kv : tokens->children)
        if (!kv.isBlock) txt_[lowerStr(kv.key)] = kv.value;
    return txt_.size() > before || !tokens->children.empty();
}

bool CaptionDictionary::load(Vfs& vfs, const std::string& language) {
    clear();
    bool any = false;
    std::string base = "resource/closecaption_" + language;
    if (auto d = vfs.read(base + ".dat")) {
        std::string err;
        if (loadDat(std::move(*d), &err)) any = true;
        else RF_LOG("captions: %s.dat: %s", base.c_str(), err.c_str());
    }
    if (auto t = vfs.read(base + ".txt")) {
        std::string err;
        // Only keep .txt entries the .dat lacks (the compiled file is what the game uses).
        CaptionDictionary tmp;
        if (tmp.loadTxt(*t, &err)) {
            for (auto& [k, v] : tmp.txt_) if (!dir_.count(crc32(k))) txt_.emplace(k, v);
            any = true;
        } else RF_LOG("captions: %s.txt: %s", base.c_str(), err.c_str());
    }
    RF_LOG("captions: %zu tokens (%s)", size(), language.c_str());
    return any;
}

bool CaptionDictionary::lookup(const std::string& token, std::string& out) const {
    std::string t = lowerStr(token);
    auto it = dir_.find(crc32(t));
    if (it != dir_.end()) {
        size_t at = (size_t)dataOffset_ + (size_t)it->second.block * (size_t)blockSize_ + it->second.offset;
        if (at + it->second.length <= dat_.size()) { out = ucs2ToUtf8(dat_.data() + at, it->second.length); return true; }
    }
    auto t2 = txt_.find(t);
    if (t2 != txt_.end()) { out = t2->second; return true; }
    return false;
}

// ---------------------------------------------------------------- markup
std::string CaptionMarkup::plain() const {
    std::string s;
    for (auto& r : runs) s += r.lineBreak ? std::string("\n") : r.text;
    return s;
}

static bool parseRGB(const std::string& s, uint8_t& r, uint8_t& g, uint8_t& b) {
    int v[3] = {255, 255, 255}, k = 0;
    const char* p = s.c_str();
    while (*p && k < 3) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p || *p == ':') break;
        char* e; long x = std::strtol(p, &e, 10);
        if (e == p) break;
        v[k++] = (int)std::clamp(x, 0L, 255L); p = e;
    }
    if (k < 3) return false;
    r = (uint8_t)v[0]; g = (uint8_t)v[1]; b = (uint8_t)v[2];
    return true;
}

CaptionMarkup parseCaptionMarkup(const std::string& s) {
    CaptionMarkup m;
    CaptionRun cur;
    auto flush = [&]() { if (!cur.text.empty()) { m.runs.push_back(cur); cur.text.clear(); } };
    for (size_t i = 0; i < s.size();) {
        char c = s[i];
        if (c == '<') {
            size_t e = s.find('>', i);
            if (e != std::string::npos) {
                std::string tag = s.substr(i + 1, e - i - 1), arg;
                size_t colon = tag.find(':');
                if (colon != std::string::npos) { arg = tag.substr(colon + 1); tag = tag.substr(0, colon); }
                tag = lowerStr(tag);
                bool known = true;
                if (tag == "clr") { flush(); if (!parseRGB(arg, cur.r, cur.g, cur.b)) { cur.r = cur.g = cur.b = 255; } }
                else if (tag == "playerclr") {
                    // "r,g,b:r,g,b" - first applies when the local player speaks; captions here are never from the
                    // local player, so the second color is used.
                    flush();
                    size_t c2 = arg.find(':');
                    std::string other = c2 == std::string::npos ? arg : arg.substr(c2 + 1);
                    if (!parseRGB(other, cur.r, cur.g, cur.b)) cur.r = cur.g = cur.b = 255;
                }
                else if (tag == "b") { flush(); cur.bold = !cur.bold; }
                else if (tag == "/b") { flush(); cur.bold = false; }
                else if (tag == "i") { flush(); cur.italic = !cur.italic; }
                else if (tag == "/i") { flush(); cur.italic = false; }
                else if (tag == "cr") { flush(); CaptionRun br = cur; br.text.clear(); br.lineBreak = true; m.runs.push_back(br); }
                else if (tag == "sfx") m.sfx = true;
                else if (tag == "len") m.len = (float)std::atof(arg.c_str());
                else if (tag == "delay") m.delay = (float)std::atof(arg.c_str());
                else if (tag == "norepeat") m.noRepeat = (float)std::atof(arg.c_str());
                else if (tag == "linger" || tag == "persist") m.linger = (float)std::atof(arg.c_str());
                else if (tag == "sameline") m.sameLine = true;
                else if (tag == "position" || tag == "u" || tag == "/u") {}
                else known = tag.find_first_of(" \t") == std::string::npos && !tag.empty();
                if (known) { i = e + 1; continue; }
            }
        }
        cur.text += c;
        i++;
    }
    flush();
    // trim leading/trailing spaces of the whole caption
    if (!m.runs.empty() && !m.runs.front().lineBreak) {
        auto& t = m.runs.front().text; size_t a = t.find_first_not_of(' '); t = a == std::string::npos ? "" : t.substr(a);
    }
    if (!m.runs.empty() && !m.runs.back().lineBreak) {
        auto& t = m.runs.back().text; size_t b = t.find_last_not_of(' '); t = b == std::string::npos ? "" : t.substr(0, b + 1);
    }
    m.runs.erase(std::remove_if(m.runs.begin(), m.runs.end(), [](const CaptionRun& r) { return !r.lineBreak && r.text.empty(); }),
                 m.runs.end());
    return m;
}

// ---------------------------------------------------------------- queue
bool CaptionQueue::addText(const std::string& token, const std::string& utf8, float duration) {
    std::string tok = lowerStr(token);
    CaptionMarkup mk = parseCaptionMarkup(utf8);
    if (mk.runs.empty()) return false;
    for (auto& it : items_)   // the same line started twice at once (scene speak + sound-start hook)
        if (it.token == tok && it.age + std::max(0.f, it.startIn) < 0.25f) return false;
    if (mk.noRepeat > 0) {
        auto ls = lastShown_.find(tok);
        if (ls != lastShown_.end() && time_ - ls->second < mk.noRepeat) return false;
    }
    lastShown_[tok] = time_;
    Item it;
    it.token = tok;
    it.startIn = mk.delay;
    it.total = mk.len > 0 ? mk.len : std::max(minTime, duration + lingerTime);
    it.total += mk.linger;
    it.life = it.total;
    it.markup = std::move(mk);
    items_.push_back(std::move(it));
    while (items_.size() > maxItems) items_.erase(items_.begin());
    return true;
}

bool CaptionQueue::add(const CaptionDictionary& dict, const std::string& token, float duration, bool fromScene) {
    std::string text;
    if (!dict.lookup(token, text)) return false;
    return addText(token, text, duration);
}

void CaptionQueue::update(float dt) {
    time_ += dt;
    for (auto& it : items_) {
        if (it.startIn > 0) { it.startIn -= dt; continue; }
        it.age += dt;
        it.life -= dt;
    }
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item& i) { return i.startIn <= 0 && i.life <= 0; }),
                 items_.end());
}

} // namespace rf
