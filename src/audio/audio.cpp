// Refract audio system (clean-room, MIT): SDL3 output, clip cache, soundscripts, soundscapes. See audio.h.
#include "audio/audio.h"
#include "audio/mixer.h"
#include "audio/soundscripts.h"
#include "core/log.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdlib>
#include <list>
#include <random>
#include <unordered_map>
#include <unordered_set>

namespace rf {

using namespace audio;

namespace {

constexpr int kLevelTag = 1;
constexpr size_t kCacheBudget = 192u * 1024 * 1024;

class AudioImpl final : public Audio {
public:
    AudioImpl(Vfs& vfs, int rate, bool offline) : vfs_(vfs), mixer_(rate), offline_(offline), rng_(0x5EF2A11u) {
        if (const char* e = std::getenv("REFRACT_AUDIO_LOG")) logPlays_ = e[0] && e[0] != '0';
    }
    ~AudioImpl() override {
        if (stream_) SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
        if (sdlInited_) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }

    bool openDevice() {
        SDL_AudioSpec spec{SDL_AUDIO_F32, 2, mixer_.rate()};
        stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &AudioImpl::callback, this);
        if (!stream_) { RF_LOG("audio: no output device (%s) - running silently", SDL_GetError()); return false; }
        SDL_ResumeAudioStreamDevice(stream_);
        RF_LOG("audio: %s output, %d Hz stereo", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", mixer_.rate());
        return true;
    }
    bool sdlInited_ = false;

    // ---------------------------------------------------------- Audio interface
    SoundHandle play(const std::string& nameOrFile, const SoundParams& p) override { return playInternal(nameOrFile, p, 0); }
    void stop(SoundHandle h) override { mixer_.stop(h, 0.02f); }
    void stopEntity(int entity, const std::string& nameOrFile) override {
        mixer_.stopEntity(entity, nameOrFile.empty() ? "" : stripSoundChars(nameOrFile), 0.02f);
    }
    bool playing(SoundHandle h) const override { return mixer_.playing(h); }
    float duration(const std::string& nameOrFile) override {
        ensureScripts();
        SoundFlags fl;
        std::string bare = stripSoundChars(nameOrFile, &fl);
        if (const SoundScript* s = scripts_.find(bare)) {
            if (s->waves.empty()) return 0;
            SoundFlags wf;
            auto c = clip(stripSoundChars(s->waves[0], &wf), fl.stream || wf.stream);
            float pitch = (s->pitchMin + s->pitchMax) * 0.005f;
            return c ? (float)(c->seconds() / std::max(0.05f, pitch)) : 0.f;
        }
        auto c = clip(bare, fl.stream);
        return c ? (float)c->seconds() : 0.f;
    }
    void setPosition(SoundHandle h, Vec3 pos) override { mixer_.setPosition(h, pos); }
    void setVolume(SoundHandle h, float v) override { mixer_.setVolume(h, v * baseVolume(h)); }
    void setPitch(SoundHandle h, float pitch) override { mixer_.setPitch(h, pitch); }
    void fadeTo(SoundHandle h, float volume, float seconds, bool stopAtEnd) override { mixer_.fadeTo(h, volume, seconds, stopAtEnd); }
    void setListener(Vec3 pos, Vec3 fwd, Vec3 up) override { lpos_ = pos; mixer_.setListener(pos, fwd, up); }
    void setChannelVolume(SoundChannel c, float v) override { mixer_.setChannelVolume((int)c, v); }
    void setMasterVolume(float v) override { mixer_.setMasterVolume(v); }
    void setPaused(bool p) override { paused_ = p; mixer_.setPaused(p); }
    void stopAll() override {
        mixer_.stopAll(0.03f);
        scape_.clear(); randoms_.clear();
        for (auto& pos : scapePos_) pos.first = false;
        baseVol_.clear();
    }
    bool hasDevice() const override { return stream_ != nullptr; }
    int sampleRate() const override { return mixer_.rate(); }
    int activeVoices() const override { return mixer_.voiceCount(); }
    std::string soundscape() const override { return scape_; }
    void setSoundscapePosition(int index, const Vec3* pos) override {
        if (index < 0 || index >= 8) return;
        scapePos_[index] = {pos != nullptr, pos ? *pos : Vec3{}};
    }
    bool hasSound(const std::string& nameOrFile) override {
        ensureScripts();
        std::string bare = stripSoundChars(nameOrFile);
        if (scripts_.find(bare)) return true;
        return !resolveFile(bare).empty();
    }
    void reloadScripts() override {
        stopAll();
        scripts_.clear(); scapes_.clear();
        cache_.clear(); cacheOrder_.clear(); cacheBytes_ = 0;
        logged_.clear();
        scriptsLoaded_ = false;
        ensureScripts();
    }
    void onMapLoaded(const std::string& map) override {
        ensureScripts();
        scripts_.removeTag(kLevelTag);
        int n = scripts_.loadFile(vfs_, "maps/" + map + "_level_sounds.txt", kLevelTag);
        if (n > 0) RF_LOG("audio: %d level sound entries from maps/%s_level_sounds.txt", n, map.c_str());
        int m = scapes_.loadFile(vfs_, "scripts/soundscapes_" + map + ".txt");
        if (m > 0) RF_LOG("audio: %d map soundscapes from scripts/soundscapes_%s.txt", m, map.c_str());
    }
    void renderOffline(float* out, int frames) override { mixer_.render(out, frames); }

    void setSoundscape(const std::string& name) override {
        ensureScripts();
        if (lowerStr(name) == lowerStr(scape_)) return;
        if (scapeGroup_) mixer_.stopGroup(scapeGroup_, 1.5f);
        randoms_.clear();
        scape_ = name;
        scapeGroup_ = 0;
        if (name.empty()) return;
        const Soundscape* sc = scapes_.find(name);
        if (!sc) { logOnce("scape:" + lowerStr(name), "audio: soundscape '" + name + "' not found in the soundscape scripts"); return; }
        scapeGroup_ = nextGroup_++;
        startScape(*sc, 1.f, -1, 0);
        RF_LOG("audio: soundscape %s", sc->name.c_str());
    }

    void update(float dt) override {
        if (dt <= 0) return;
        if (!stream_ && !offline_) {
            // no device: advance the mixer silently so voices finish and playing() behaves
            int frames = (int)(dt * mixer_.rate() + carry_);
            carry_ = dt * mixer_.rate() + carry_ - frames;
            if (frames > 0) {
                if (sink_.size() < (size_t)frames * 2) sink_.resize((size_t)frames * 2);
                mixer_.render(sink_.data(), frames);
            }
        }
        if (!paused_) {
            time_ += dt;
            updateRandoms();
        }
        occlTimer_ -= dt;
        if (occluded && occlTimer_ <= 0) {
            occlTimer_ = 0.15f;
            int n = 0;
            for (auto& v : mixer_.voices()) {
                if (!v.positional || n++ >= 32) continue;
                mixer_.setOcclusion(v.handle, occluded(lpos_, v.pos) ? 0.45f : 1.f);
            }
        }
        if (baseVol_.size() > 512) {
            for (auto it = baseVol_.begin(); it != baseVol_.end();) it = mixer_.playing(it->first) ? std::next(it) : baseVol_.erase(it);
        }
    }

    // ---------------------------------------------------------- internals
    static void SDLCALL callback(void* ud, SDL_AudioStream* s, int additional, int) {
        auto* self = (AudioImpl*)ud;
        int frames = additional / (int)(sizeof(float) * 2);
        float buf[1024 * 2];
        while (frames > 0) {
            int n = std::min(frames, 1024);
            self->mixer_.render(buf, n);
            SDL_PutAudioStreamData(s, buf, n * (int)sizeof(float) * 2);
            frames -= n;
        }
    }

    void logOnce(const std::string& key, const std::string& msg) {
        if (logged_.insert(key).second) RF_LOG("%s", msg.c_str());
    }

    void ensureScripts() {
        if (scriptsLoaded_) return;
        scriptsLoaded_ = true;
        int f = scripts_.loadManifest(vfs_);
        int g = scapes_.loadManifest(vfs_);
        if (f || g) RF_LOG("audio: %zu sound entries from %d soundscripts, %zu soundscapes from %d files", scripts_.size(), f, scapes_.size(), g);
    }

    // sound/ relative path -> vfs path that exists ("" if none). Tries the other extension (.wav <-> .mp3).
    std::string resolveFile(const std::string& bare) {
        std::string p = normalizePath(bare);
        if (p.rfind("sound/", 0) == 0) p = p.substr(6);
        if (p.empty()) return "";
        std::string full = "sound/" + p;
        if (vfs_.exists(full)) return full;
        size_t dot = full.rfind('.');
        if (dot != std::string::npos) {
            std::string ext = full.substr(dot), stem = full.substr(0, dot);
            if (ext == ".wav" && vfs_.exists(stem + ".mp3")) return stem + ".mp3";
            if (ext == ".mp3" && vfs_.exists(stem + ".wav")) return stem + ".wav";
        }
        return "";
    }

    std::shared_ptr<const Clip> clip(const std::string& bare, bool stream) {
        std::string key = normalizePath(bare);
        if (key.rfind("sound/", 0) == 0) key = key.substr(6);
        auto it = cache_.find(key);
        if (it != cache_.end()) {
            cacheOrder_.splice(cacheOrder_.end(), cacheOrder_, it->second.order);
            return it->second.clip;
        }
        std::string path = resolveFile(key);
        if (path.empty()) { logOnce("file:" + key, "audio: missing sound file sound/" + key); return nullptr; }
        auto bytes = vfs_.read(path);
        if (!bytes) { logOnce("file:" + key, "audio: cannot read " + path); return nullptr; }
        std::string err;
        auto data = std::make_shared<const Bytes>(std::move(*bytes));
        auto c = loadClip(path, data, stream, err);
        if (!c) { logOnce("file:" + key, "audio: cannot decode " + path + ": " + err); return nullptr; }
        cacheOrder_.push_back(key);
        cache_[key] = {c, std::prev(cacheOrder_.end())};
        cacheBytes_ += c->memoryBytes();
        evict();
        return c;
    }
    void evict() {
        auto it = cacheOrder_.begin();
        while (cacheBytes_ > kCacheBudget && it != cacheOrder_.end()) {
            auto ce = cache_.find(*it);
            if (ce != cache_.end() && ce->second.clip.use_count() == 1) {
                cacheBytes_ -= ce->second.clip->memoryBytes();
                cache_.erase(ce);
                it = cacheOrder_.erase(it);
            } else ++it;
        }
    }

    float rnd(float a, float b) { if (b <= a) return a; return std::uniform_real_distribution<float>(a, b)(rng_); }
    int rndi(int n) { return n <= 1 ? 0 : std::uniform_int_distribution<int>(0, n - 1)(rng_); }

    float baseVolume(SoundHandle h) const { auto it = baseVol_.find(h); return it == baseVol_.end() ? 1.f : it->second; }

    SoundHandle playInternal(const std::string& nameOrFile, const SoundParams& p, uint32_t group) {
        ensureScripts();
        SoundFlags fl;
        std::string bare = stripSoundChars(nameOrFile, &fl);
        if (bare.empty()) return 0;
        const SoundScript* s = scripts_.find(bare);
        std::string file;
        float vol = 1, pitch = 1, lvl;
        int chan = 0;
        if (s) {
            if (s->waves.empty()) { logOnce("empty:" + lowerStr(bare), "audio: soundscript entry '" + s->name + "' has no waves"); return 0; }
            int n = (int)s->waves.size(), idx = rndi(n);
            auto& last = lastWave_[lowerStr(s->name)];
            if (n > 1 && idx == last) idx = (idx + 1 + rndi(n - 1)) % n;
            last = idx;
            SoundFlags wf;
            file = stripSoundChars(s->waves[idx], &wf);
            fl.merge(wf);
            vol = rnd(s->volMin, s->volMax);
            pitch = rnd(s->pitchMin, s->pitchMax) / 100.f;
            lvl = s->hasSoundlevel ? rnd(s->lvlMin, s->lvlMax) : 75.f;
            chan = s->channelIndex;
        } else {
            std::string lb = lowerStr(bare);
            bool looksFile = lb.find('/') != std::string::npos || lb.size() > 4 && (lb.substr(lb.size() - 4) == ".wav" || lb.substr(lb.size() - 4) == ".mp3");
            if (!looksFile) { logOnce("name:" + lb, "audio: unknown soundscript entry '" + bare + "'"); return 0; }
            file = bare;
            lvl = p.attenuation > 0 ? soundlevelFromAttenuation(p.attenuation) : 0.f;
            if (lb.rfind("music/", 0) == 0 || lb.rfind("sound/music/", 0) == 0) chan = (int)SoundChannel::Music;
        }
        if (fl.sentence) { logOnce("sentence:" + lowerStr(bare), "audio: sentence sounds ('!') are not supported: " + nameOrFile); return 0; }
        if (p.soundlevel >= 0) lvl = p.soundlevel;
        if (p.channel != SoundChannel::Effects) chan = (int)p.channel;
        auto c = clip(file, fl.stream);
        if (!c) return 0;
        VoiceParams vp;
        vp.clip = c;
        vp.volume = std::max(0.f, vol * p.volume);
        vp.pitch = pitch * p.pitch;
        vp.loop = p.loop;
        vp.positional = p.positional && lvl > 0;
        vp.pos = p.pos;
        vp.soundlevel = lvl;
        vp.channel = chan;
        vp.omni = fl.omni;
        vp.spatialStereo = fl.spatialStereo;
        vp.fadeIn = p.fadeIn;
        vp.entity = p.entity;
        vp.name = s ? s->name : bare;
        vp.group = group;
        std::string playedName = vp.name;
        SoundHandle h = mixer_.play(std::move(vp));
        if (logPlays_)
            RF_LOG("audio: play %s -> %s (handle %u, %s, vol %.2f, pitch %.2f, %.0f dB)", playedName.c_str(), c->path.c_str(), h,
                   p.positional ? "3d" : "2d", vol * p.volume, pitch * p.pitch, lvl);
        if (h) {
            baseVol_[h] = vol;
            if (s && onSoundStarted) onSoundStarted(s->name, (float)(c->seconds() / std::max(0.05f, pitch * p.pitch)));
        }
        return h;
    }

    // ---------------------------------------------------------- soundscapes
    struct RandomState { const Soundscape::Random* r; float vol; int pos; float next; };

    bool scapePosition(int idx, Vec3& out) const {
        if (idx < 0 || idx >= 8 || !scapePos_[idx].first) return false;
        out = scapePos_[idx].second; return true;
    }

    void startScape(const Soundscape& sc, float vol, int posOverride, int depth) {
        if (depth > 8) { logOnce("scapedepth:" + lowerStr(sc.name), "audio: soundscape nesting too deep at " + sc.name); return; }
        for (const auto& l : sc.loops) {
            SoundParams p;
            p.volume = l.volume * vol;
            p.pitch = l.pitch / 100.f;
            p.loop = true;
            p.channel = SoundChannel::Ambient;
            p.fadeIn = 1.5f;
            int pi = posOverride >= 0 ? posOverride : l.position;
            Vec3 pos;
            if (l.soundlevel > 0 && scapePosition(pi, pos)) { p.positional = true; p.pos = pos; p.soundlevel = l.soundlevel; }
            else p.soundlevel = 0;
            playInternal(l.wave, p, scapeGroup_);
        }
        for (const auto& r : sc.randoms)
            randoms_.push_back({&r, vol, posOverride >= 0 ? posOverride : r.position, time_ + rnd(r.tMin, r.tMax)});
        for (const auto& sub : sc.subs) {
            const Soundscape* s2 = scapes_.find(sub.name);
            if (!s2) { logOnce("scape:" + lowerStr(sub.name), "audio: soundscape '" + sub.name + "' (used by " + sc.name + ") not found"); continue; }
            if (s2 == &sc) continue;
            startScape(*s2, vol * sub.volume, sub.positionOverride >= 0 ? sub.positionOverride : posOverride, depth + 1);
        }
    }

    void updateRandoms() {
        for (auto& rs : randoms_) {
            if (time_ < rs.next) continue;
            const auto& r = *rs.r;
            rs.next = time_ + std::max(0.1f, rnd(r.tMin, r.tMax));
            SoundParams p;
            p.volume = rnd(r.vMin, r.vMax) * rs.vol;
            p.pitch = rnd(r.pMin, r.pMax) / 100.f;
            p.channel = SoundChannel::Ambient;
            float lvl = rnd(r.lvlMin, r.lvlMax);
            Vec3 pos;
            if (r.randomPosition && lvl > 0) {
                float a = rnd(0.f, 2 * kPi), d = rnd(200.f, 600.f);
                p.positional = true; p.pos = lpos_ + Vec3{std::cos(a) * d, std::sin(a) * d, rnd(-50.f, 200.f)}; p.soundlevel = lvl;
            } else if (lvl > 0 && scapePosition(rs.pos, pos)) { p.positional = true; p.pos = pos; p.soundlevel = lvl; }
            else p.soundlevel = 0;
            playInternal(r.waves[rndi((int)r.waves.size())], p, scapeGroup_);
        }
    }

    Vfs& vfs_;
    Mixer mixer_;
    bool offline_;
    SDL_AudioStream* stream_ = nullptr;
    std::mt19937 rng_;
    SoundScriptDb scripts_;
    SoundscapeDb scapes_;
    bool scriptsLoaded_ = false;
    struct CacheEntry { std::shared_ptr<const Clip> clip; std::list<std::string>::iterator order; };
    std::unordered_map<std::string, CacheEntry> cache_;
    std::list<std::string> cacheOrder_;
    size_t cacheBytes_ = 0;
    std::unordered_set<std::string> logged_;
    std::unordered_map<std::string, int> lastWave_;
    std::unordered_map<SoundHandle, float> baseVol_;
    std::vector<float> sink_;
    float carry_ = 0;
    bool paused_ = false, logPlays_ = false;
    float time_ = 0, occlTimer_ = 0;
    Vec3 lpos_;
    std::string scape_;
    uint32_t scapeGroup_ = 0, nextGroup_ = 1;
    std::vector<RandomState> randoms_;
    std::pair<bool, Vec3> scapePos_[8] = {};
};

} // namespace

Audio* Audio::create(Vfs& vfs) {
    bool wantDevice = true;
    if (const char* e = std::getenv("REFRACT_NO_AUDIO")) wantDevice = !(e[0] && e[0] != '0');
    bool inited = false;
    int rate = 48000;
    if (wantDevice) {
        if (SDL_WasInit(SDL_INIT_AUDIO) || (inited = SDL_InitSubSystem(SDL_INIT_AUDIO))) {
            SDL_AudioSpec spec{}; int frames = 0;
            if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &frames) && spec.freq >= 22050 && spec.freq <= 192000)
                rate = spec.freq;
        } else {
            RF_LOG("audio: SDL audio init failed (%s) - running silently", SDL_GetError());
            wantDevice = false;
        }
    }
    auto* a = new AudioImpl(vfs, rate, false);
    a->sdlInited_ = inited;
    if (wantDevice) a->openDevice();
    return a;
}

Audio* Audio::createOffline(Vfs& vfs, int rate) { return new AudioImpl(vfs, rate, true); }

} // namespace rf
