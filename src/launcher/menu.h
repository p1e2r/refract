#pragma once
// Main menu that follows campaign progress: Continue / New Game, unlocked chapters, and a live
// background map chosen from the player's current phase (see progress.h).
#include "launcher/progress.h"
#include <functional>
#include <string>

namespace rf {

struct MainMenu {
    enum class Action { None, PlayMap, OpenGameFiles, Quit };

    Progress progress;
    std::vector<ChapterInfo> chapters;
    MenuBackground background;
    std::string progressPath;

    // results of the last menuUI() call
    Action action = Action::None;
    std::string mapToPlay;
    bool continuing = false;   // the PlayMap action came from CONTINUE

    // UI state
    bool showChapters = false, showSettings = false, confirmNewGame = false, showCoop = false;
    std::function<void()> coopPanel;   // co-op host/join widgets (set by the app); shown by the CO-OP item
    float fade = 0.f;   // fade-in when the menu (re)appears

    void init(Vfs& vfs, const std::string& prefDir);   // discover chapters, load progress, pick background
    void refreshBackground(Vfs& vfs);
    void onMapStarted(const std::string& map);         // record + save
    void onLevelChange(const std::string& from, const std::string& to);
    // Draws the menu (ImGui). `settingsUI` draws the shared settings widgets.
    void draw(float dt, const std::function<void()>& settingsUI);
    std::string phaseLabel() const;
};

} // namespace rf
