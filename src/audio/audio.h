#pragma once
// Refract audio system (clean-room). Plays sounds from the user's own game files: WAV (PCM/ADPCM) and MP3,
// soundscripts (scripts/game_sounds*.txt + manifest), soundscapes, 3D positional sources, music.
// Implementation: src/audio/*.cpp (owned by the audio agent). Other systems only use this header.
#include "core/math.h"
#include "core/vfs.h"
#include <cstdint>
#include <functional>
#include <string>

namespace rf {

using SoundHandle = uint32_t;   // 0 = invalid

enum class SoundChannel { Effects, Voice, Music, Ambient, UI };

struct SoundParams {
    bool positional = false;       // 3D: uses `pos` / attenuation, else 2D
    Vec3 pos;
    float volume = 1.f;            // 0..1 (multiplied with soundscript volume)
    float pitch = 1.f;             // 1 = normal
    float attenuation = 0.8f;      // Source "soundlevel"-style falloff factor (0 = none)
    bool loop = false;             // force looping (WAV cue points also loop)
    SoundChannel channel = SoundChannel::Effects;
    int entity = -1;               // emitting entity id (for StopSound by entity)
    // ---- extensions (defaults keep the original behaviour)
    float soundlevel = -1.f;       // dB override (e.g. from an ambient_generic radius); -1 = soundscript / attenuation
    float fadeIn = 0.f;            // seconds to fade in from silence
};
// Notes: Effects is the default channel; a soundscript's CHAN_VOICE* / music/ waves move a default-channel sound
// to Voice / Music. A non-default `channel` always wins.

class Audio {
public:
    virtual ~Audio() = default;
    // Opens the output device (SDL3 audio). Safe to call without a device (headless): plays silently.
    static Audio* create(Vfs& vfs);

    // Play a soundscript entry ("Portal.button_down") or a raw file ("buttons/button_synth_positive_01.wav",
    // relative to sound/; leading sound chars like * # ^ ) are stripped). Returns 0 if not found.
    virtual SoundHandle play(const std::string& nameOrFile, const SoundParams& p = {}) = 0;
    virtual void stop(SoundHandle h) = 0;
    virtual void stopEntity(int entity, const std::string& nameOrFile = "") = 0;
    virtual bool playing(SoundHandle h) const = 0;
    virtual float duration(const std::string& nameOrFile) = 0;   // seconds (0 if unknown)
    virtual void setPosition(SoundHandle h, Vec3 pos) = 0;
    virtual void setVolume(SoundHandle h, float v) = 0;

    // Listener (call every frame). fwd/up are unit vectors in Source world space.
    virtual void setListener(Vec3 pos, Vec3 fwd, Vec3 up) = 0;
    // Soundscapes (env_soundscape / scripts/soundscapes*.txt): set the active soundscape by name ("" = none).
    virtual void setSoundscape(const std::string& name) = 0;
    // Master volumes per channel (0..1) from settings.
    virtual void setChannelVolume(SoundChannel c, float v) = 0;
    virtual void setPaused(bool paused) = 0;   // pause menu
    virtual void stopAll() = 0;                // map change
    virtual void update(float dt) = 0;         // per frame
    // Called when a sound with a caption token starts (closecaption); used by the scenes/captions system.
    // Fired for every soundscript entry that starts playing (soundName = the soundscript name as written).
    std::function<void(const std::string& soundName, float duration)> onSoundStarted;

    // ---- extensions (all optional; default implementations do nothing)
    // Like create() but never opens a device: nothing advances until renderOffline() is called (tests).
    static Audio* createOffline(Vfs& vfs, int rate = 48000);
    virtual bool hasDevice() const { return false; }
    virtual int sampleRate() const { return 48000; }
    virtual void setPitch(SoundHandle h, float pitch) {}
    // Fade a sound's volume multiplier to `volume` (0..1) over `seconds`; stopAtEnd stops it when the fade ends.
    virtual void fadeTo(SoundHandle h, float volume, float seconds, bool stopAtEnd = false) {}
    virtual void setMasterVolume(float v) {}
    // True if `nameOrFile` is a known soundscript entry or an existing file under sound/.
    virtual bool hasSound(const std::string& nameOrFile) { return false; }
    // Re-read soundscripts / soundscapes from the Vfs (after the user imported or switched game files).
    virtual void reloadScripts() {}
    // Per-map data: maps/<map>_level_sounds.txt and scripts/soundscapes_<map>.txt when present.
    virtual void onMapLoaded(const std::string& map) {}
    virtual std::string soundscape() const { return ""; }
    // env_soundscape "position0".."position7" (nullptr = unset) for the active soundscape's positional layers.
    virtual void setSoundscapePosition(int index, const Vec3* pos) {}
    // Mix frames into `out` (stereo interleaved floats). Only meaningful for createOffline() instances.
    virtual void renderOffline(float* out, int frames) {}
    virtual int activeVoices() const { return 0; }
    // Optional line-of-sight test (main thread): return true if the segment is blocked; occluded positional
    // sounds are muffled (volume reduced).
    std::function<bool(Vec3 from, Vec3 to)> occluded;
};

} // namespace rf
