#pragma once
// Choreographed scene data (VCD) - clean-room, MIT.
// Two on-disk forms are read from the user's own game files:
//   * text .vcd files ("actor "x" { channel "y" { event speak "z" { time 0 1.5 param "Snd.Name" } } }")
//   * the binary "bvcd" blobs stored (LZMA-compressed) inside scenes/scenes.image, whose strings are indices
//     into the image's shared string pool.
// Only playback-relevant data is kept (timing, params, flags, loop counts, caption settings, tags);
// flex/ramp curves are parsed past but not stored.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rf {

enum class SceneEventType : uint8_t {
    Unspecified = 0, Section, Expression, LookAt, MoveTo, Speak, Gesture, Sequence, Face, FireTrigger,
    FlexAnimation, SubScene, Loop, Interrupt, StopPoint, PermitResponses, Generic, Camera, Script, Count
};
const char* sceneEventTypeName(SceneEventType t);
SceneEventType sceneEventTypeFromName(const std::string& lowerName);   // Unspecified if unknown

enum class CaptionType : uint8_t { Master = 0, Slave = 1, Disabled = 2 };

namespace SceneFlag {
enum : uint8_t { ResumeCondition = 1 << 0, LockBodyFacing = 1 << 1, FixedLength = 1 << 2, Active = 1 << 3,
                 ForceShortMovement = 1 << 4, PlayOverScript = 1 << 5 };
}

struct SceneTag { std::string name; float value = 0; bool locked = false; };

struct SceneEvent {
    SceneEventType type = SceneEventType::Unspecified;
    std::string name, param, param2, param3;
    float start = 0, end = -1;          // seconds; end < 0 = instantaneous
    uint8_t flags = SceneFlag::Active;
    float distanceToTarget = 0;
    int loopCount = -1;                 // Loop events: -1 = forever
    CaptionType ccType = CaptionType::Master;
    std::string ccToken;                // explicit caption token (empty = use the sound name)
    bool ccCombined = false, ccGender = false, ccNoAttenuate = false;
    float gestureDuration = 0;
    std::string tagName, tagWav;        // "uses tag" sync
    std::vector<SceneTag> relativeTags, timingTags;
    bool active() const { return flags & SceneFlag::Active; }
    float duration() const { return end > start ? end - start : 0; }
};

struct SceneChannel { std::string name; std::vector<SceneEvent> events; bool active = true; };
struct SceneActor { std::string name; std::vector<SceneChannel> channels; bool active = true; };

struct Scene {
    std::string file;                   // normalized path it was loaded from
    std::vector<SceneEvent> events;     // scene-level (actor-less) events: section, loop, stoppoint, firetrigger...
    std::vector<SceneActor> actors;
    bool ignorePhonemes = false;
    int binaryVersion = 0;              // bvcd version byte (0 = text)
    uint32_t textCrc = 0;
    // Last end/start time over all active events (stoppoint events count too).
    float duration() const;
    // Every active event with its actor name ("" for scene-level), in start-time order (stable).
    struct Ref { const SceneEvent* ev; const std::string* actor; };
    std::vector<Ref> flatten() const;
};

// Binary VCD ("bvcd"). `str(index)` resolves string pool indices (short). Returns false with `err` set on
// malformed data; never reads out of bounds.
bool parseBinaryVcd(const uint8_t* data, size_t len, const std::function<std::string(int)>& str, Scene& out,
                    std::string* err = nullptr);
// Text VCD. Tolerant: unknown keys/blocks are skipped. Returns false only if nothing parseable was found.
bool parseTextVcd(const std::string& text, Scene& out, std::string* err = nullptr);

} // namespace rf
