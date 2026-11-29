// Soundscript / soundscape parsing (clean-room, MIT). See soundscripts.h.
#include "audio/soundscripts.h"
#include "core/log.h"
#include "formats/keyvalues.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace rf::audio {

std::string lowerStr(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

void SoundFlags::merge(const SoundFlags& o) {
    stream |= o.stream; dryMix |= o.dryMix; omni |= o.omni; spatialStereo |= o.spatialStereo; directional |= o.directional;
    doppler |= o.doppler; distVariant |= o.distVariant; fastPitch |= o.fastPitch; sentence |= o.sentence; userVox |= o.userVox;
    other |= o.other;
}

std::string stripSoundChars(const std::string& s, SoundFlags* f) {
    size_t i = 0;
    SoundFlags tmp; SoundFlags& fl = f ? *f : tmp;
    while (i < s.size()) {
        char c = s[i];
        if (c == '*') fl.stream = true;
        else if (c == '#') fl.dryMix = true;
        else if (c == '@') fl.omni = true;
        else if (c == ')') fl.spatialStereo = true;
        else if (c == '<') fl.directional = true;
        else if (c == '>') fl.doppler = true;
        else if (c == '^') fl.distVariant = true;
        else if (c == '}') fl.fastPitch = true;
        else if (c == '!') fl.sentence = true;
        else if (c == '?') fl.userVox = true;
        else if (c == '&' || c == '~' || c == '$' || c == '(') fl.other = true;
        else break;
        i++;
    }
    return s.substr(i);
}

float parseVolumeToken(const std::string& s0) {
    std::string s = lowerStr(trim(s0));
    if (s == "vol_norm") return 1.f;
    return (float)std::atof(s.c_str());
}
float parsePitchToken(const std::string& s0) {
    std::string s = lowerStr(trim(s0));
    if (s == "pitch_norm") return 100.f;
    if (s == "pitch_low") return 95.f;
    if (s == "pitch_high") return 120.f;
    return (float)std::atof(s.c_str());
}
float parseSoundlevelToken(const std::string& s0) {
    std::string s = lowerStr(trim(s0));
    if (s.rfind("sndlvl_", 0) == 0) {
        std::string r = s.substr(7);
        if (r == "none") return 0;
        if (r == "norm") return 75;
        if (r == "idle" || r == "talking") return 60;
        if (r == "static") return 66;
        if (r == "gunfire") return 140;
        if (!r.empty() && std::isdigit((unsigned char)r[0])) return (float)std::atof(r.c_str());   // "70db"
        return 75;
    }
    if (s.rfind("attn_", 0) == 0) {   // ATTN_* names occasionally used in place of a soundlevel
        if (s == "attn_none") return 0;
        if (s == "attn_norm") return 75;
        if (s == "attn_idle") return 60;
        if (s == "attn_static") return 66;
        if (s == "attn_ricochet") return 65;
        if (s == "attn_gunfire") return 140;
        return 75;
    }
    return (float)std::atof(s.c_str());
}

bool parseRange(const std::string& s, float& lo, float& hi, float (*conv)(const std::string&)) {
    std::string t = trim(s);
    if (t.empty()) return false;
    size_t c = t.find(',');
    if (c == std::string::npos) { lo = hi = conv(t); return true; }
    lo = conv(t.substr(0, c)); hi = conv(t.substr(c + 1));
    if (hi < lo) std::swap(lo, hi);
    return true;
}

// ------------------------------------------------------------------ soundscripts
static void collectWaves(const KV& block, std::vector<std::string>& out) {
    for (const KV& c : block.children) {
        std::string k = lowerStr(c.key);
        if (k == "wave" && !c.isBlock && !c.value.empty()) out.push_back(c.value);
        else if (k == "rndwave" && c.isBlock) collectWaves(c, out);
    }
}

int SoundScriptDb::loadText(const std::string& text, const std::string& path, int tag) {
    KV root = parseKeyValues(text);
    int n = 0;
    for (const KV& e : root.children) {
        if (!e.isBlock || e.key.empty()) continue;
        SoundScript s;
        s.name = e.key; s.file = path; s.tag = tag;
        for (const KV& c : e.children) {
            std::string k = lowerStr(c.key);
            if (c.isBlock) continue;
            if (k == "channel") s.channel = [](std::string v) { for (auto& ch : v) ch = (char)std::toupper((unsigned char)ch); return trim(v); }(c.value);
            else if (k == "volume") parseRange(c.value, s.volMin, s.volMax, parseVolumeToken);
            else if (k == "pitch") parseRange(c.value, s.pitchMin, s.pitchMax, parsePitchToken);
            else if (k == "soundlevel") s.hasSoundlevel = parseRange(c.value, s.lvlMin, s.lvlMax, parseSoundlevelToken);
            else if (k == "attenuation") {
                float lo, hi;
                if (parseRange(c.value, lo, hi, [](const std::string& v) {
                        std::string l = lowerStr(trim(v));
                        if (l.rfind("attn_", 0) == 0) return parseSoundlevelToken(l);
                        float a = (float)std::atof(l.c_str());
                        return a <= 0 ? 0.f : 50.f + 20.f / a;   // attenuation factor -> dB (0.8 = 75 dB)
                    })) { s.lvlMin = lo; s.lvlMax = hi; s.hasSoundlevel = true; }
            } else if (k == "soundentry_version") s.version = std::atoi(c.value.c_str());
        }
        collectWaves(e, s.waves);
        // channel class: Voice for CHAN_VOICE*, Music for anything under music/, otherwise Effects
        int ci = 0;
        if (s.channel.rfind("CHAN_VOICE", 0) == 0) ci = 1;
        for (const std::string& w : s.waves) if (lowerStr(stripSoundChars(w)).rfind("music/", 0) == 0) ci = 2;
        s.channelIndex = ci;
        std::string key = lowerStr(s.name);
        auto it = byName_.find(key);
        if (tag != 0 && it != byName_.end() && it->second.tag == 0) shadowed_[key] = it->second;
        byName_[key] = std::move(s);
        n++;
    }
    files_.push_back(path);
    return n;
}

int SoundScriptDb::loadFile(Vfs& vfs, const std::string& path, int tag) {
    auto t = vfs.readText(path);
    if (!t) return -1;
    return loadText(*t, path, tag);
}

int SoundScriptDb::loadManifest(Vfs& vfs, const std::string& manifest) {
    std::vector<std::string> files;
    if (auto t = vfs.readText(manifest)) {
        KV root = parseKeyValues(*t);
        for (const KV& top : root.children)
            for (const KV& c : top.children) {
                std::string k = lowerStr(c.key);
                if (!c.isBlock && (k == "precache_file" || k == "preload_file" || (k.size() > 5 && k.substr(k.size() - 5) == "_file")))
                    files.push_back(c.value);
            }
    } else {
        for (auto& f : vfs.list("scripts/", ".txt")) {
            std::string b = f.substr(8);
            if (b.rfind("game_sounds", 0) == 0 && b != "game_sounds_manifest.txt") files.push_back(f);
        }
        if (!files.empty()) RF_LOG("audio: %s not found, loading %zu scripts/game_sounds*.txt directly", manifest.c_str(), files.size());
    }
    int loaded = 0;
    for (auto& f : files) {
        int n = loadFile(vfs, f, 0);
        if (n < 0) RF_LOG("audio: soundscript %s listed in the manifest is missing", f.c_str());
        else loaded++;
    }
    return loaded;
}

void SoundScriptDb::removeTag(int tag) {
    for (auto it = byName_.begin(); it != byName_.end();) {
        if (it->second.tag == tag) {
            auto sh = shadowed_.find(it->first);
            if (sh != shadowed_.end()) { it->second = sh->second; shadowed_.erase(sh); ++it; }
            else it = byName_.erase(it);
        } else ++it;
    }
    files_.erase(std::remove_if(files_.begin(), files_.end(), [&](const std::string& f) { return f.rfind("maps/", 0) == 0 && tag != 0; }), files_.end());
}

void SoundScriptDb::clear() { byName_.clear(); shadowed_.clear(); files_.clear(); }

const SoundScript* SoundScriptDb::find(const std::string& name) const {
    auto it = byName_.find(lowerStr(name));
    return it == byName_.end() ? nullptr : &it->second;
}

// ------------------------------------------------------------------ soundscapes
static int parsePosition(const std::string& v, bool* random) {
    std::string l = lowerStr(trim(v));
    if (l == "random") { if (random) *random = true; return -1; }
    if (l.empty()) return -1;
    return std::atoi(l.c_str());
}

int SoundscapeDb::loadText(const std::string& text) {
    KV root = parseKeyValues(text);
    int n = 0;
    for (const KV& e : root.children) {
        if (!e.isBlock || e.key.empty()) continue;
        Soundscape s; s.name = e.key;
        for (const KV& c : e.children) {
            std::string k = lowerStr(c.key);
            if (!c.isBlock) { if (k == "dsp") s.dsp = std::atoi(c.value.c_str()); continue; }
            if (k == "playlooping") {
                Soundscape::Loop l;
                for (const KV& f : c.children) {
                    std::string fk = lowerStr(f.key); float lo, hi;
                    if (fk == "volume" && parseRange(f.value, lo, hi, parseVolumeToken)) l.volume = (lo + hi) * 0.5f;
                    else if (fk == "pitch" && parseRange(f.value, lo, hi, parsePitchToken)) l.pitch = (lo + hi) * 0.5f;
                    else if (fk == "soundlevel" && parseRange(f.value, lo, hi, parseSoundlevelToken)) l.soundlevel = (lo + hi) * 0.5f;
                    else if (fk == "wave") l.wave = f.value;
                    else if (fk == "position") l.position = parsePosition(f.value, nullptr);
                }
                if (!l.wave.empty()) s.loops.push_back(l);
            } else if (k == "playrandom") {
                Soundscape::Random r;
                for (const KV& f : c.children) {
                    std::string fk = lowerStr(f.key);
                    if (fk == "time") parseRange(f.value, r.tMin, r.tMax, [](const std::string& v) { return (float)std::atof(v.c_str()); });
                    else if (fk == "volume") parseRange(f.value, r.vMin, r.vMax, parseVolumeToken);
                    else if (fk == "pitch") parseRange(f.value, r.pMin, r.pMax, parsePitchToken);
                    else if (fk == "soundlevel") parseRange(f.value, r.lvlMin, r.lvlMax, parseSoundlevelToken);
                    else if (fk == "position") r.position = parsePosition(f.value, &r.randomPosition);
                    else if (fk == "wave" && !f.isBlock) r.waves.push_back(f.value);
                    else if (fk == "rndwave" && f.isBlock) collectWaves(f, r.waves);
                }
                if (!r.waves.empty()) s.randoms.push_back(r);
            } else if (k == "playsoundscape") {
                Soundscape::Sub sub;
                for (const KV& f : c.children) {
                    std::string fk = lowerStr(f.key); float lo, hi;
                    if (fk == "name") sub.name = f.value;
                    else if (fk == "volume" && parseRange(f.value, lo, hi, parseVolumeToken)) sub.volume = (lo + hi) * 0.5f;
                    else if (fk == "positionoverride" || fk == "ambientpositionoverride") sub.positionOverride = std::atoi(f.value.c_str());
                }
                if (!sub.name.empty()) s.subs.push_back(sub);
            }
        }
        byName_[lowerStr(s.name)] = std::move(s);
        n++;
    }
    return n;
}

int SoundscapeDb::loadFile(Vfs& vfs, const std::string& path) {
    auto t = vfs.readText(path);
    if (!t) return -1;
    return loadText(*t);
}

int SoundscapeDb::loadManifest(Vfs& vfs, const std::string& manifest) {
    std::vector<std::string> files;
    if (auto t = vfs.readText(manifest)) {
        KV root = parseKeyValues(*t);
        for (const KV& top : root.children)
            for (const KV& c : top.children) if (!c.isBlock && lowerStr(c.key) == "file") files.push_back(c.value);
    } else {
        for (auto& f : vfs.list("scripts/", ".txt")) {
            std::string b = f.substr(8);
            if (b.rfind("soundscapes", 0) == 0 && b != "soundscapes_manifest.txt") files.push_back(f);
        }
    }
    int loaded = 0;
    for (auto& f : files) {
        if (loadFile(vfs, f) < 0) RF_LOG("audio: soundscape file %s is missing", f.c_str());
        else loaded++;
    }
    return loaded;
}

const Soundscape* SoundscapeDb::find(const std::string& name) const {
    auto it = byName_.find(lowerStr(name));
    return it == byName_.end() ? nullptr : &it->second;
}

} // namespace rf::audio
