// Game integration of choreographed scenes + closed captions - clean-room implementation, MIT.
#include "scenes/scene_entities.h"
#include "audio/audio.h"
#include "core/log.h"
#include "core/vfs.h"
#include "game/game.h"
#include "game/sim.h"
#include <algorithm>
#include <cctype>
#include <memory>
#include <type_traits>
#include <utility>

namespace rf {

// ---------------------------------------------------------------- library
std::string SceneLibrary::normalize(const std::string& file) {
    std::string s = file;
    for (char& c : s) { c = (char)std::tolower((unsigned char)c); if (c == '\\') c = '/'; }
    while (!s.empty() && (s[0] == '/' || s[0] == ' ')) s.erase(0, 1);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.rfind("scenes/", 0) != 0) s = "scenes/" + s;
    if (s.size() < 4 || s.compare(s.size() - 4, 4, ".vcd") != 0) s += ".vcd";
    return s;
}

void SceneLibrary::reset(Vfs* vfs) {
    cache_.clear();
    if (vfs != imageVfs_) { image_ = SceneImage{}; imageTried_ = false; }
    vfs_ = vfs;
}

void SceneLibrary::ensureImage() {
    if (imageTried_ || !vfs_) return;
    imageTried_ = true;
    imageVfs_ = vfs_;
    auto d = vfs_->read("scenes/scenes.image");
    if (!d) { RF_LOG("scenes: no scenes/scenes.image in the game files"); return; }
    std::string err;
    if (!image_.load(std::move(*d), &err)) RF_LOG("scenes: scenes.image: %s", err.c_str());
    else RF_LOG("scenes: scenes.image v%d: %d scenes, %d strings", image_.version(), image_.numScenes(), image_.numStrings());
}

void SceneLibrary::drop(const std::string& file) { cache_.erase(normalize(file)); }

std::shared_ptr<const Scene> SceneLibrary::get(const std::string& file) {
    std::string key = normalize(file);
    if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    std::shared_ptr<Scene> sc;
    std::string err;
    // 1) loose text .vcd (map pakfile or unpacked scenes)
    if (vfs_) {
        if (auto d = vfs_->read(key)) {
            auto s = std::make_shared<Scene>();
            std::string text(d->begin(), d->end());
            if (parseTextVcd(text, *s, &err)) { s->file = key; sc = s; }
            else RF_LOG("scenes: %s: %s", key.c_str(), err.c_str());
        }
    }
    // 2) scenes.image
    if (!sc) {
        ensureImage();
        if (image_.loaded()) {
            if (const SceneImage::Entry* e = image_.find(key)) {
                auto s = std::make_shared<Scene>();
                if (image_.loadScene(key, *s, &err)) sc = s;
                else {
                    // Fallback: the summary lists the scene's sounds and length; play them back to back, 2D.
                    RF_LOG("scenes: %s: bvcd parse failed (%s); using the summary", key.c_str(), err.c_str());
                    SceneSummary sum;
                    if (image_.summary(*e, sum) && !sum.sounds.empty()) {
                        *s = Scene{};
                        SceneActor a; SceneChannel ch; ch.name = "audio";
                        float t = 0, even = sum.msecs / 1000.f / (float)sum.sounds.size();
                        for (auto& snd : sum.sounds) {
                            float d = soundDuration ? soundDuration(snd) : 0;
                            if (d <= 0) d = even > 0 ? even : 2.f;
                            SceneEvent ev; ev.type = SceneEventType::Speak; ev.name = snd; ev.param = snd;
                            ev.start = t; ev.end = t + d; ev.flags |= SceneFlag::FixedLength;
                            ch.events.push_back(ev);
                            t += d;
                        }
                        a.channels.push_back(std::move(ch));
                        s->actors.push_back(std::move(a));
                        sc = s;
                    }
                }
                if (sc) sc->file = key;
            }
        }
    }
    if (!sc) RF_LOG("scenes: %s not found (loose or scenes.image)", key.c_str());
    cache_[key] = sc;
    return sc;
}

// ---------------------------------------------------------------- global state
namespace {
struct SceneSystem {
    SceneManager mgr;
    SceneLibrary lib;
    CaptionDictionary dict;
    CaptionQueue queue;
    Vfs* dictVfs = nullptr;
    Audio* audio = nullptr;
    Audio* hookedAudio = nullptr;
    bool audioOverride = false;
    Sim* sim = nullptr;
};
// Intentionally leaked: avoids touching Audio/entity state from static destructors at exit.
SceneSystem& S() { static SceneSystem* s = new SceneSystem; return *s; }

// Game::audio() is optional (the audio system may not be wired into Game yet): detect it at compile time.
template <int N> struct Rank : Rank<N - 1> {};
template <> struct Rank<0> {};
inline Audio* toAudio(Audio* a) { return a; }
inline Audio* toAudio(Audio& a) { return &a; }
inline Audio* toAudio(const std::unique_ptr<Audio>& a) { return a.get(); }
template <class G> auto audioOf(G& g, Rank<2>) -> decltype(toAudio(g.audio())) { return toAudio(g.audio()); }
template <class G> auto audioOf(G& g, Rank<1>) -> decltype(toAudio(g.audio)) { return toAudio(g.audio); }
template <class G> Audio* audioOf(G&, Rank<0>) { return nullptr; }

void hookAudio(Audio* a) {
    SceneSystem& s = S();
    if (a == s.hookedAudio) return;
    s.hookedAudio = a;
    if (!a) return;
    // Captions for every sound with a caption token (non-scene sounds too); scene speak events add theirs directly
    // and the queue drops the duplicate.
    a->onSoundStarted = [](const std::string& sound, float duration) { S().queue.add(S().dict, sound, duration); };
}
} // namespace

SceneManager& sceneManager() { return S().mgr; }
SceneLibrary& sceneLibrary() { return S().lib; }
CaptionDictionary& captionDictionary() { return S().dict; }
CaptionQueue& captionQueue() { return S().queue; }

void setSceneAudio(Audio* audio) {
    S().audio = audio; S().audioOverride = audio != nullptr;
    hookAudio(audio);
}

void showCaption(const std::string& token, float duration) { S().queue.add(S().dict, token, duration); }

int playScene(const std::string& file) {
    int id = S().mgr.playFile(SceneLibrary::normalize(file));
    if (!id) RF_LOG("scenes: could not start %s", file.c_str());
    return id;
}

void registerSceneEntities(Sim& sim, Game& game) {
    SceneSystem& s = S();
    if (!s.audioOverride) s.audio = audioOf(game, Rank<2>{});
    hookAudio(s.audio);
    s.sim = &sim;
    Vfs* vfs = &game.vfs();
    s.lib.reset(vfs);
    if (s.dictVfs != vfs) { s.dict.load(*vfs, "english"); s.dictVfs = vfs; }
    s.queue.clear();

    SceneHost& h = s.mgr.host;
    h.playSound = [](const std::string& snd, int ent, bool positional, Vec3 pos) -> uint32_t {
        Audio* a = S().audio;
        if (!a) return 0;
        SoundParams p;
        p.channel = SoundChannel::Voice;
        p.positional = positional;
        p.pos = pos;
        p.entity = ent > 0 ? ent : -1;
        return a->play(snd, p);
    };
    h.stopSound = [](uint32_t hd) { if (Audio* a = S().audio) a->stop(hd); };
    h.moveSound = [](uint32_t hd, Vec3 p) { if (Audio* a = S().audio) a->setPosition(hd, p); };
    h.soundDuration = [](const std::string& snd) { Audio* a = S().audio; return a ? a->duration(snd) : 0.f; };
    h.caption = [](const std::string& token, float d) { S().queue.add(S().dict, token, d, true); };
    h.log = [](const std::string& m) { RF_LOG("%s", m.c_str()); };
    h.positionOf = [](int ent, Vec3& p) {
        if (!S().sim) return false;
        for (const SimObject& o : S().sim->objects()) if (o.entity == ent) { p = o.xf.o; return true; }
        return false;
    };
    s.lib.soundDuration = h.soundDuration;
    s.mgr.loader = [](const std::string& f) { return S().lib.get(f); };
    s.mgr.dropCached = [](const std::string& f) { S().lib.drop(f); };
    s.mgr.attach(sim.ents);
    int n = 0;
    for (auto& e : sim.ents.all())
        if (e.classname == "logic_choreographed_scene" || e.classname == "scripted_scene" || e.classname == "logic_scene_list_manager") n++;
    if (n) RF_LOG("scenes: %d scene entities", n);
}

void tickScenes(float dt) {
    SceneSystem& s = S();
    s.mgr.update(dt);
    s.queue.update(dt);
}

} // namespace rf
