#include "launcher/progress.h"
#include "formats/keyvalues.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace rf {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
}

std::string decodeUtf16(const Bytes& d, size_t start, bool le) {
    std::string out;
    out.reserve(d.size() / 2);
    auto unit = [&](size_t i) -> uint32_t {
        return le ? (uint32_t)d[i] | ((uint32_t)d[i + 1] << 8) : (uint32_t)d[i + 1] | ((uint32_t)d[i] << 8);
    };
    for (size_t i = start; i + 1 < d.size(); i += 2) {
        uint32_t u = unit(i);
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < d.size()) {
            uint32_t lo = unit(i + 2);
            if (lo >= 0xDC00 && lo < 0xE000) { appendUtf8(out, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00)); i += 2; continue; }
        }
        if (u >= 0xD800 && u < 0xE000) u = 0xFFFD;
        appendUtf8(out, u);
    }
    return out;
}

// Splits one cfg line into commands (';' separated, // comments stripped outside quotes), each a token list.
std::vector<std::vector<std::string>> parseCfgLine(const std::string& line) {
    std::vector<std::vector<std::string>> cmds;
    std::vector<std::string> cur;
    size_t i = 0, n = line.size();
    auto flush = [&] { if (!cur.empty()) cmds.push_back(std::move(cur)); cur.clear(); };
    while (i < n) {
        char c = line[i];
        if (c == '/' && i + 1 < n && line[i + 1] == '/') break;
        if (c == ';') { flush(); ++i; continue; }
        if (std::isspace((unsigned char)c)) { ++i; continue; }
        std::string tok;
        if (c == '"') {
            ++i;
            while (i < n && line[i] != '"') tok += line[i++];
            if (i < n) ++i;
        } else {
            while (i < n && !std::isspace((unsigned char)line[i]) && line[i] != ';' && line[i] != '"' &&
                   !(line[i] == '/' && i + 1 < n && line[i + 1] == '/'))
                tok += line[i++];
        }
        cur.push_back(tok);
    }
    flush();
    return cmds;
}

std::string stripMapName(std::string m) {
    m = lower(m);
    for (auto& c : m) if (c == '\\') c = '/';
    if (m.rfind("maps/", 0) == 0) m = m.substr(5);
    if (m.size() > 4 && m.compare(m.size() - 4, 4, ".bsp") == 0) m.resize(m.size() - 4);
    return m;
}

// "sp_a2_foo" -> "sp_a2"; "" if not a sp_aN map.
std::string actPrefix(const std::string& map) {
    if (map.rfind("sp_a", 0) != 0) return "";
    size_t i = 4;
    while (i < map.size() && std::isdigit((unsigned char)map[i])) ++i;
    if (i == 4) return "";
    return map.substr(0, i);
}

void collectTokens(const KV& kv, std::map<std::string, std::string>& out) {
    for (const auto& c : kv.children)
        if (!c.isBlock) out[lower(c.key)] = c.value;
}

} // namespace

std::string decodeTextToUtf8(const Bytes& d) {
    if (d.size() >= 2 && d[0] == 0xFF && d[1] == 0xFE) return decodeUtf16(d, 2, true);
    if (d.size() >= 2 && d[0] == 0xFE && d[1] == 0xFF) return decodeUtf16(d, 2, false);
    if (d.size() >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) return std::string(d.begin() + 3, d.end());
    // No BOM: heuristic for UTF-16 (ASCII text has NUL in every other byte).
    if (d.size() >= 4) {
        size_t even = 0, odd = 0, n = std::min<size_t>(d.size(), 256) & ~size_t(1);
        for (size_t i = 0; i < n; i += 2) { even += d[i] == 0; odd += d[i + 1] == 0; }
        if (odd > n / 4 && even == 0) return decodeUtf16(d, 0, true);
        if (even > n / 4 && odd == 0) return decodeUtf16(d, 0, false);
    }
    return std::string(d.begin(), d.end());
}

std::string parseChapterCfgMap(const std::string& text) {
    std::string result;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find_first_of("\r\n", pos);
        std::string line = text.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        for (const auto& cmd : parseCfgLine(line)) {
            if (cmd.size() >= 2 && lower(cmd[0]) == "map") { result = stripMapName(cmd[1]); return result; }
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return result;
}

std::vector<ChapterInfo> discoverChapters(Vfs& vfs) {
    std::vector<ChapterInfo> out;
    for (const auto& path : vfs.list("cfg/", ".cfg")) {
        std::string p = normalizePath(path);
        if (p.rfind("cfg/chapter", 0) != 0) continue;
        std::string rest = p.substr(11);                       // "<N>.cfg"
        if (rest.size() < 5 || rest.compare(rest.size() - 4, 4, ".cfg") != 0) continue;
        std::string digits = rest.substr(0, rest.size() - 4);
        if (digits.empty() || digits.size() > 6 ||
            !std::all_of(digits.begin(), digits.end(), [](char c) { return std::isdigit((unsigned char)c); }))
            continue;                                          // skips chapter1_coop etc.
        auto bytes = vfs.read(p);
        if (!bytes) continue;
        std::string map = parseChapterCfgMap(decodeTextToUtf8(*bytes));
        if (map.empty()) continue;
        ChapterInfo ci;
        ci.number = std::atoi(digits.c_str());
        ci.startMap = map;
        out.push_back(std::move(ci));
    }
    std::sort(out.begin(), out.end(), [](const ChapterInfo& a, const ChapterInfo& b) { return a.number < b.number; });
    out.erase(std::unique(out.begin(), out.end(), [](const ChapterInfo& a, const ChapterInfo& b) { return a.number == b.number; }), out.end());

    std::map<std::string, std::string> tokens;
    if (auto loc = vfs.read("resource/portal2_english.txt")) {
        KV root = parseKeyValues(decodeTextToUtf8(*loc));
        if (const KV* lang = root.find("lang")) {
            if (const KV* t = lang->find("Tokens")) collectTokens(*t, tokens);
        } else if (const KV* t = root.find("Tokens")) collectTokens(*t, tokens);
    }
    for (auto& ci : out) {
        std::string n = std::to_string(ci.number);
        auto it = tokens.find("portal2_chapter" + n + "_title");
        ci.title = (it != tokens.end() && !it->second.empty()) ? it->second : "Chapter " + n;
        it = tokens.find("portal2_chapter" + n + "_subtitle");
        if (it != tokens.end()) ci.subtitle = it->second;
        std::string thumb = "materials/vgui/chapters/chapter" + n + ".vtf";
        if (vfs.exists(thumb)) ci.thumbnailMaterial = thumb;
    }
    return out;
}

// ---------------------------------------------------------------- Progress

static int indexOf(const std::vector<std::string>& v, const std::string& s) {
    for (size_t i = 0; i < v.size(); ++i) if (v[i] == s) return (int)i;
    return -1;
}

int Progress::chapterOf(const std::string& rawMap) const {
    std::string map = stripMapName(rawMap);
    if (map.empty()) return 0;
    for (const auto& c : chapters_) if (c.startMap == map) return c.number;
    int idx = indexOf(data.learnedOrder, map);
    for (int i = idx - 1; i >= 0; --i)
        for (const auto& c : chapters_) if (c.startMap == data.learnedOrder[i]) return c.number;
    // Act-prefix heuristic: last chapter in the same act whose start map sorts <= map, else the act's first chapter.
    std::string act = actPrefix(map);
    if (act.empty()) return 0;
    int best = 0, first = 0;
    for (const auto& c : chapters_) {
        if (actPrefix(c.startMap) != act) continue;
        if (!first) first = c.number;
        if (c.startMap <= map) best = c.number;
    }
    return best ? best : first;
}

void Progress::onMapStarted(const std::string& rawMap) {
    std::string map = stripMapName(rawMap);
    if (map.empty()) return;
    data.lastMap = map;
    int ch = chapterOf(map);
    if (ch == 0) return;                          // unknown / custom map: don't disturb campaign state
    data.chapter = ch;
    if (indexOf(data.learnedOrder, map) < 0) data.learnedOrder.push_back(map);
    bool advance = ch > data.furthestChapter;
    if (!advance && ch == data.furthestChapter) {
        int a = indexOf(data.learnedOrder, map), b = indexOf(data.learnedOrder, data.furthestMap);
        advance = data.furthestMap.empty() || a > b;
    }
    if (advance) { data.furthestChapter = ch; data.furthestMap = map; }
}

void Progress::onLevelChange(const std::string& rawFrom, const std::string& rawTo) {
    std::string from = stripMapName(rawFrom), to = stripMapName(rawTo);
    if (to.empty()) return;
    if (!from.empty() && chapterOf(from) != 0 && indexOf(data.learnedOrder, from) < 0)
        data.learnedOrder.push_back(from);
    bool fromKnown = !from.empty() && chapterOf(from) != 0;
    if ((fromKnown || chapterOf(to) != 0) && indexOf(data.learnedOrder, to) < 0)
        data.learnedOrder.push_back(to);
    onMapStarted(to);
}

void Progress::onCampaignFinished() {
    data.completed = true;
    if (!chapters_.empty()) {
        data.furthestChapter = std::max(data.furthestChapter, chapters_.back().number);
        if (data.furthestChapter == chapters_.back().number && data.furthestMap.empty())
            data.furthestMap = chapters_.back().startMap;
    }
}

MenuPhase Progress::phase() const {
    if (data.completed) return MenuPhase::Completed;
    if (data.chapter == 0 && data.furthestChapter == 0) return MenuPhase::Fresh;
    return MenuPhase::InProgress;
}

Progress Progress::load(const std::string& path) {
    Progress p;
    p.path_ = path;
    std::ifstream f(path, std::ios::binary);
    if (!f) return p;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "chapter") p.data.chapter = std::atoi(v.c_str());
        else if (k == "lastMap") p.data.lastMap = v;
        else if (k == "furthestMap") p.data.furthestMap = v;
        else if (k == "furthestChapter") p.data.furthestChapter = std::atoi(v.c_str());
        else if (k == "completed") p.data.completed = (v == "1" || v == "true");
        else if (k == "playSeconds") p.data.playSeconds = std::atof(v.c_str());
        else if (k == "order") { if (!v.empty()) p.data.learnedOrder.push_back(v); }
    }
    if (p.data.chapter < 0) p.data.chapter = 0;
    if (p.data.furthestChapter < 0) p.data.furthestChapter = 0;
    if (!(p.data.playSeconds >= 0)) p.data.playSeconds = 0;
    return p;
}

bool Progress::save() const {
    if (path_.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path target(path_);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    std::string tmp = path_ + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.3f", data.playSeconds);
        f << "version=1\n"
          << "chapter=" << data.chapter << "\n"
          << "lastMap=" << data.lastMap << "\n"
          << "furthestMap=" << data.furthestMap << "\n"
          << "furthestChapter=" << data.furthestChapter << "\n"
          << "completed=" << (data.completed ? 1 : 0) << "\n"
          << "playSeconds=" << buf << "\n";
        for (const auto& m : data.learnedOrder) f << "order=" << m << "\n";
        f.flush();
        if (!f) { fs::remove(tmp, ec); return false; }
    }
    fs::rename(tmp, target, ec);
    if (ec) { fs::remove(tmp, ec); return false; }
    return true;
}

// ---------------------------------------------------------------- background

MenuBackground chooseBackground(const Progress& progress, const std::vector<ChapterInfo>& chapters, Vfs& vfs) {
    MenuBackground bg;
    if (chapters.empty()) return bg;
    size_t target = 0;
    switch (progress.phase()) {
    case MenuPhase::Fresh: target = 0; break;
    case MenuPhase::Completed: target = chapters.size() - 1; break;
    case MenuPhase::InProgress: {
        int want = progress.data.furthestChapter ? progress.data.furthestChapter : progress.data.chapter;
        target = 0;
        for (size_t i = 0; i < chapters.size(); ++i) if (chapters[i].number <= want) target = i;
        break;
    }
    }
    bg.chapter = chapters[target].number;
    bg.thumbnailMaterial = chapters[target].thumbnailMaterial;
    // Prefer the target chapter's start map; fall back to earlier chapters whose map is actually installed.
    for (size_t i = target + 1; i-- > 0;) {
        if (vfs.exists("maps/" + chapters[i].startMap + ".bsp")) {
            bg.map = chapters[i].startMap;
            if (i != target) { bg.chapter = chapters[i].number; bg.thumbnailMaterial = chapters[i].thumbnailMaterial; }
            break;
        }
    }
    return bg;
}

} // namespace rf
