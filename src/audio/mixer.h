#pragma once
// Software mixer (clean-room): voices over decoded or streamed clips, linear-interpolation resampling with pitch,
// per-channel volumes, Source-style soundlevel distance falloff, stereo panning from the listener frame, fades,
// pause. Device independent: Audio feeds render() to SDL, tests call render() offline.
#include "audio/decode.h"
#include "core/math.h"
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rf::audio {

constexpr int kNumChannels = 5;           // matches rf::SoundChannel (Effects, Voice, Music, Ambient, UI)
constexpr int kChannelUI = 4;

// A loaded sound file. Immutable after creation; shared by voices and the clip cache.
struct Clip {
    std::string path;
    int channels = 1, rate = 44100;
    int64_t frames = 0;
    int64_t loopStart = -1, loopEnd = -1;   // from cue/smpl chunks
    bool streamed = false;
    std::vector<int16_t> pcm;               // !streamed: interleaved PCM
    std::shared_ptr<const Bytes> file;      // streamed: whole encoded file, decoded per voice while playing
    double seconds() const { return rate > 0 ? (double)frames / rate : 0.0; }
    size_t memoryBytes() const { return pcm.size() * 2 + (file ? file->size() : 0); }
};

// Load a clip: small files are decoded to PCM, long ones (or `forceStream`) keep the encoded bytes for streaming.
std::shared_ptr<Clip> loadClip(const std::string& path, std::shared_ptr<const Bytes> data, bool forceStream, std::string& err);

// Source "soundlevel" (dB) helpers. 0 = no attenuation (heard everywhere at full volume).
float soundlevelMaxDistance(float soundlevelDb);       // distance (units) where the sound fades out completely
float soundlevelForRadius(float radius);                // inverse of soundlevelMaxDistance
float soundlevelFromAttenuation(float attn);            // ATTN-style factor (0.8 = normal) -> dB
float distanceGain(float soundlevelDb, float dist);     // 0..1

struct VoiceParams {
    std::shared_ptr<const Clip> clip;
    float volume = 1.f;
    float pitch = 1.f;
    bool loop = false;            // loop the whole clip when it has no loop points (clip loop points always loop)
    bool positional = false;
    Vec3 pos;
    float soundlevel = 75.f;      // dB, used when positional
    int channel = 0;              // SoundChannel index
    bool omni = false;            // '@': attenuate but don't pan
    bool spatialStereo = false;   // ')': keep both channels of a stereo file when panning
    float fadeIn = 0.f;           // seconds
    int entity = -1;
    std::string name;             // soundscript name or file (for stopEntity)
    uint32_t group = 0;           // free tag (soundscape layers)
};

class Mixer {
public:
    explicit Mixer(int rate = 48000);
    ~Mixer();
    int rate() const { return rate_; }

    uint32_t play(VoiceParams p);
    void stop(uint32_t h, float fade = 0.01f);
    void stopEntity(int entity, const std::string& name, float fade = 0.01f);
    void stopGroup(uint32_t group, float fade);
    void stopAll(float fade = 0.01f);
    bool playing(uint32_t h) const;
    void setVolume(uint32_t h, float v);
    void setPitch(uint32_t h, float p);
    void setPosition(uint32_t h, Vec3 pos);
    void setOcclusion(uint32_t h, float gain);        // 1 = clear line of sight
    void fadeTo(uint32_t h, float target, float seconds, bool stopAtEnd);

    void setListener(Vec3 pos, Vec3 fwd, Vec3 up);
    void setChannelVolume(int c, float v);
    void setMasterVolume(float v);
    void setPaused(bool p);
    bool paused() const { return paused_; }

    // Mix `frames` stereo frames (interleaved L R floats) into out (overwritten).
    void render(float* out, int frames);

    // ---- introspection (tests / debug / occlusion polling)
    int voiceCount() const;
    struct VoiceState { uint32_t handle; bool positional; Vec3 pos; int channel; float gainL, gainR; double position; };
    std::vector<VoiceState> voices() const;
    int maxVoices = 128;

private:
    struct Voice;
    Voice* find(uint32_t h) const;
    void computeGains(Voice& v, float& gl, float& gr, float& gl2, float& gr2) const;
    int rate_;
    std::vector<std::unique_ptr<Voice>> voices_;
    uint32_t nextHandle_ = 1;
    Vec3 lpos_{0, 0, 0}, lfwd_{1, 0, 0}, lup_{0, 0, 1};
    float chanVol_[kNumChannels] = {1, 1, 1, 1, 1};
    float master_ = 1.f;
    bool paused_ = false;
    mutable std::mutex m_;
    std::vector<float> scratch_;
};

} // namespace rf::audio
