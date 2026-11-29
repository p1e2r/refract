#pragma once
// Soundscripts and soundscapes (clean-room). Read from the user's own game files:
//   scripts/game_sounds_manifest.txt  ("precache_file" / "preload_file" entries) + every listed script,
//   maps/<map>_level_sounds.txt       (per-map overrides),
//   scripts/soundscapes_manifest.txt  ("file" entries) + every listed soundscape file.
#include "core/vfs.h"
#include <string>
#include <unordered_map>
#include <vector>

namespace rf::audio {

// Leading "sound characters" on a soundscript name or wave path.
struct SoundFlags {
    bool stream = false;         // '*'  stream from disk
    bool dryMix = false;         // '#'  skip DSP (reverb)
    bool omni = false;           // '@'  non-directional
    bool spatialStereo = false;  // ')'  spatialized stereo
    bool directional = false;    // '<'
    bool doppler = false;        // '>'
    bool distVariant = false;    // '^'  distance variant
    bool fastPitch = false;      // '}'
    bool sentence = false;       // '!'  sentence (not supported: logged)
    bool userVox = false;        // '?'
    bool other = false;          // '&' '~' '$' '(' (accepted, ignored)
    void merge(const SoundFlags& o);
};
// Strips every leading sound character (any order) and returns the bare name; records them in `f` if given.
std::string stripSoundChars(const std::string& s, SoundFlags* f = nullptr);

// Parsed value helpers ("0.5,0.8" ranges and the named constants used by soundscripts).
bool parseRange(const std::string& s, float& lo, float& hi, float (*conv)(const std::string&));
float parseVolumeToken(const std::string& s);       // VOL_NORM = 1
float parsePitchToken(const std::string& s);        // PITCH_NORM = 100, PITCH_LOW = 95, PITCH_HIGH = 120
float parseSoundlevelToken(const std::string& s);   // SNDLVL_NORM = 75, SNDLVL_70dB = 70, SNDLVL_NONE = 0, ...

struct SoundScript {
    std::string name;            // as written (lookup is case-insensitive)
    std::string channel;         // "CHAN_VOICE" etc. (uppercase, may be empty)
    int channelIndex = 0;        // rf::SoundChannel value derived from channel / wave paths
    float volMin = 1, volMax = 1;
    float pitchMin = 100, pitchMax = 100;     // percent
    float lvlMin = 75, lvlMax = 75;           // dB
    bool hasSoundlevel = false;
    std::vector<std::string> waves;           // raw (sound chars kept), relative to sound/
    std::string file;                         // script it came from
    int tag = 0;                              // 0 = global, 1 = level sounds
    int version = 1;                          // soundentry_version
};

class SoundScriptDb {
public:
    // Loads the manifest and every listed script. Falls back to scripts/game_sounds*.txt when there is no manifest.
    // Returns the number of script files loaded.
    int loadManifest(Vfs& vfs, const std::string& manifest = "scripts/game_sounds_manifest.txt");
    // Load one script; entries replace existing ones with the same name. Returns entries read (-1 = missing file).
    int loadFile(Vfs& vfs, const std::string& path, int tag = 0);
    int loadText(const std::string& text, const std::string& path, int tag = 0);
    void removeTag(int tag);   // drop entries from e.g. level sounds (base entries they replaced are restored)
    void clear();
    const SoundScript* find(const std::string& name) const;
    size_t size() const { return byName_.size(); }
    const std::vector<std::string>& files() const { return files_; }
private:
    std::unordered_map<std::string, SoundScript> byName_;     // lowercase name
    std::unordered_map<std::string, SoundScript> shadowed_;   // base entries replaced by tagged ones
    std::vector<std::string> files_;
};

struct Soundscape {
    std::string name;
    int dsp = -1;
    struct Loop { float volume = 1, pitch = 100, soundlevel = 0; std::string wave; int position = -1; };
    struct Random {
        float tMin = 10, tMax = 10, vMin = 1, vMax = 1, pMin = 100, pMax = 100, lvlMin = 0, lvlMax = 0;
        std::vector<std::string> waves; int position = -1; bool randomPosition = false;
    };
    struct Sub { std::string name; float volume = 1; int positionOverride = -1; };
    std::vector<Loop> loops;
    std::vector<Random> randoms;
    std::vector<Sub> subs;
};

class SoundscapeDb {
public:
    int loadManifest(Vfs& vfs, const std::string& manifest = "scripts/soundscapes_manifest.txt");
    int loadFile(Vfs& vfs, const std::string& path);
    int loadText(const std::string& text);
    void clear() { byName_.clear(); }
    const Soundscape* find(const std::string& name) const;
    size_t size() const { return byName_.size(); }
private:
    std::unordered_map<std::string, Soundscape> byName_;
};

std::string lowerStr(std::string s);

} // namespace rf::audio
