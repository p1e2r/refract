#pragma once
// Game integration of choreographed scenes + closed captions (clean-room, MIT).
//   registerSceneEntities(sim, game)  - from Game::loadMap after sim_.load (scene entity classes, captions, audio hook)
//   tickScenes(dt)                    - from Game::tick
//   drawCaptions(mode)                - from the HUD (ImGui); mode = Settings::subtitles (0 off, 1 dialog, 2 all)
// Other systems (VScript, console) may start scenes with playScene() and show captions with showCaption().
#include "scenes/captions.h"
#include "scenes/scene_player.h"
#include "scenes/scenes_image.h"
#include <memory>
#include <string>
#include <unordered_map>

namespace rf {

class Sim;
class Game;
class Audio;
class Vfs;

// Scene files from the user's game: loose .vcd (incl. map pakfiles) first, then scenes/scenes.image.
class SceneLibrary {
public:
    void reset(Vfs* vfs);                          // new map / filesystem: drops the cache (image kept per Vfs)
    std::shared_ptr<const Scene> get(const std::string& file);
    void drop(const std::string& file);
    const SceneImage& image() { ensureImage(); return image_; }
    static std::string normalize(const std::string& file);   // lowercase, '/', "scenes/" prefix, ".vcd" suffix
    // Duration source for the summary fallback (scenes.image entry whose bvcd failed to parse).
    std::function<float(const std::string& sound)> soundDuration;
private:
    void ensureImage();
    Vfs* vfs_ = nullptr;
    Vfs* imageVfs_ = nullptr;
    bool imageTried_ = false;
    SceneImage image_;
    std::unordered_map<std::string, std::shared_ptr<const Scene>> cache_;
};

void registerSceneEntities(Sim& sim, Game& game);
void tickScenes(float dt);
void drawCaptions(int subtitleMode);              // scenes/captions_ui.cpp

// Optional: if Game does not expose audio(), the owner of the Audio object can hand it over here.
void setSceneAudio(Audio* audio);
int playScene(const std::string& file);            // 0 = failed; logs why
void showCaption(const std::string& token, float duration);
SceneManager& sceneManager();
SceneLibrary& sceneLibrary();
CaptionDictionary& captionDictionary();
CaptionQueue& captionQueue();

} // namespace rf
